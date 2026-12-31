// Build Together relay server. No dependencies: needs only Node 18+.
//
// A room is an ordered key/value store. Every change gets a sequence number,
// and all clients apply changes in that order, so they all end up identical.
// Clients long-poll /v1/poll for changes and POST their own to /v1/push.
import http from 'node:http';
import zlib from 'node:zlib';
import crypto from 'node:crypto';
import { pathToFileURL } from 'node:url';

export const PROTOCOL = 1;
const env = (name, fallback) => Number(process.env[name] ?? fallback);
const LIMITS = {
  body: env('MAX_BODY_MB', 64) * 1024 * 1024,
  room: env('MAX_ROOM_MB', 64) * 1024 * 1024,
  rooms: env('MAX_ROOMS', 100),
  members: env('MAX_MEMBERS', 10),
  value: 1024 * 1024,
  logEvents: 5000,
  logBytes: 16 * 1024 * 1024,
  badJoinsPerMinute: 20,
};
const TIMES = {
  poll: env('POLL_MS', 20000), // how long an idle poll is held open
  gather: 40,                  // small delay so bursts go out as one response
  offline: env('OFFLINE_MS', 45000),
  forget: env('FORGET_MS', 10 * 60000),
  emptyRoom: env('EMPTY_ROOM_MS', 60 * 60000),
};

const KEY = /^(o:[A-Za-z0-9_-]{1,40}|k:k[A-Z]\d{1,4}|c:\d{1,5}|m:(song|track|songs|sfx))$/;
const CODE_CHARS = 'ABCDEFGHJKMNPQRSTUVWXYZ23456789';

class HttpError extends Error {
  constructor(status, message) { super(message); this.status = status; }
}

const cleanName = (value, max, fallback) =>
  (typeof value === 'string' ? value.replace(/[^A-Za-z0-9 _.-]/g, '').trim().slice(0, max) : '') || fallback;

function checkOp(op) {
  if (!Array.isArray(op) || op.length !== 2) throw new HttpError(400, 'Malformed change');
  const [key, value] = op;
  if (typeof key !== 'string' || !KEY.test(key)) throw new HttpError(400, 'Invalid key');
  if (value === null) return;
  // ';' separates objects in a level string, so it must never appear inside one.
  if (typeof value !== 'string' || value.length > LIMITS.value || /[;\u0000-\u001f]/.test(value))
    throw new HttpError(400, 'Invalid value');
}

function cleanPresence(p) {
  if (!p || typeof p !== 'object') return null;
  const num = (n) => (Number.isFinite(n) ? Math.max(-1e7, Math.min(1e7, n)) : 0);
  const sel = Array.isArray(p.sel)
    ? p.sel.filter((k) => typeof k === 'string' && k.startsWith('o:') && KEY.test(k)).slice(0, 60) : [];
  return { x: num(p.x), y: num(p.y), sel };
}

