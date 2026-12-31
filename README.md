# Build Together

A Geode mod for Geometry Dash 2.2091 that lets people edit a level at the same time.

**Status: untested in the game.** The sync logic and the server have automated tests, and the
code type-checks against the real Geode 6.2.0 headers, but nobody has run it in Geometry Dash
yet. Back up your levels, and try it on a throwaway level first.

## 1. Get the mod file

No compiler needed; GitHub builds it.

1. Make a new GitHub repository and upload everything in this folder, including `.github`.
2. Open the **Actions** tab and wait for "Build Geode Mod" to finish.
3. Download **Build Output**, unzip it, and you have a `.geode` file for every platform.
4. In the game: Geode button > the install-from-file button > pick the `.geode` file.
   Everyone in the session needs the mod.

If the build fails, the red step's log says why.

To build on your own computer instead, install the Geode CLI and SDK and run `geode build`.

## 2. Run the server

One person runs the relay. It needs [Node.js](https://nodejs.org) 18 or newer and nothing else:

    cd server
    node server.mjs

Friends need to be able to reach it. Two ways:

- **From your computer:** install `cloudflared`, run
  `cloudflared tunnel --url http://localhost:3000`, and use the `https://...` address it prints.
  The address changes each time you restart it.
- **On a host:** deploy the `server` folder to anything that runs Node. The start command is
  `node server.mjs`, and it listens on the `PORT` environment variable.

Put the address in the mod's **Server Address** setting. Only the person starting a session
needs to: invites look like `CODE@https://address`, so they carry it.

## 3. Build together

- **Start:** in the editor, pause > **Together** > **Start** > **Copy invite**
- **Join:** My Levels > **Together** > **Paste** > **Join**. It opens as a new level.
- **Save:** everyone saves their own copy as normal. Save before you leave.
- **Come back:** leaving the editor or using Save and Play ends your part. Open the same level,
  then pause > **Together** > **Rejoin**. After restarting the game, join with the invite.

The host can remove people, which also changes the invite. Anyone with an invite can edit
everything, so only share it with people you trust.

## Good to know

- Two people changing the same thing: the last change wins. Selected objects are held for you.
- Undo skips steps that involve objects someone else has since changed.
- Changes pause for you while you playtest and catch up when you stop.
- Pressing "next free" group at the same moment can give two people the same group ID.
- Objects on the same layer may stack in a slightly different order for different people.
- Custom songs aren't sent. Each person downloads the song in the game.
- Sessions live in the server's memory. Restarting the server ends them; saved copies are safe.

## How it works

| File | Job |
| --- | --- |
| `src/core/Replica.hpp` | The sync algorithm. No game code. |
| `src/core/LevelText.hpp` | Reads and writes the game's text formats |
| `src/EditorSync.cpp` | Notices your edits, applies other people's, draws cursors |
| `src/Session.cpp` | Talks to the server, reconnects |
| `src/ui/TogetherPopup.cpp`, `src/main.cpp` | The popup and the two buttons |
| `server/server.mjs` | The relay |

Run the tests:

    clang++ -std=c++20 -I src tests/replica_test.cpp -o replica_test && ./replica_test
    cd server && node --test

## Sharing it

This mod was written by an AI. Geode allows that for local use, but does not accept AI-written
mods on its public index, so share the `.geode` file directly.

Before the first build, change `developer` and `id` in `mod.json` to your own.
