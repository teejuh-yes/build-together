// Simulates several people editing at once over a slow, unreliable connection,
// and checks that everyone always ends up with the same level.
//   clang++ -std=c++20 -I src tests/replica_test.cpp -o replica_test && ./replica_test
#include "core/LevelText.hpp"
#include "core/Replica.hpp"

#include <cstdio>
#include <memory>
#include <random>
#include <set>

using namespace together;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAILED line %d: %s\n", __LINE__, #cond); std::exit(1); } } while (0)

struct Server {
    struct Entry { uint64_t seq; int by; uint64_t batch; std::vector<Op> ops; };
    std::map<std::string, std::string> state;
    std::vector<Entry> log;
    std::map<int, uint64_t> lastBatch;
    uint64_t seq = 0;
    void push(int who, Batch const& b) {
        if (b.number <= lastBatch[who]) return;
        lastBatch[who] = b.number;
        for (auto& op : b.ops) { if (op.value) state[op.key] = *op.value; else state.erase(op.key); }
        log.push_back({++seq, who, b.number, b.ops});
    }
};

struct Client : Document {
    std::map<std::string, std::string> level; // stands in for the open editor
    std::set<std::string> held;
    Replica replica{*this};
    int id; uint64_t since = 0;
    std::optional<Batch> sending;
    explicit Client(int id) : id(id) {}
    bool isHeld(std::string const& k) override { return held.count(k); }
    bool read(std::string const& k, Value& out) override {
        auto it = level.find(k); out = it == level.end() ? Value{} : Value{it->second}; return true;
    }
    Value apply(std::string const& k, Value const& v) override {
        CHECK(!held.count(k)); // must never touch what someone has selected
        if (v) level[k] = *v; else level.erase(k);
        return v;
    }
    void scan() {
        std::vector<std::string> keys;
        for (auto& [k, v] : level) keys.push_back(k);
        for (auto& [k, v] : replica.all()) if (!level.count(k)) keys.push_back(k);
        for (auto& k : keys) { Value v; read(k, v); replica.local(k, v); }
    }
};

int main() {
    auto yes = [] { return true; };
    int dropped = 0, identities = 0, resyncs = 0;
    for (unsigned seed = 1; seed <= 3000; seed++) {
        std::mt19937 rng(seed);
        auto chance = [&](int percent) { return int(rng() % 100) < percent; };
        Server server;
        std::vector<std::unique_ptr<Client>> clients;
        int nextId = 1, count = 2 + rng() % 3;
        for (int i = 0; i < count; i++) clients.push_back(std::make_unique<Client>(nextId++));
        for (int k = 0; k < 6; k++) {
            auto key = "o:" + std::to_string(k);
            server.state[key] = "start";
            for (auto& c : clients) { c->level[key] = "start"; c->replica.seed(key, "start"); }
        }
        auto resync = [&](Client& c) {
            c.replica.resync({server.state.begin(), server.state.end()}, server.lastBatch[c.id]);
            c.since = server.seq; resyncs++;
        };
        auto network = [&](Client& c, bool reliable) {
            if (!c.sending && c.replica.hasOutgoing()) c.sending = c.replica.takeBatch(rng() % 40 + 1);
            if (c.sending) {
                bool arrives = reliable || !chance(20), reply = reliable || !chance(20);
                if (arrives) server.push(c.id, *c.sending);
                if (arrives && reply) c.sending.reset(); else dropped++; // resend the same batch
            }
            if (!reliable && chance(2)) { // the server forgot us
                c.id = nextId++; identities++;
                c.replica.forgetBatches(); c.sending.reset();
                resync(c);
            }
            else if (!reliable && chance(3)) resync(c);
            else if (reliable || chance(50)) {
                for (auto& e : server.log) if (e.seq > c.since)
                    c.replica.receive(e.by == c.id ? Event{e.batch, {}} : Event{0, e.ops});
                c.since = server.seq;
            }
        };
        for (int step = 0; step < 120; step++) {
            auto& c = *clients[rng() % clients.size()];
            auto key = "o:" + std::to_string(rng() % 9);
            switch (rng() % 6) {
                case 0: c.level[key] = "v" + std::to_string(rng() % 1000); break;
                case 1: c.level.erase(key); c.held.erase(key); break;
                case 2: if (c.level.count(key)) c.held.insert(key); break;
                case 3: c.held.clear(); break;
                case 4: c.scan(); break;
                default: network(c, false);
            }
            int budget = rng() % 4;
            c.replica.process([&] { return budget-- > 0; });
            c.replica.retryDeferred(yes);
        }
        for (auto& c : clients) c->held.clear();
        for (int round = 0; round < 40; round++) for (auto& c : clients) {
            c->scan(); network(*c, true); c->replica.process(yes); c->replica.retryDeferred(yes);
        }
        for (auto& c : clients) {
            if (c->level != server.state) { std::printf("diverged with seed %u\n", seed); return 1; }
            CHECK(!c->replica.hasOutgoing() && !c->replica.deferredCount());
        }
    }

    // Text helpers
    auto info = objectInfo("1,8,2,45.5,3,-15,57,1.2");
    CHECK(info && info->id == "8" && info->x == 45.5 && info->y == -15);
    CHECK(!objectInfo("2,1,3,4"));
    auto move = moveBetween("1,8,2,45,3,15,6,90", "1,8,2,75,3,15,6,90");
    CHECK(move && move->first == 30 && move->second == 0);
    CHECK(!moveBetween("1,8,2,45,3,15,6,90", "1,8,2,75,3,15,6,180"));
    CHECK(!moveBetween("1,8,2,45,3,15", "1,8,2,45,3,15,6,90"));
    auto parts = splitSettings("kS38,1_40_2_125_3_255_6_1000_7_1|1_0_2_1_3_2_6_3|,kA13,0,kA14,,kA6,2,kS39,4");
    std::map<std::string, std::string> state(parts.begin(), parts.end());
    CHECK(state.size() == 5 && state["c:3"] == "1_0_2_1_3_2_6_3" && state["k:kA14"].empty() && state["k:kA6"] == "2");
    auto again = splitSettings(joinSettings(state));
    CHECK((std::map<std::string, std::string>(again.begin(), again.end()) == state));
    CHECK(isSendable("k:kA13", "0") && isSendable("c:1000", "x") && !isSendable("o:a", "1,2;1,3") && !isSendable("k:oops", ""));

    std::printf("ok: 3000 sessions converged (%d lost messages, %d resyncs, %d new identities)\n", dropped, resyncs, identities);
}
