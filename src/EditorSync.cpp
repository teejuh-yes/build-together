#include "EditorSync.hpp"
#include "Session.hpp"
#include "core/LevelText.hpp"

#include <Geode/utils/cocos.hpp>
#include <Geode/utils/random.hpp>

#include <algorithm>
#include <cmath>

using namespace geode::prelude;

namespace together {

namespace {
    using Clock = std::chrono::steady_clock;

    // Returns a check that stays true until the given time has passed.
    auto budget(double milliseconds) {
        auto end = Clock::now() + std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double, std::milli>(milliseconds)
        );
        return [end] { return Clock::now() < end; };
    }

    bool isPlaytesting(LevelEditorLayer* layer) {
        // Triggers move and recolor things during playback. None of that is an edit.
        return layer->m_playbackMode != PlaybackMode::Not || layer->m_playbackActive;
    }

    std::string signatureOf(std::string_view text) {
        auto info = objectInfo(text);
        if (!info) return "";
        return fmt::format("{}|{}|{}", info->id, std::lround(info->x * 4), std::lround(info->y * 4));
    }

    // The game sorts objects into a grid of sections, and each object remembers
    // its place. Removing an object whose place is wrong crashes the game.
    bool isInSection(LevelEditorLayer* layer, GameObject* object) {
        auto holds = [&](int a, int b) {
            int slot = object->m_innerSectionIndex;
            if (a < 0 || b < 0 || slot < 0) return false;
            if (a >= std::ssize(layer->m_sections) || a >= std::ssize(layer->m_sectionSizes)) return false;
            auto column = layer->m_sections[a];
            auto sizes = layer->m_sectionSizes[a];
            if (!column || !sizes || b >= std::ssize(*column) || b >= std::ssize(*sizes)) return false;
            auto section = (*column)[b];
            return section && slot < (*sizes)[b] && slot < std::ssize(*section) && (*section)[slot] == object;
        };
        return holds(object->m_outerSectionIndex, object->m_middleSectionIndex)
            || holds(object->m_middleSectionIndex, object->m_outerSectionIndex);
    }
}

EditorSync* EditorSync::host(LevelEditorLayer* layer) {
    auto ret = new EditorSync();
    if (!ret->setup(layer)) {
        delete ret;
        return nullptr;
    }
    ret->autorelease();
    layer->addChild(ret);
    ret->scanStructure();
    ret->scanSettings();
    ret->m_replica.baseline(); // this all goes out as the starting level, not as changes
    return ret;
}

EditorSync* EditorSync::join(LevelEditorLayer* layer, State state, bool fresh) {
    auto ret = new EditorSync();
    if (!ret->setup(layer)) {
        delete ret;
        return nullptr;
    }
    ret->autorelease();
    layer->addChild(ret);
    ret->m_joining = true;
    ret->m_fresh = fresh;
    ret->m_joinState = std::move(state);
    return ret;
}

bool EditorSync::setup(LevelEditorLayer* layer) {
    if (!layer || !CCNode::init()) return false;
    m_layer = layer;
    m_keyPrefix = random::generate<uint64_t>();
    this->setID("sync"_spr);

    m_overlay = CCNode::create();
    m_overlay->setID("cursors"_spr);
    m_draw = CCDrawNode::create();
    m_overlay->addChild(m_draw);
    layer->m_objectLayer->addChild(m_overlay, 10000);

    this->scheduleUpdate();
    return true;
}

EditorSync::~EditorSync() {
    // The editor is closing, so the session cannot continue.
    if (!m_closed) Session::get().editorClosed(this);
}

void EditorSync::close() {
    if (m_closed) return;
    m_closed = true;
    this->unscheduleUpdate();
    if (m_overlay) m_overlay->removeFromParent();
    m_overlay = nullptr;
    m_draw = nullptr;
    // close() can be reached from our own update(), so do not delete ourselves yet.
    queueInMainThread([self = Ref(this)] { self->removeFromParent(); });
}

// ---- Tracking objects ----

