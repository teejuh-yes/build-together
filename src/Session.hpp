#pragma once

#include "EditorSync.hpp"

#include <Geode/utils/async.hpp>
#include <Geode/utils/web.hpp>

#include <optional>
#include <string>
#include <vector>

namespace together {

struct Member {
    int id = 0;
    std::string name;
    bool isHost = false;
    bool isMe = false;
    std::optional<Presence> presence;
};

cocos2d::ccColor3B colorOf(int memberId);

// The connection to the relay server. One at a time.
class Session {
public:
    static Session& get();

    enum class Status { Idle, Connecting, Live, Reconnecting };

    void host(LevelEditorLayer* layer);
    void join(std::string_view invite);
    bool canRejoin(LevelEditorLayer* layer) const;
    void rejoin(LevelEditorLayer* layer);
    void leave();
    void kick(int memberId);

    Status status() const;
    bool isHost() const { return m_isHost; }
    std::vector<Member> const& members() const { return m_members; }
    std::string const& code() const { return m_code; }
    std::string invite() const { return m_code + "@" + m_server; }
    std::string const& lastError() const { return m_error; }
    void clearError() { m_error.clear(); }

    // Called by EditorSync.
    void update();
    void editorClosed(EditorSync* editor);

private:
    using Response = geode::utils::web::WebResponse;
    using Clock = std::chrono::steady_clock;

    bool m_connecting = false;
    bool m_live = false;
    bool m_isHost = false;
    std::string m_server, m_code, m_token, m_hostKey, m_error;
    int m_myId = 0;
    uint64_t m_seq = 0, m_memberVersion = 0;
    std::vector<Member> m_members;
    EditorSync* m_editor = nullptr;
    geode::Ref<GJGameLevel> m_level = nullptr; // the level the last session was in

    geode::async::TaskHolder<Response> m_connectTask, m_pollTask, m_pushTask, m_kickTask;
    bool m_polling = false, m_pushing = false, m_identifying = false;
    int m_failures = 0;
    Clock::time_point m_nextPoll, m_nextPush;
    std::optional<Batch> m_sending;
    std::optional<Presence> m_sentPresence;

    geode::utils::web::WebRequest request(int timeoutSeconds) const;
    matjson::Value joinBody() const;
    void stop();
    void fail(std::string message);
    void end(std::string message);
    void identify(matjson::Value const& body);
    void openJoinedLevel(matjson::Value const& body);
    void poll();
    void push();
    void onPoll(Response response);
    void reidentify();
    void retryLater();
};

} // namespace together
