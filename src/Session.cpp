#include "Session.hpp"

#include <algorithm>
#include <cctype>

using namespace geode::prelude;

namespace together {

namespace {
    constexpr size_t MAX_BATCH_BYTES = 1024 * 1024;

    std::string playerName() {
        std::string name = GJAccountManager::sharedState()->m_username;
        if (name.empty()) name = GameManager::sharedState()->m_playerName;
        return name.empty() ? "Player" : name;
    }

    std::string trimmed(std::string_view text) {
        auto isSpace = [](unsigned char c) { return std::isspace(c); };
        while (!text.empty() && isSpace(text.front())) text.remove_prefix(1);
        while (!text.empty() && isSpace(text.back())) text.remove_suffix(1);
        return std::string(text);
    }

    // Accepts "example.com", "https://example.com/" and so on. Empty if unusable.
    std::string cleanServer(std::string_view text) {
        auto url = trimmed(text);
        while (url.ends_with('/')) url.pop_back();
        if (url.empty()) return "";
        if (!url.starts_with("http://") && !url.starts_with("https://")) {
            if (url.find("://") != std::string::npos) return "";
            bool local = url.starts_with("localhost") || url.starts_with("127.") || url.starts_with("192.168.") || url.starts_with("10.");
            url = (local ? "http://" : "https://") + url;
        }
        return url;
    }

    std::string errorFrom(web::WebResponse const& response, std::string const& server) {
        if (response.code() <= 0) return fmt::format("Could not reach the server at {}", server);
        if (auto json = response.json()) {
            if (auto text = json.unwrap()["error"].asString()) return text.unwrap();
        }
        return fmt::format("The server at {} answered with error {}. Is the address right?", server, response.code());
    }

    matjson::Value pairsToJson(State const& state) {
        auto out = matjson::Value::array();
        for (auto const& [key, value] : state) {
            auto entry = matjson::Value::array();
            entry.push(key);
            entry.push(value);
            out.push(std::move(entry));
        }
        return out;
    }

    std::vector<Op> opsFromJson(matjson::Value const& json) {
        std::vector<Op> out;
        if (!json.isArray()) return out;
        for (auto const& entry : json) {
            if (!entry.isArray() || entry.size() != 2) continue;
            auto key = entry[0].asString();
            if (!key) continue;
            auto value = entry[1].asString();
            out.push_back({key.unwrap(), value ? Value{value.unwrap()} : Value{}});
        }
        return out;
    }