std::string EditorSync::newKey() {
    return fmt::format("o:{:x}-{:x}", m_keyPrefix, m_keyCounter++);
}

std::string EditorSync::textOf(GameObject* object) const {
    std::string text = object->getSaveString(m_layer);
    while (!text.empty() && text.back() == ';') text.pop_back();
    return text;
}

void EditorSync::track(GameObject* object, std::string const& key) {
    m_byObject[object] = {key, object, m_generation};
    m_byKey[key] = object;
}

void EditorSync::untrack(GameObject* object) {
    auto it = m_byObject.find(object);
    if (it == m_byObject.end()) return;
    m_byKey.erase(it->second.key);
    m_byObject.erase(it);
}

void EditorSync::report(GameObject* object) {
    auto it = m_byObject.find(object);
    if (it == m_byObject.end()) return;
    auto text = this->textOf(object);
    if (!text.empty() && isSendable(it->second.key, text)) m_replica.local(it->second.key, std::move(text));
}

// Finds objects that were added or removed.
void EditorSync::scanStructure() {
    auto objects = m_layer->m_objects;
    if (!objects) return;
    size_t count = objects->count();
    auto begin = objects->data->arr;
    if (count == m_lastOrder.size() && std::equal(m_lastOrder.begin(), m_lastOrder.end(), begin)) return;

    m_generation++;
    for (size_t i = 0; i < count; i++) {
        auto object = static_cast<GameObject*>(begin[i]);
        auto it = m_byObject.find(object);
        if (it != m_byObject.end()) {
            it->second.generation = m_generation;
            continue;
        }
        this->track(object, this->newKey());
        this->report(object);
    }
    std::vector<GameObject*> gone;
    for (auto const& [object, tracked] : m_byObject) {
        if (tracked.generation != m_generation) gone.push_back(object);
    }
    for (auto object : gone) {
        m_replica.local(m_byObject[object].key, std::nullopt);
        this->untrack(object);
    }
    m_lastOrder.assign(begin, begin + count);
}

// Selected objects are the ones most likely to be changing right now.
void EditorSync::scanSelected() {
    auto ui = m_layer->m_editorUI;
    if (!ui) return;
    auto selected = ui->getSelectedObjects();
    if (!selected || selected->count() == 0) return;
    size_t count = selected->count();
    auto more = budget(3);
    for (size_t n = 0; n < count && more(); n++) {
        m_selectedIndex = (m_selectedIndex + 1) % count;
        this->report(static_cast<GameObject*>(selected->objectAtIndex(m_selectedIndex)));
    }
}

// Works through the whole level a little per frame, to catch changes that happen
// without a selection, such as undo.
void EditorSync::scanRolling() {
    size_t count = m_lastOrder.size();
    auto more = budget(0.7);
    for (size_t n = 0; n < count && more(); n++) {
        m_rollingIndex = (m_rollingIndex + 1) % count;
        this->report(static_cast<GameObject*>(m_lastOrder[m_rollingIndex]));
    }
}

State EditorSync::capture() const {
    auto const& all = m_replica.all();
    return State(all.begin(), all.end());
}

// ---- Applying other people's changes ----

bool EditorSync::isHeld(std::string const& key) {
    auto it = m_byKey.find(key);
    return it != m_byKey.end() && it->second->m_isSelected;
}

bool EditorSync::read(std::string const& key, Value& out) {
    auto it = m_byKey.find(key);
    if (it == m_byKey.end()) return false;
    auto text = this->textOf(it->second);
    if (text.empty() || !isSendable(key, text)) return false;
    out = std::move(text);
    return true;
}

// Only trust the section check if it agrees with how this level really looks,
// so a wrong assumption about the game can never make things worse.
bool EditorSync::canCheckSections() {
    if (m_sectionsReadable) return *m_sectionsReadable;
    int checked = 0, good = 0;
    for (auto const& [object, tracked] : m_byObject) {
        checked++;
        good += isInSection(m_layer, object);
        if (checked >= 200) break;
    }
    if (checked == 0) return false;
    m_sectionsReadable = good * 2 > checked;
    log::info("Section check: {} of {} objects in place", good, checked);
    return *m_sectionsReadable;
}

