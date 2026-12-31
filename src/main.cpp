#include "ui/TogetherPopup.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/modify/LevelBrowserLayer.hpp>
#include <Geode/utils/NodeIDs.hpp>

using namespace geode::prelude;

namespace {
    // Puts the button in the game's own menu if it is there, or in a corner if not.
    void addTogetherButton(CCNode* parent, char const* menuId, CCPoint fallback, LevelEditorLayer* layer) {
        auto sprite = ButtonSprite::create("Together", "goldFont.fnt", "GJ_button_01.png", 0.8f);
        sprite->setScale(0.6f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [layer](auto) {
            if (auto popup = together::TogetherPopup::create(layer)) popup->show();
        });
        button->setID("together-button"_spr);

        if (auto menu = parent->getChildByID(menuId); menu && menu->getLayout()) {
            menu->addChild(button);
            menu->updateLayout();
            return;
        }
        auto menu = CCMenu::create();
        menu->setID("together-menu"_spr);
        menu->setPosition(fallback);
        menu->addChild(button);
        parent->addChild(menu, 10);
    }
}

class $modify(EditorPauseLayer) {
    bool init(LevelEditorLayer* layer) {
        if (!EditorPauseLayer::init(layer)) return false;
        NodeIDs::provideFor(this);
        addTogetherButton(this, "guidelines-menu", {60, CCDirector::get()->getWinSize().height - 20}, layer);
        return true;
    }
};

class $modify(LevelBrowserLayer) {
    bool init(GJSearchObject* object) {
        if (!LevelBrowserLayer::init(object)) return false;
        if (object->m_searchType != SearchType::MyLevels) return true;
        NodeIDs::provideFor(this);
        addTogetherButton(this, "my-levels-menu", {45, 75}, nullptr);
        return true;
    }
};