    State stateFromJson(matjson::Value const& json) {
        State out;
        for (auto& op : opsFromJson(json)) {
            if (op.value) out.emplace_back(std::move(op.key), std::move(*op.value));
        }
        return out;
    }
}

ccColor3B colorOf(int memberId) {
    static constexpr ccColor3B COLORS[] = {
        {255, 105, 97}, {97, 190, 255}, {140, 235, 110}, {255, 200, 70},
        {200, 140, 255}, {80, 230, 210}, {255, 140, 205}, {255, 160, 90},
    };
    return COLORS[static_cast<unsigned>(memberId) % std::size(COLORS)];
}

Session& Session::get() {
    // Never destroyed: the async runtime may already be gone when statics are.
    static auto instance = new Session();
    return *instance;
}

Session::Status Session::status() const {
    if (m_live) return m_failures > 1 || m_identifying ? Status::Reconnecting : Status::Live;
    return m_connecting ? Status::Connecting : Status::Idle;
}

web::WebRequest Session::request(int timeoutSeconds) const {
    web::WebRequest request;
    request.timeout(asp::Duration::fromSecs(timeoutSeconds));
    request.userAgent("BuildTogether/1");
    if (!m_token.empty()) request.header("Authorization", "Bearer " + m_token);
    return request;
}

matjson::Value Session::joinBody() const {
    return matjson::makeObject({{"code", m_code}, {"user", playerName()}, {"hostKey", m_hostKey}});
}

// ---- Starting and stopping ----

void Session::host(LevelEditorLayer* layer) {
    if (m_connecting || m_live) return;
    m_error.clear();
    m_token.clear();
    m_server = cleanServer(Mod::get()->getSettingValue<std::string>("server-url"));
    if (m_server.empty()) return this->fail("Set a server address in this mod's settings first");

    m_editor = EditorSync::host(layer);
    if (!m_editor) return this->fail("Could not read this level");
    m_level = layer->m_level;
    m_connecting = true;

    auto request = this->request(120);
    request.bodyJSON(matjson::makeObject({
        {"name", std::string(layer->m_level->m_levelName)},
        {"user", playerName()},
        {"state", pairsToJson(m_editor->capture())},
    }));
    m_connectTask.spawn(request.post(m_server + "/v1/create"), [this](Response response) {
        auto json = response.json();
        if (!response.ok() || !json || !json.unwrap()["token"].isString()) {
            return this->fail(errorFrom(response, m_server));
        }
        this->identify(json.unwrap());
        m_hostKey = m_token;
        m_isHost = true;
        m_connecting = false;
        m_live = true;
    });
}

void Session::join(std::string_view invite) {
    if (m_connecting || m_live) return;
    m_error.clear();
    m_token.clear();
    m_hostKey.clear();
    auto text = trimmed(invite);
    auto at = text.find('@');
    m_code = trimmed(std::string_view(text).substr(0, at));
    m_server = cleanServer(
        at == std::string::npos ? Mod::get()->getSettingValue<std::string>("server-url") : text.substr(at + 1)
    );
    if (m_code.empty()) return this->fail("Enter an invite first");
    if (m_server.empty()) return this->fail("That invite's server address is not valid");

    m_connecting = true;
    auto request = this->request(120);
    request.bodyJSON(this->joinBody());
    m_connectTask.spawn(request.post(m_server + "/v1/join"), [this](Response response) {
        auto json = response.json();
        if (!response.ok() || !json || !json.unwrap()["state"].isArray()) {
            return this->fail(errorFrom(response, m_server));
        }
        this->openJoinedLevel(json.unwrap());
    });
}

void Session::openJoinedLevel(matjson::Value const& body) {
    auto state = stateFromJson(body["state"]);
    auto packed = buildLevelString(state);
    if (packed.empty()) return this->fail("Could not read the shared level");

    this->identify(body);
    auto level = GameLevelManager::sharedState()->createNewLevel();
    level->m_levelName = body["name"].asString().unwrapOr("Shared level");
    level->m_levelString = packed;
    for (auto const& [key, value] : state) {
        auto number = numFromString<int>(value).unwrapOr(0);
        if (key == "m:song") level->m_songID = number;
        if (key == "m:track") level->m_audioTrack = number;
    }

    auto scene = LevelEditorLayer::scene(level, false);
    m_editor = EditorSync::join(LevelEditorLayer::get(), std::move(state), true);
    if (!scene || !m_editor) return this->fail("Could not open the editor");
    m_level = level;
    m_connecting = false;
    m_live = true;
    FMODAudioEngine::sharedEngine()->stopAllMusic(true); // or menu music plays on in the editor
    CCDirector::get()->replaceScene(CCTransitionFade::create(0.5f, scene));
}

bool Session::canRejoin(LevelEditorLayer* layer) const {
    return !m_live && !m_connecting && !m_code.empty() && m_level && m_level == layer->m_level;
}

void Session::rejoin(LevelEditorLayer* layer) {
    if (!this->canRejoin(layer)) return;
    m_error.clear();
    m_token.clear();
    m_connecting = true;
    auto request = this->request(120);
    request.bodyJSON(this->joinBody());
    m_connectTask.spawn(request.post(m_server + "/v1/join"), [this, layer = Ref(layer)](Response response) {
        auto json = response.json();
        if (!response.ok() || !json || !json.unwrap()["state"].isArray()) {
            return this->fail(errorFrom(response, m_server));
        }
        if (LevelEditorLayer::get() != layer) return this->fail("The editor was closed");
        auto body = json.unwrap();
        this->identify(body);
        m_editor = EditorSync::join(layer, stateFromJson(body["state"]), false);
        if (!m_editor) return this->fail("Could not read this level");
        m_connecting = false;
        m_live = true;
    });
}

void Session::identify(matjson::Value const& body) {
    m_token = body["token"].asString().unwrapOr("");
    m_code = body["code"].asString().unwrapOr(m_code);
    m_myId = body["id"].asInt().unwrapOr(0);
    m_seq = body["seq"].asUInt().unwrapOr(0);
    m_isHost = body["host"].asBool().unwrapOr(false);
    m_memberVersion = 0;
    m_sentPresence.reset();
}

void Session::stop() {
    m_connectTask.cancel();
    m_pollTask.cancel();
    m_pushTask.cancel();
    m_kickTask.cancel();
    m_connecting = m_live = m_polling = m_pushing = m_identifying = false;
    m_failures = 0;
    m_nextPoll = m_nextPush = {};
    m_sending.reset();
    m_sentPresence.reset();
    m_members.clear();
    m_token.clear();
    if (auto editor = std::exchange(m_editor, nullptr)) editor->close();
}

void Session::fail(std::string message) {
    this->stop();
    m_error = std::move(message);
}

void Session::end(std::string message) {
    this->stop();
    m_code.clear();
    FLAlertLayer::create("Build Together", message + "\n<cy>Your copy of the level is still open.</c>", "OK")->show();
}

void Session::leave() {
    if (!m_token.empty()) {
        auto request = this->request(10);
        async::spawn(request.post(m_server + "/v1/leave"), [](Response) {});
    }
    this->stop();
}

void Session::editorClosed(EditorSync* editor) {
    if (m_editor != editor) return;
    m_editor = nullptr; // it is already being destroyed
    this->leave();
}

void Session::kick(int memberId) {
    if (!m_live || !m_isHost) return;
    auto request = this->request(15);
    request.bodyJSON(matjson::makeObject({{"id", memberId}}));
    m_kickTask.spawn(request.post(m_server + "/v1/kick"), [this](Response response) {
        if (!response.ok()) m_error = errorFrom(response, m_server);
    });
}

// ---- Staying in sync ----

void Session::update() {
    if (!m_live || !m_editor || !m_editor->isReady() || m_identifying) return;
    auto now = Clock::now();
    if (!m_polling && now >= m_nextPoll) this->poll();
    if (!m_pushing && now >= m_nextPush) this->push();
}

void Session::retryLater() {
    m_failures++;
    auto wait = std::chrono::seconds(std::min(10, 1 << std::min(m_failures, 4)));
    m_nextPoll = m_nextPush = Clock::now() + wait;
}

void Session::poll() {
    m_polling = true;
    auto request = this->request(45);
    request.param("since", m_seq);
    request.param("mv", m_memberVersion);
    m_pollTask.spawn(request.get(m_server + "/v1/poll"), [this](Response response) {
        m_polling = false;
        this->onPoll(std::move(response));
    });
}

void Session::onPoll(Response response) {
    if (response.code() == 410) return this->end("The host removed you from the session.");
    if (response.code() == 401) return this->reidentify();
    auto parsed = response.json();
    if (!response.ok() || !parsed) return this->retryLater();
    m_failures = 0;
    auto json = std::move(parsed).unwrap();

    m_seq = json["seq"].asUInt().unwrapOr(m_seq);
    m_memberVersion = json["mv"].asUInt().unwrapOr(0);
    m_code = json["code"].asString().unwrapOr(m_code);

    auto& replica = m_editor->replica();
    if (json["resync"].isObject()) {
        auto const& resync = json["resync"];
        m_seq = resync["seq"].asUInt().unwrapOr(m_seq);
        replica.resync(stateFromJson(resync["state"]), resync["lastBatch"].asUInt().unwrapOr(0));
    }
    else if (json["events"].isArray()) {
        for (auto const& event : json["events"]) {
            replica.receive({event["batch"].asUInt().unwrapOr(0), opsFromJson(event["ops"])});
        }
    }

    if (json["members"].isArray()) {
        m_members.clear();
        for (auto const& entry : json["members"]) {
            Member member;
            member.id = entry["id"].asInt().unwrapOr(0);
            member.name = entry["name"].asString().unwrapOr("Player");
            member.isHost = entry["host"].asBool().unwrapOr(false);
            member.isMe = member.id == m_myId;
            if (auto const& presence = entry["presence"]; presence.isObject()) {
                Presence p;
                p.x = presence["x"].asDouble().unwrapOr(0);
                p.y = presence["y"].asDouble().unwrapOr(0);
                if (presence["sel"].isArray()) {
                    for (auto const& key : presence["sel"]) p.selected.push_back(key.asString().unwrapOr(""));
                }
                member.presence = std::move(p);
            }
            m_members.push_back(std::move(member));
        }
    }
}

void Session::push() {
    auto& replica = m_editor->replica();
    // A batch that failed to send must be repeated exactly, so the server can
    // tell a retry from a new change.
    if (!m_sending && replica.hasOutgoing()) m_sending = replica.takeBatch(MAX_BATCH_BYTES);
    auto presence = m_editor->presence();
    if (!m_sending && m_sentPresence == presence) return;

    auto ops = matjson::Value::array();
    if (m_sending) {
        for (auto const& op : m_sending->ops) {
            auto entry = matjson::Value::array();
            entry.push(op.key);
            entry.push(op.value ? matjson::Value(*op.value) : matjson::Value(nullptr));
            ops.push(std::move(entry));
        }
    }
    auto selected = matjson::Value::array();
    for (auto const& key : presence.selected) selected.push(key);

    auto request = this->request(30);
    request.bodyJSON(matjson::makeObject({
        {"batch", m_sending ? m_sending->number : 0},
        {"ops", std::move(ops)},
        {"presence", matjson::makeObject({{"x", presence.x}, {"y", presence.y}, {"sel", std::move(selected)}})},
    }));
    m_pushing = true;
    m_nextPush = Clock::now() + std::chrono::milliseconds(120);
    m_pushTask.spawn(request.post(m_server + "/v1/push"), [this, presence](Response response) {
        m_pushing = false;
        if (response.ok()) {
            m_sending.reset();
            m_sentPresence = presence;
            return;
        }
        if (response.code() == 401) return this->reidentify();
        if (response.code() == 400 || response.code() == 413) return this->end(errorFrom(response, m_server) + ".");
        this->retryLater();
    });
}

// The server no longer knows us, usually after a long time offline. Join again
// and send whatever it had not confirmed.
void Session::reidentify() {
    if (m_identifying) return;
    m_identifying = true;
    m_pollTask.cancel();
    m_pushTask.cancel();
    m_polling = m_pushing = false;
    m_token.clear();
    auto request = this->request(120);
    request.bodyJSON(this->joinBody());
    m_connectTask.spawn(request.post(m_server + "/v1/join"), [this](Response response) {
        m_identifying = false;
        auto json = response.json();
        if (response.code() == 404 || response.code() == 403) return this->end("This session is no longer available.");
        if (!response.ok() || !json || !json.unwrap()["state"].isArray()) return this->retryLater();
        auto body = json.unwrap();
        this->identify(body);
        m_failures = 0;
        m_sending.reset();
        m_editor->replica().forgetBatches();
        m_editor->replica().resync(stateFromJson(body["state"]), 0);
    });
}

} // namespace together
