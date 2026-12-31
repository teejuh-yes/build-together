#include "TogetherPopup.hpp"
#include "../Session.hpp"

#include <Geode/ui/GeodeUI.hpp>
#include <Geode/ui/TextInput.hpp>

using namespace geode::prelude;

namespace together {

namespace {
    constexpr float WIDTH = 330, HEIGHT = 235;
    constexpr auto GREEN = "GJ_button_01.png", RED = "GJ_button_06.png", GRAY = "GJ_button_04.png";
}

TogetherPopup* TogetherPopup::create(LevelEditorLayer* layer) {
    auto ret = new TogetherPopup();
    if (ret->init(layer)) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

bool TogetherPopup::init(LevelEditorLayer* layer) {
    if (!Popup::init(WIDTH, HEIGHT)) return false;
    m_layer = layer;
    this->setTitle("Build Together");
    Session::get().clearError();
    this->rebuild();
    // Redrawing on a timer, not from button callbacks, means a button is never
    // deleted while it is still handling its own press.
    this->schedule(schedule_selector(TogetherPopup::refresh), 0.1f);
    return true;
}

// Everything on screen, as text. When it changes, the popup is redrawn.
std::string TogetherPopup::describe() const {
    auto& session = Session::get();
    auto out = fmt::format("{}|{}|{}|{}", static_cast<int>(session.status()), session.code(), session.isHost(), session.lastError());
    for (auto const& member : session.members()) out += fmt::format("|{}{}", member.id, member.name);
    return out;
}

void TogetherPopup::refresh(float) {
    if (this->describe() != m_shown) this->rebuild();
}

void TogetherPopup::addText(std::string const& text, float y, float scale, char const* font, ccColor3B color) {
    auto label = CCLabelBMFont::create(text.c_str(), font);
    label->setPosition({WIDTH / 2, y});
    label->setColor(color);
    label->limitLabelWidth(WIDTH - 40, scale, 0.1f);
    m_content->addChild(label);
}

CCMenu* TogetherPopup::addRow(float y) {
    auto menu = CCMenu::create();
    menu->setContentSize({WIDTH - 40, 34});
    menu->ignoreAnchorPointForPosition(false);
    menu->setPosition({WIDTH / 2, y});
    menu->setLayout(RowLayout::create()->setGap(8));
    m_content->addChild(menu);
    return menu;
}

CCMenuItemSpriteExtra* TogetherPopup::addButton(CCMenu* menu, char const* text, char const* background, Function<void()> action) {
    auto sprite = ButtonSprite::create(text, "goldFont.fnt", background, 0.8f);
    sprite->setScale(0.75f);
    auto button = CCMenuItemExt::createSpriteExtra(sprite, [action = std::move(action)](auto) mutable { action(); });
    menu->addChild(button);
    return button;
}

void TogetherPopup::rebuild() {
    auto& session = Session::get();
    std::string typed = m_input ? m_input->getString() : "";
    if (m_content) m_content->removeFromParent();
    m_input = nullptr;
    m_shown = this->describe();

    m_content = CCNode::create();
    m_content->setContentSize({WIDTH, HEIGHT});
    m_mainLayer->addChild(m_content);

    auto status = session.status();
    if (status == Session::Status::Connecting) {
        this->addText("Connecting...", HEIGHT / 2, 0.7f, "bigFont.fnt");
        this->addButton(this->addRow(40), "Cancel", RED, [] { Session::get().leave(); });
        return;
    }

    if (status == Session::Status::Idle) {
        if (!session.lastError().empty()) {
            this->addText(session.lastError(), 78, 0.6f, "chatFont.fnt", {255, 130, 130});
        }
        if (m_layer) {
            this->addText("Share this level and edit it with friends.", 168, 0.8f, "chatFont.fnt");
            auto row = this->addRow(120);
            this->addButton(row, "Start", GREEN, [layer = m_layer] { Session::get().host(layer); });
            if (session.canRejoin(m_layer)) {
                this->addButton(row, "Rejoin", GREEN, [layer = m_layer] {
                    createQuickPopup(
                        "Rejoin", "This replaces what is in the editor with the <cy>shared version</c>. Anything you changed since leaving is lost.",
                        "Cancel", "Rejoin", [layer](auto, bool yes) { if (yes) Session::get().rejoin(layer); }
                    );
                });
            }
            row->updateLayout();
        }
        else {
            this->addText("Paste an invite from a friend. It opens as a new level.", 178, 0.7f, "chatFont.fnt");
            m_input = TextInput::create(WIDTH - 60, "CODE@server", "chatFont.fnt");
            m_input->setCommonFilter(CommonFilter::Any);
            m_input->setMaxCharCount(200);
            m_input->setPosition({WIDTH / 2, 145});
            m_input->setString(typed);
            m_content->addChild(m_input);
            auto row = this->addRow(106);
            this->addButton(row, "Paste", GRAY, [this] { if (m_input) m_input->setString(clipboard::read()); });
            this->addButton(row, "Join", GREEN, [this] { if (m_input) Session::get().join(m_input->getString()); });
            row->updateLayout();
        }
        auto row = this->addRow(38);
        this->addButton(row, "Settings", GRAY, [] { openSettingsPopup(Mod::get()); });
        row->updateLayout();
        return;
    }

    bool live = status == Session::Status::Live;
    this->addText(
        live ? "Connected. Changes are shared as you make them." : "Connection lost. Trying again...",
        182, 0.7f, "chatFont.fnt", live ? ccColor3B{150, 255, 150} : ccColor3B{255, 200, 100}
    );
    if (!session.lastError().empty()) this->addText(session.lastError(), 170, 0.5f, "chatFont.fnt", {255, 130, 130});

    // Two columns, so the ten people a server allows by default always fit.
    float columnWidth = (WIDTH - 40) / 2;
    int index = 0;
    auto removeMenu = CCMenu::create();
    removeMenu->setPosition({0, 0});
    m_content->addChild(removeMenu);
    for (auto const& member : session.members()) {
        if (index >= 10) break;
        float x = 20 + (index % 2) * columnWidth, y = 155 - (index / 2) * 19;
        auto name = member.name + (member.isMe ? " (you)" : member.isHost ? " (host)" : "");
        auto label = CCLabelBMFont::create(name.c_str(), "chatFont.fnt");
        label->setAnchorPoint({0, 0.5f});
        label->setPosition({x, y});
        label->setColor(member.isMe ? ccColor3B{255, 255, 255} : colorOf(member.id));
        label->limitLabelWidth(columnWidth - 28, 0.75f, 0.1f);
        m_content->addChild(label);
        if (session.isHost() && !member.isMe) {
            auto sprite = CCSprite::createWithSpriteFrameName("GJ_deleteIcon_001.png");
            sprite->setScale(0.55f);
            auto button = CCMenuItemExt::createSpriteExtra(sprite, [id = member.id, who = member.name](auto) {
                createQuickPopup(
                    "Remove", fmt::format("Remove <cy>{}</c>? The invite will change so they can't come back with the old one.", who),
                    "Cancel", "Remove", [id](auto, bool yes) { if (yes) Session::get().kick(id); }
                );
            });
            button->setPosition({x + columnWidth - 16, y});
            removeMenu->addChild(button);
        }
        index++;
    }

    auto row = this->addRow(34);
    this->addButton(row, "Copy invite", GREEN, [] {
        clipboard::write(Session::get().invite());
        Notification::create("Invite copied", NotificationIcon::Success)->show();
    });
    this->addButton(row, "Leave", RED, [] { Session::get().leave(); });
    row->updateLayout();
}

} // namespace together