// Makes an object safe to move or remove. False if it is not in the level.
bool EditorSync::ensureInSection(GameObject* object, char const* when) {
    if (!this->canCheckSections() || isInSection(m_layer, object)) return true;
    bool inLevel = m_layer->m_objects->containsObject(object);
    if (m_sectionWarnings++ < 50) {
        log::warn(
            "Object {} had no section {} (in level: {}, place: {}/{}/{})", object->m_objectID, when, inLevel,
            object->m_outerSectionIndex, object->m_middleSectionIndex, object->m_innerSectionIndex
        );
    }
    if (!inLevel) return false;
    // Other lists may still point at it, so never let it be freed.
    object->retain();
    m_layer->addToSection(object);
    return isInSection(m_layer, object);
}

void EditorSync::removeObject(GameObject* object) {
    m_graveyard.emplace_back(object);
    while (m_graveyard.size() > 256) m_graveyard.pop_front();
    m_removed.insert(object);
    this->untrack(object);
    if (this->ensureInSection(object, "before removing")) {
        m_layer->removeObject(object, true);
    }
    else if (m_layer->m_objects->containsObject(object)) {
        // Could not be repaired. Hiding it is better than crashing.
        object->retain();
        m_layer->m_objects->removeObject(object);
        object->setVisible(false);
    }
}

Value EditorSync::apply(std::string const& key, Value const& value) {
    if (!key.starts_with("o:")) {
        if (value) m_settings[key] = *value;
        else m_settings.erase(key);
        m_changedSettings.insert(key);
        return value;
    }

    auto it = m_byKey.find(key);
    GameObject* existing = it == m_byKey.end() ? nullptr : it->second;
    if (!value) {
        if (existing) this->removeObject(existing);
        return std::nullopt;
    }
    if (!isSendable(key, *value)) return value;

    if (existing) {
        // Moving keeps the same object, which is smoother and keeps undo working.
        auto move = moveBetween(this->textOf(existing), *value);
        if (move && this->ensureInSection(existing, "before moving")) {
            m_layer->m_editorUI->moveObject(existing, ccp(move->first, move->second));
            this->ensureInSection(existing, "after moving");
            auto text = this->textOf(existing);
            auto now = objectInfo(text), wanted = objectInfo(*value);
            if (now && wanted && std::abs(now->x - wanted->x) < 0.05 && std::abs(now->y - wanted->y) < 0.05) {
                return text;
            }
        }
    }

    auto made = m_layer->createObjectsFromString(*value, true, true);
    // An object this version of the game cannot make is still kept in the session.
    if (!made || made->count() == 0) return value;
    auto object = static_cast<GameObject*>(made->objectAtIndex(0));
    if (existing) this->removeObject(existing);
    this->track(object, key);
    this->ensureInSection(object, "after creating");
    auto text = this->textOf(object);
    return text.empty() ? value : Value{text};
}

// Undoing an action on an object that has since been replaced would remove or
// restore something that is not in the level, so drop those undo steps.
void EditorSync::forgetRemovedUndo() {
    if (m_removed.empty()) return;
    auto touchesRemoved = [&](UndoObject* undo) {
        if (undo->m_objectCopy && m_removed.contains(undo->m_objectCopy->m_object)) return true;
        if (!undo->m_objects) return false;
        for (unsigned i = 0; i < undo->m_objects->count(); i++) {
            auto entry = undo->m_objects->objectAtIndex(i);
            auto object = undo->m_command == UndoCommand::Transform
                ? static_cast<GameObjectCopy*>(entry)->m_object
                : static_cast<GameObject*>(entry);
            if (m_removed.contains(object)) return true;
        }
        return false;
    };
    for (auto list : {m_layer->m_undoObjects, m_layer->m_redoObjects}) {
        if (!list) continue;
        for (int i = static_cast<int>(list->count()) - 1; i >= 0; i--) {
            if (touchesRemoved(static_cast<UndoObject*>(list->objectAtIndex(i)))) list->removeObjectAtIndex(i);
        }
    }
    m_removed.clear();
    if (m_layer->m_editorUI) m_layer->m_editorUI->updateButtons();
}

