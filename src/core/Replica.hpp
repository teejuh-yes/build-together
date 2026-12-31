#pragma once
// The sync algorithm, with no Geometry Dash code in it so it can be unit tested
// (see tests/replica_test.cpp).
//
// A level is a set of key -> value pairs. The server puts every change in one
// order. The rule that makes everyone converge: while one of our own changes to
// a key is still on its way, ignore other people's changes to that key, because
// ours will land after theirs.

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace together {

using Value = std::optional<std::string>; // nullopt means "deleted"

struct Op {
    std::string key;
    Value value;
};

struct Event {
    uint64_t ownBatch = 0; // non-zero: the server confirming our own batch
    std::vector<Op> ops;
};

struct Batch {
    uint64_t number = 0;
    std::vector<Op> ops;
};

// What the replica needs from the level it is syncing.
struct Document {
    virtual ~Document() = default;
    // If the key is in use locally (say, selected), it should not be changed yet.
    virtual bool isHeld(std::string const& key) = 0;
    // Reports the live value, to catch edits that were not noticed yet.
    // Returns false if there is nothing to report.
    virtual bool read(std::string const& key, Value& out) = 0;
    // Applies a value and returns what the level now holds, which may be
    // formatted differently from what was asked for.
    virtual Value apply(std::string const& key, Value const& value) = 0;
};

class Replica {
public:
    explicit Replica(Document& doc) : m_doc(doc) {}

    // Records a value both sides already agree on.
    void seed(std::string const& key, Value const& value) { this->setKnown(key, value); }

    // Treats everything local as already shared, so nothing is waiting to be sent.
    void baseline() {
        m_outOrder.clear();
        m_outSet.clear();
        m_pending.clear();
        m_inflight.clear();
        m_nextBatch = 1;
    }

    // Reports the current local value of a key. Queues it if it changed.
    void local(std::string const& key, Value value) {
        if (value == this->known(key)) return;
        this->setKnown(key, value);
        m_deferred.erase(key); // our edit lands later than the one we put off
        this->queue(key);
    }

    Value known(std::string const& key) const {
        auto it = m_known.find(key);
        return it == m_known.end() ? Value{} : Value{it->second};
    }

    std::unordered_map<std::string, std::string> const& all() const { return m_known; }

    bool hasOutgoing() const { return !m_outOrder.empty(); }

    // Takes the next batch to send. Resend the same batch if sending fails.
    Batch takeBatch(size_t maxBytes) {
        Batch batch;
        size_t bytes = 0;
        while (!m_outOrder.empty() && (batch.ops.empty() || bytes < maxBytes)) {
            auto key = std::move(m_outOrder.front());
            m_outOrder.pop_front();
            m_outSet.erase(key);
            auto value = this->known(key);
            bytes += key.size() + (value ? value->size() : 0);
            m_inflight[m_nextBatch].push_back(key);
            batch.ops.push_back({std::move(key), std::move(value)});
        }
        if (!batch.ops.empty()) batch.number = m_nextBatch++;
        return batch;
    }

    void receive(Event event) { m_incoming.push_back(std::move(event)); }
    bool hasIncoming() const { return !m_incoming.empty(); }
    size_t deferredCount() const { return m_deferred.size(); }

    // Applies queued events until `keepGoing` returns false.
    template <class F>
    void process(F&& keepGoing) {
        while (!m_incoming.empty()) {
            auto& event = m_incoming.front();
            if (event.ownBatch) {
                this->confirm(event.ownBatch);
            }
            else {
                while (m_eventPos < event.ops.size()) {
                    if (!keepGoing()) return;
                    auto& op = event.ops[m_eventPos++];
                    this->remote(op.key, op.value);
                }
            }
            m_incoming.pop_front();
            m_eventPos = 0;
        }
    }

    // Applies put-off changes whose keys are no longer in use.
    template <class F>
    void retryDeferred(F&& keepGoing) {
        for (auto it = m_deferred.begin(); it != m_deferred.end();) {
            if (!keepGoing()) return;
            if (m_doc.isHeld(it->first)) { ++it; continue; }
            auto [key, value] = *it;
            it = m_deferred.erase(it);
            this->remote(key, value);
            // remote() may have dropped or re-added other entries
            it = m_deferred.upper_bound(key);
        }
    }

    // Catches up from a full copy of the server's state. `lastBatch` is the last
    // of our batches that the copy includes.
    void resync(std::vector<std::pair<std::string, std::string>> const& state, uint64_t lastBatch) {
        m_incoming.clear();
        m_eventPos = 0;
        m_deferred.clear();
        while (!m_inflight.empty() && m_inflight.begin()->first <= lastBatch) {
            this->confirm(m_inflight.begin()->first);
        }
        Event diff;
        std::unordered_map<std::string_view, bool> present;
        present.reserve(state.size());
        for (auto const& [key, value] : state) {
            present.emplace(key, true);
            auto it = m_known.find(key);
            if (it == m_known.end() || it->second != value) diff.ops.push_back({key, value});
        }
        for (auto const& [key, value] : m_known) {
            if (!present.count(key)) diff.ops.push_back({key, std::nullopt});
        }
        if (!diff.ops.empty()) m_incoming.push_back(std::move(diff));
    }

    // Call before resync() when the server gave us a new identity. It has no
    // memory of our batches, so everything unconfirmed must be sent again.
    void forgetBatches() {
        auto inflight = std::move(m_inflight);
        m_inflight.clear();
        m_nextBatch = 1;
        m_pending.clear();
        for (auto const& key : m_outOrder) m_pending[key] = 1;
        for (auto const& [number, keys] : inflight) {
            for (auto const& key : keys) this->queue(key);
        }
    }

private:
    Document& m_doc;
    std::unordered_map<std::string, std::string> m_known;
    std::unordered_map<std::string, int> m_pending; // unconfirmed local changes per key
    std::deque<std::string> m_outOrder;
    std::unordered_map<std::string, bool> m_outSet;
    std::map<uint64_t, std::vector<std::string>> m_inflight;
    std::map<std::string, Value> m_deferred;
    std::deque<Event> m_incoming;
    size_t m_eventPos = 0;
    uint64_t m_nextBatch = 1;

    void setKnown(std::string const& key, Value const& value) {
        if (value) m_known[key] = *value;
        else m_known.erase(key);
    }

    void queue(std::string const& key) {
        if (!m_outSet.emplace(key, true).second) return;
        m_outOrder.push_back(key);
        m_pending[key]++;
    }

    void confirm(uint64_t number) {
        auto it = m_inflight.find(number);
        if (it == m_inflight.end()) return;
        for (auto const& key : it->second) {
            auto pending = m_pending.find(key);
            if (pending != m_pending.end() && --pending->second <= 0) m_pending.erase(pending);
        }
        m_inflight.erase(it);
    }

    void remote(std::string const& key, Value const& value) {
        Value live;
        if (m_doc.read(key, live)) this->local(key, live);
        if (m_pending.count(key)) return;
        if (m_doc.isHeld(key)) {
            m_deferred[key] = value;
            return;
        }
        m_deferred.erase(key);
        if (value == this->known(key)) return;
        this->setKnown(key, m_doc.apply(key, value));
    }
};

} // namespace together
