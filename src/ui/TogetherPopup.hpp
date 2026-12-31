#pragma once

#include <Geode/Geode.hpp>

namespace together {

// Shown from the editor's pause menu (with a layer) and from My Levels (without).
class TogetherPopup : public geode::Popup {
public:
    static TogetherPopup* create(LevelEditorLayer* layer);

private:
    LevelEditorLayer* m_layer = nullptr;
    cocos2d::CCNode* m_content = nullptr;
    geode::TextInput* m_input = nullptr;
    std::string m_shown;

    bool init(LevelEditorLayer* layer);
    void refresh(float);
    std::string describe() const;
    void rebuild();

    void addText(std::string const& text, float y, float scale, char const* font, cocos2d::ccColor3B color = {255, 255, 255});
    CCMenuItemSpriteExtra* addButton(cocos2d::CCMenu* menu, char const* text, char const* background, geode::Function<void()> action);
    cocos2d::CCMenu* addRow(float y);
};

} // namespace together