// ---- Level settings, colors and song ----

std::map<std::string, std::string> EditorSync::readSettings() const {
    std::map<std::string, std::string> out;
    std::string text = m_layer->m_levelSettings->getSaveString();
    while (!text.empty() && text.back() == ';') text.pop_back();
    for (auto& [key, value] : splitSettings(text)) {
        if (isSendable(key, value)) out[std::move(key)] = std::move(value);
    }
    auto level = m_layer->m_level;
    out["m:song"] = std::to_string(level->m_songID);
    out["m:track"] = std::to_string(level->m_audioTrack);
    return out;
}

void EditorSync::scanSettings() {
    auto live = this->readSettings();
    for (auto const& [key, value] : live) m_replica.local(key, value);
    for (auto const& [key, value] : m_settings) {
        if (!live.contains(key)) m_replica.local(key, std::nullopt);
    }
    m_settings = std::move(live);
}

void EditorSync::applyChangedSettings() {
    if (m_changedSettings.empty()) return;
    auto settings = m_layer->m_levelSettings;
    bool general = false;

    for (auto const& key : m_changedSettings) {
        auto it = m_settings.find(key);
        if (key.starts_with("k:")) {
            general = true;
        }
        else if (key.starts_with("c:")) {
            auto action = settings->m_effectManager->getColorAction(numFromString<int>(key.substr(2)).unwrapOr(0));
            if (!action) continue;
            action->m_fromColor = action->m_toColor = {255, 255, 255};
            action->m_fromOpacity = action->m_toOpacity = 1.f;
            action->m_blending = false;
            action->m_playerColor = -1;
            action->m_copyID = 0;
            action->m_copyOpacity = false;
            action->m_copyHSV = {0.f, 1.f, 1.f, false, false};
            if (it != m_settings.end()) action->setupFromString(it->second);
            action->m_color = action->m_fromColor;
        }
        else if (it != m_settings.end()) {
            auto number = numFromString<int>(it->second).unwrapOr(0);
            if (key == "m:song") m_layer->m_level->m_songID = number;
            if (key == "m:track") m_layer->m_level->m_audioTrack = number;
        }
    }

    if (general) {
        // Let the game parse the text, then copy the result over the live settings.
        if (auto parsed = LevelSettingsObject::objectFromString(joinSettings(m_settings))) {
            #define COPY(name) settings->name = parsed->name
            COPY(m_startMode); COPY(m_startSpeed); COPY(m_startMini); COPY(m_startDual);
            COPY(m_mirrorMode); COPY(m_rotateGameplay); COPY(m_twoPlayerMode); COPY(m_platformerMode);
            COPY(m_songOffset); COPY(m_fadeIn); COPY(m_fadeOut); COPY(m_dontReset);
            COPY(m_backgroundIndex); COPY(m_groundIndex); COPY(m_fontIndex); COPY(m_middleGroundIndex);
            COPY(m_startsWithStartPos); COPY(m_isFlipped); COPY(m_reverseGameplay);
            COPY(m_targetOrder); COPY(m_targetChannel); COPY(m_guidelineString);
            COPY(m_groundLineIndex); COPY(m_propertykA23); COPY(m_propertykA24);
            COPY(m_noTimePenalty); COPY(m_propertykA44); COPY(m_nextFreeID);
            COPY(m_resetCamera); COPY(m_spawnGroup); COPY(m_allowMultiRotation);
            COPY(m_enablePlayerSqueeze); COPY(m_fixGravityBug); COPY(m_fixNegativeScale);
            COPY(m_fixRobotJump); COPY(m_dynamicLevelHeight); COPY(m_sortGroups);
            COPY(m_fixRadiusCollision); COPY(m_enable22Changes); COPY(m_allowStaticRotate);
            COPY(m_reverseSync); COPY(m_decreaseBoostSlide); COPY(m_enableImpulseFix);
            COPY(m_disableStartPos); COPY(m_player2SpawnGroup); COPY(m_namedGroups);
            COPY(m_namedGroupsOrder);
            #undef COPY
            settings->m_guidelinesUpdated = true;
        }
    }
    m_layer->levelSettingsUpdated();
    m_layer->updateLevelColors();

    // The game may write the same settings slightly differently. Accept its
    // version as agreed instead of sending it back as a change of ours.
    auto live = this->readSettings();
    for (auto const& key : m_changedSettings) {
        auto it = live.find(key);
        m_replica.seed(key, it == live.end() ? Value{} : Value{it->second});
    }
    m_changedSettings.clear();
}

