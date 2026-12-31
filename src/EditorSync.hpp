#pragma once

#include "core/Replica.hpp"

#include <Geode/Geode.hpp>

#include <chrono>
#include <deque>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace together {

using State = std::vector<std::pair<std::string, std::string>>;

struct Presence {
    float x = 0, y = 0;
    std::vector<std::string> selected;
    bool operator==(Presence const&) const = default;
};

// Lives inside an open editor while a session is active. Notices what you change,
// and applies what others change.
class EditorSync : public cocos2d::CCNode, public Document {
public:
    // Attaches to an editor whose level is about to be shared.
    static EditorSync* host(LevelEditorLayer* layer);
    // Attaches to an editor that should match `state`. `fresh` means the level
    // was just loaded from that same state.
    static EditorSync* join(LevelEditorLayer* layer, State state, bool fresh);

    State capture() const;
    Replica& replica() { return m_replica; }
    bool isReady() const { return !m_joining; }
    LevelEditorLayer* layer() const { return m_layer; }
    Presence presence() const;
    // Detaches from the editor, leaving the level as it is.
    void close();

    void update(float dt) override;
    ~EditorSync() override;

    bool isHeld(std::string const& key) override;
    bool read(std::string const& key, Value& out) override;
    Value apply(std::string const& key, Value const& value) override;

private:
    struct Tracked {
        std::string key;
        geode::Ref<GameObject> object; // keeps the address from being reused
        unsigned generation = 0;
    };
    struct Cursor {
        cocos2d::CCLabelBMFont* label = nullptr;
        cocos2d::CCPoint shown;
    };

    LevelEditorLayer* m_layer = nullptr;
    Replica m_replica{*this};
    bool m_closed = false;

    std::unordered_map<GameObject*, Tracked> m_byObject;
    std::unordered_map<std::string, GameObject*> m_byKey;
    std::vector<cocos2d::CCObject*> m_lastOrder;
    unsigned m_generation = 0;
    uint64_t m_keyPrefix = 0;
    uint64_t m_keyCounter = 0;
    size_t m_rollingIndex = 0;
    size_t m_selectedIndex = 0;

    std::map<std::string, std::string> m_settings;
    std::unordered_set<std::string> m_changedSettings;

    std::unordered_set<GameObject*> m_removed;
    std::deque<geode::Ref<GameObject>> m_graveyard;
    std::optional<bool> m_sectionsReadable;
    int m_sectionWarnings = 0;

    bool m_joining = false;
    bool m_fresh = false;
    int m_joinFrames = 0;
    State m_joinState;

    float m_sinceSelected = 0, m_sinceSettings = 0;

    cocos2d::CCNode* m_overlay = nullptr;
    cocos2d::CCDrawNode* m_draw = nullptr;
    std::map<int, Cursor> m_cursors;

    bool setup(LevelEditorLayer* layer);
    std::string newKey();
    std::string textOf(GameObject* object) const;
    void track(GameObject* object, std::string const& key);
    void untrack(GameObject* object);
    void report(GameObject* object);
    void removeObject(GameObject* object);
    bool canCheckSections();
    bool ensureInSection(GameObject* object, char const* when);

    void finishJoining();
    void scanStructure();
    void scanSelected();
    void scanRolling();
    void scanSettings();
    std::map<std::string, std::string> readSettings() const;
    void applyChangedSettings();
    void forgetRemovedUndo();
    void drawOthers(float dt);
};

// Compressed level text that the editor can load, or empty on failure.
std::string buildLevelString(State const& state);

} // namespace together