export function createRelay() {
  const rooms = new Map();   // code -> room
  const tokens = new Map();  // token -> { room, member }
  const badJoins = new Map();

  const newCode = () => {
    for (;;) {
      let code = '';
      for (let i = 0; i < 8; i++) code += CODE_CHARS[crypto.randomInt(CODE_CHARS.length)];
      if (!rooms.has(code)) return code;
    }
  };

  function addMember(room, user, host) {
    const token = crypto.randomBytes(24).toString('base64url');
    const member = {
      id: room.nextMember++, token, name: cleanName(user, 20, 'Player'), host,
      seen: Date.now(), online: true, lastBatch: 0, presence: null, waiter: null,
    };
    room.members.set(member.id, member);
    tokens.set(token, { room, member });
    membersChanged(room);
    return member;
  }

  function removeMember(room, member) {
    room.members.delete(member.id);
    tokens.delete(member.token);
    member.waiter?.();
    if (room.members.size === 0) room.emptySince = Date.now();
    membersChanged(room);
  }

  const wake = (room, except) => {
    for (const m of room.members.values()) if (m !== except) m.waiter?.();
  };
  const membersChanged = (room, except) => { room.memberVersion++; wake(room, except); };

  const memberList = (room) => [...room.members.values()].filter((m) => m.online)
    .map((m) => ({ id: m.id, name: m.name, host: m.host, presence: m.presence }));

  function applyOps(room, ops) {
    let bytes = room.bytes;
    for (const [key, value] of ops) {
      const old = room.state.get(key);
      if (old !== undefined) bytes -= key.length + old.length;
      if (value === null) room.state.delete(key);
      else { room.state.set(key, value); bytes += key.length + value.length; }
    }
    room.bytes = bytes;
  }

  function growth(room, ops) {
    let grow = 0;
    for (const [key, value] of ops) if (value !== null) grow += key.length + value.length - (room.state.get(key)?.length ?? 0);
    return grow;
  }

  function create(body) {
    if (rooms.size >= LIMITS.rooms) throw new HttpError(503, 'This server is full');
    if (!Array.isArray(body.state)) throw new HttpError(400, 'Missing level');
    body.state.forEach(checkOp);
    const room = {
      code: newCode(), name: cleanName(body.name, 20, 'Shared level'), state: new Map(), bytes: 0,
      seq: 0, log: [], logBytes: 0, members: new Map(), nextMember: 1, memberVersion: 0, emptySince: 0,
    };
    applyOps(room, body.state);
    if (room.bytes > LIMITS.room) throw new HttpError(413, 'Level is too large for this server');
    rooms.set(room.code, room);
    const member = addMember(room, body.user, true);
    return { code: room.code, token: member.token, id: member.id, seq: room.seq };
  }

  const snapshot = (room, member) => ({ seq: room.seq, lastBatch: member.lastBatch, state: [...room.state] });

  function join(body, ip) {
    const now = Date.now();
    const bad = badJoins.get(ip);
    if (bad && now < bad.until && bad.count >= LIMITS.badJoinsPerMinute)
      throw new HttpError(429, 'Too many wrong codes. Wait a minute.');
    const room = rooms.get(String(body.code ?? '').toUpperCase());
    if (!room) {
      if (bad && now < bad.until) bad.count++;
      else badJoins.set(ip, { count: 1, until: now + 60000 });
      throw new HttpError(404, 'No session with that code');
    }
    if (room.members.size >= LIMITS.members) {
      // Make room by forgetting someone who has already dropped off.
      const gone = [...room.members.values()].find((m) => !m.online);
      if (!gone) throw new HttpError(403, 'Session is full');
      removeMember(room, gone);
    }
    // Only a holder of the host key (the original host's token) gets host powers back.
    const host = typeof body.hostKey === 'string' && body.hostKey === room.hostKey;
    const member = addMember(room, body.user, host);
    room.emptySince = 0;
    return { code: room.code, name: room.name, token: member.token, id: member.id, host, ...snapshot(room, member) };
  }

  function push({ room, member }, body) {
    const { batch, ops, presence } = body;
    if (Array.isArray(ops) && ops.length) {
      if (!Number.isSafeInteger(batch) || batch < 1) throw new HttpError(400, 'Invalid batch');
      if (batch > member.lastBatch) { // otherwise a retry of something already applied
        ops.forEach(checkOp);
        if (room.bytes + growth(room, ops) > LIMITS.room) throw new HttpError(413, 'Level is too large for this server');
        applyOps(room, ops);
        member.lastBatch = batch;
        const size = ops.reduce((n, [k, v]) => n + k.length + (v?.length ?? 0), 0);
        room.log.push({ seq: ++room.seq, by: member.id, batch, ops, size });
        room.logBytes += size;
        while (room.log.length > LIMITS.logEvents || (room.logBytes > LIMITS.logBytes && room.log.length > 1))
          room.logBytes -= room.log.shift().size;
        wake(room);
      }
    }
    const p = cleanPresence(presence);
    if (p) { member.presence = p; membersChanged(room, member); }
    return { ok: true };
  }

  async function poll({ room, member }, query, req) {
    const since = Number(query.get('since'));
    const seen = Number(query.get('mv'));
    if (!Number.isSafeInteger(since) || since < 0) throw new HttpError(400, 'Invalid position');
    const ready = () => room.seq !== since || room.memberVersion !== seen;
    member.waiter?.(); // a newer poll replaces an older one
    if (!ready()) {
      await new Promise((resolve) => {
        const done = () => { clearTimeout(timer); if (member.waiter === done) member.waiter = null; resolve(); };
        const timer = setTimeout(done, TIMES.poll);
        member.waiter = done;
        req.on('close', done);
      });
    }
    await new Promise((r) => setTimeout(r, TIMES.gather));
    member.seen = Date.now();
    if (!room.members.has(member.id)) throw new HttpError(410, 'You were removed from this session');
    const out = { seq: room.seq, mv: room.memberVersion, code: room.code };
    if (room.memberVersion !== seen) out.members = memberList(room);
    const oldest = room.log.length ? room.log[0].seq : room.seq + 1;
    if (since > room.seq || since + 1 < oldest) out.resync = snapshot(room, member);
    else out.events = room.log.filter((e) => e.seq > since)
      .map((e) => (e.by === member.id ? { batch: e.batch } : { ops: e.ops }));
    return out;
  }

  function kick({ room, member }, body) {
    if (!member.host) throw new HttpError(403, 'Only the host can remove people');
    const target = room.members.get(body.id);
    if (!target || target === member) throw new HttpError(404, 'That person is not here');
    removeMember(room, target);
    // Change the code, or the removed person could walk straight back in.
    rooms.delete(room.code);
    room.code = newCode();
    rooms.set(room.code, room);
    return { code: room.code };
  }

  const sweep = setInterval(() => {
    const now = Date.now();
    for (const room of rooms.values()) {
      for (const m of [...room.members.values()]) {
        if (m.waiter) m.seen = now;
        if (now - m.seen > TIMES.forget) removeMember(room, m);
        else if (m.online && now - m.seen > TIMES.offline) { m.online = false; membersChanged(room); }
      }
      if (room.members.size === 0 && now - room.emptySince > TIMES.emptyRoom) rooms.delete(room.code);
    }
    for (const [ip, bad] of badJoins) if (now > bad.until) badJoins.delete(ip);
  }, 5000);
  sweep.unref();

  async function readBody(req) {
    const chunks = [];
    let size = 0;
    for await (const chunk of req) {
      size += chunk.length;
      if (size > LIMITS.body) throw new HttpError(413, 'Level is too large for this server');
      chunks.push(chunk);
    }
    try {
      const body = JSON.parse(Buffer.concat(chunks).toString('utf8') || '{}');
      if (body && typeof body === 'object' && !Array.isArray(body)) return body;
    } catch { /* handled below */ }
    throw new HttpError(400, 'Malformed request');
  }

  function send(req, res, status, data) {
    let body = Buffer.from(JSON.stringify(data));
    const headers = { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' };
    if (body.length > 1024 && /\bgzip\b/.test(req.headers['accept-encoding'] ?? '')) {
      body = zlib.gzipSync(body, { level: 4 });
      headers['Content-Encoding'] = 'gzip';
    }
    headers['Content-Length'] = body.length;
    res.writeHead(status, headers);
    res.end(body);
  }

  async function handle(req) {
    const url = new URL(req.url, 'http://relay');
    const route = `${req.method} ${url.pathname}`;
    if (route === 'GET /') return { service: 'build-together', protocol: PROTOCOL };
    if (route === 'POST /v1/create') {
      const made = create(await readBody(req));
      rooms.get(made.code).hostKey = made.token;
      return made;
    }
    if (route === 'POST /v1/join') return join(await readBody(req), req.socket.remoteAddress);

    const session = tokens.get((req.headers.authorization ?? '').replace(/^Bearer /, ''));
    if (!session) throw new HttpError(401, 'Not in a session');
    session.member.seen = Date.now();
    if (!session.member.online) { session.member.online = true; membersChanged(session.room); }
    switch (route) {
      case 'POST /v1/push': return push(session, await readBody(req));
      case 'GET /v1/poll': return poll(session, url.searchParams, req);
      case 'POST /v1/kick': return kick(session, await readBody(req));
      case 'POST /v1/leave': removeMember(session.room, session.member); return { ok: true };
    }
    throw new HttpError(404, 'Unknown request');
  }

  const server = http.createServer(async (req, res) => {
    try {
      send(req, res, 200, await handle(req));
    } catch (error) {
      if (!(error instanceof HttpError)) console.error(error);
      if (res.headersSent || res.destroyed) return;
      send(req, res, error.status ?? 500, { error: error instanceof HttpError ? error.message : 'Server error' });
    }
  });
  server.keepAliveTimeout = 65000;
  server.on('close', () => clearInterval(sweep));
  return { server, rooms };
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const port = env('PORT', 3000);
  createRelay().server.listen(port, () => console.log(`Build Together relay listening on port ${port}`));
}