// ---- Joining ----

std::string buildLevelString(State const& state) {
    auto text = joinSettings(state);
    for (auto const& [key, value] : state) {
        if (key.starts_with("o:") && isSendable(key, value)) text += ";" + value;
    }
    text += ";";
    std::string packed = ZipUtils::compressString(text, false, 6, 0);
    if (std::string(ZipUtils::decompressString(packed, false, 0)) != text) return "";
    return packed;
}

// Works out which loaded object is which entry in the shared level.
void EditorSync::finishJoining() {
    std::unordered_map<std::string, std::deque<size_t>> byText, bySignature;
    std::vector<bool> used(m_joinState.size());
    for (size_t i = 0; i < m_joinState.size(); i++) {
        auto const& [key, value] = m_joinState[i];
        if (!key.starts_with("o:")) continue;
        byText[value].push_back(i);
        if (m_fresh) bySignature[signatureOf(value)].push_back(i);
    }
    auto take = [&](auto& index, std::string const& what) -> std::optional<size_t> {
        auto it = index.find(what);
        if (it == index.end()) return std::nullopt;
        while (!it->second.empty()) {
            auto i = it->second.front();
            it->second.pop_front();
            if (!used[i]) {
                used[i] = true;
                return i;
            }
        }
        return std::nullopt;
    };

    if (m_layer->m_editorUI) m_layer->m_editorUI->deselectAll();
    std::vector<std::pair<GameObject*, std::string>> unmatched;
    for (auto object : CCArrayExt<GameObject*>(m_layer->m_objects)) {
        auto text = this->textOf(object);
        if (auto i = take(byText, text)) {
            this->track(object, m_joinState[*i].first);
            m_replica.seed(m_joinState[*i].first, text);
        }
        else unmatched.emplace_back(object, std::move(text));
    }
    size_t removed = 0;
    for (auto& [object, text] : unmatched) {
        // A freshly loaded object can be the same one with its text tidied up.
        auto i = m_fresh ? take(bySignature, signatureOf(text)) : std::nullopt;
        if (!i) {
            this->removeObject(object);
            removed++;
            continue;
        }
        this->track(object, m_joinState[*i].first);
        m_replica.seed(m_joinState[*i].first, text);
        m_joinState[*i].second = text;
    }

    m_settings = this->readSettings();
    for (auto const& [key, value] : m_settings) m_replica.seed(key, value);
    if (m_fresh) {
        std::erase_if(m_joinState, [&](auto& entry) {
            if (entry.first.starts_with("o:")) return false;
            auto it = m_settings.find(entry.first);
            if (it != m_settings.end()) entry.second = it->second;
            return it == m_settings.end();
        });
        for (auto const& [key, value] : m_settings) {
            if (std::none_of(m_joinState.begin(), m_joinState.end(), [&](auto& e) { return e.first == key; })) {
                m_joinState.emplace_back(key, value);
            }
        }
    }
    // Whatever still differs is applied like any other change.
    m_replica.resync(m_joinState, 0);
    log::info("Joined: {} objects matched, {} removed", m_byObject.size(), removed);
    m_joinState.clear();
    m_joinState.shrink_to_fit();
    m_joining = false;
}

// ---- Every frame ----

void EditorSync::update(float dt) {
    if (m_closed) return;
    auto keepAlive = Ref(this);

    if (m_joining) {
        // Give the editor a moment to finish setting itself up.
        if (m_layer->m_initializing || ++m_joinFrames < 3) return;
        this->finishJoining();
    }

    if (!isPlaytesting(m_layer)) {
        this->scanStructure();
        this->scanRolling();
        m_sinceSelected += dt;
        if (m_sinceSelected > 0.12f) {
            m_sinceSelected = 0;
            this->scanSelected();
        }
        m_sinceSettings += dt;
        if (m_sinceSettings > 0.4f) {
            m_sinceSettings = 0;
            this->scanSettings();
        }
        m_replica.process(budget(5));
        m_replica.retryDeferred(budget(2));
        this->applyChangedSettings();
        this->forgetRemovedUndo();
    }

    this->drawOthers(dt);
    Session::get().update(); // may close us
}

// ---- Showing other people ----

Presence EditorSync::presence() const {
    Presence out;
    auto screen = CCDirector::get()->getWinSize();
    auto point = GEODE_DESKTOP(getMousePos()) GEODE_MOBILE(ccp(screen.width / 2, screen.height / 2));
    auto world = m_layer->m_objectLayer->convertToNodeSpace(point);
    out.x = std::round(world.x);
    out.y = std::round(world.y);
    if (auto selected = m_layer->m_editorUI ? m_layer->m_editorUI->getSelectedObjects() : nullptr) {
        for (unsigned i = 0; i < selected->count() && out.selected.size() < 60; i++) {
            auto it = m_byObject.find(static_cast<GameObject*>(selected->objectAtIndex(i)));
            if (it != m_byObject.end()) out.selected.push_back(it->second.key);
        }
    }
    return out;
}

void EditorSync::drawOthers(float dt) {
    if (!m_overlay) return;
    m_overlay->setVisible(!isPlaytesting(m_layer));
    m_draw->clear();
    float unit = 1.f / std::max(0.05f, m_layer->m_objectLayer->getScale()); // same size at any zoom

    std::unordered_set<int> here;
    for (auto const& member : Session::get().members()) {
        if (member.isMe || !member.presence) continue;
        here.insert(member.id);
        auto color = colorOf(member.id);
        ccColor4F line{color.r / 255.f, color.g / 255.f, color.b / 255.f, 1.f};
        auto target = ccp(member.presence->x, member.presence->y);

        auto [it, isNew] = m_cursors.try_emplace(member.id);
        auto& cursor = it->second;
        if (isNew) {
            cursor.label = CCLabelBMFont::create(member.name.c_str(), "chatFont.fnt");
            cursor.label->setAnchorPoint({0, 1});
            cursor.label->setColor(color);
            m_overlay->addChild(cursor.label);
            cursor.shown = target;
        }
        cursor.shown = cursor.shown + (target - cursor.shown) * std::min(1.f, dt * 12.f);
        cursor.label->setPosition(cursor.shown + ccp(9, -10) * unit);
        cursor.label->setScale(0.7f * unit);

        CCPoint arrow[] = {cursor.shown, cursor.shown + ccp(0, -14) * unit, cursor.shown + ccp(10, -10) * unit};
        m_draw->drawPolygon(arrow, 3, line, 0.6f * unit, {0, 0, 0, 1});

        for (auto const& key : member.presence->selected) {
            auto object = m_byKey.find(key);
            if (object == m_byKey.end()) continue;
            auto rect = m_layer->getObjectRect(object->second, false, false);
            m_draw->drawRect(rect, {line.r, line.g, line.b, 0.15f}, 0.8f * unit, line);
        }
    }
    std::erase_if(m_cursors, [&](auto& entry) {
        if (here.contains(entry.first)) return false;
        entry.second.label->removeFromParent();
        return true;
    });
}

} // namespace together
