#include "viewer/race_controls.h"

#include "app/app_preferences.h"
#include "viewer/race_viewer_controller.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <array>

namespace forevertas::viewer {
namespace {

constexpr int kModifierMask = Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier;
constexpr int kLargestSavestateCount = 12;

// SDL_GamepadButton values
enum Pad { A = 0, B, X, Y, Back, Guide, Start, LeftStick, RightStick, LeftShoulder, RightShoulder, Up, Down, Left, Right };

QVariantMap Key(int key, int modifiers = 0) {
    return {{QStringLiteral("key"), key}, {QStringLiteral("modifiers"), modifiers}};
}

QVariantMap Button(int button) { return {{QStringLiteral("pad"), button}}; }

bool IsPad(const QVariantMap &binding) { return binding.contains(QStringLiteral("pad")); }

bool SameBinding(const QVariantMap &a, const QVariantMap &b) {
    if (IsPad(a) || IsPad(b)) {
        return IsPad(a) && IsPad(b) &&
               a.value(QStringLiteral("pad")).toLongLong() == b.value(QStringLiteral("pad")).toLongLong();
    }
    return a.value(QStringLiteral("key")).toLongLong() == b.value(QStringLiteral("key")).toLongLong() &&
           a.value(QStringLiteral("modifiers")).toLongLong() == b.value(QStringLiteral("modifiers")).toLongLong();
}

bool Contains(const QVariantList &list, const QVariantMap &binding) {
    return std::any_of(list.begin(), list.end(),
                       [&binding](const QVariant &entry) { return SameBinding(entry.toMap(), binding); });
}

// The gamepad's own defaults: driving stays on the stick, the triggers, A
// and B (GamepadInput).
QVariantMap DefaultPadBindings() {
    return {{QStringLiteral("respawn"), QVariantList{Button(Y)}},
            {QStringLiteral("restart"), QVariantList{Button(Back)}},
            {QStringLiteral("pause"), QVariantList{Button(Start)}},
            {QStringLiteral("rewind"), QVariantList{Button(LeftShoulder)}},
            {QStringLiteral("stepBack"), QVariantList{Button(Left)}},
            {QStringLiteral("stepForward"), QVariantList{Button(Right)}},
            {QStringLiteral("slower"), QVariantList{Button(Down)}},
            {QStringLiteral("faster"), QVariantList{Button(Up)}}};
}

QString KeyName(int key) {
    switch (key) {
    case Qt::Key_Up: return QStringLiteral("↑");
    case Qt::Key_Down: return QStringLiteral("↓");
    case Qt::Key_Left: return QStringLiteral("←");
    case Qt::Key_Right: return QStringLiteral("→");
    case Qt::Key_Return: return RaceControls::tr("Enter");
    case Qt::Key_Enter: return RaceControls::tr("Keypad Enter");
    case Qt::Key_Delete: return RaceControls::tr("Delete");
    case Qt::Key_Backspace: return RaceControls::tr("Backspace");
    case Qt::Key_Space: return RaceControls::tr("Space");
    case Qt::Key_Tab: return RaceControls::tr("Tab");
    case Qt::Key_Escape: return RaceControls::tr("Esc");
    case Qt::Key_Insert: return RaceControls::tr("Insert");
    case Qt::Key_Home: return RaceControls::tr("Home");
    case Qt::Key_End: return RaceControls::tr("End");
    case Qt::Key_PageUp: return RaceControls::tr("Page Up");
    case Qt::Key_PageDown: return RaceControls::tr("Page Down");
    default: break;
    }
    if (key >= Qt::Key_F1 && key <= Qt::Key_F35) return QStringLiteral("F%1").arg(key - Qt::Key_F1 + 1);
    if (key >= 0x20 && key < 0x7f) return QString(QChar(key));
    return QStringLiteral("#%1").arg(key);
}

QString PadName(int button) {
    const std::array names{QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("X"), QStringLiteral("Y"),
                           RaceControls::tr("Back"), RaceControls::tr("Guide"), RaceControls::tr("Start"),
                           RaceControls::tr("Left stick"), RaceControls::tr("Right stick"), QStringLiteral("LB"),
                           QStringLiteral("RB"), RaceControls::tr("D-pad ↑"), RaceControls::tr("D-pad ↓"),
                           RaceControls::tr("D-pad ←"), RaceControls::tr("D-pad →")};
    return button >= 0 && button < static_cast<int>(names.size()) ? names[static_cast<std::size_t>(button)]
                                                                 : RaceControls::tr("Button %1").arg(button);
}

}  // namespace

RaceControls::RaceControls(QObject *parent)
    : QObject(parent),
      lastGoTo_(app::AppPreferences::Instance().uiSetting(QStringLiteral("goToLast"), QString()).toString()) {}

QObject *RaceControls::viewer() const { return viewer_.data(); }

void RaceControls::setViewer(QObject *viewer) {
    auto *const race = qobject_cast<RaceViewerController *>(viewer);
    if (race == viewer_) return;
    viewer_ = race;
    emit viewerChanged();
    if (viewer_ != nullptr) load();
}

bool RaceControls::azerty() const { return app::AppPreferences::Instance().keyboardIsAzerty(); }

QVariantList RaceControls::actions() const {
    QVariantList list{
            QVariantMap{{QStringLiteral("id"), QStringLiteral("accelerate")}, {QStringLiteral("label"), tr("Accelerate")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("brake")}, {QStringLiteral("label"), tr("Brake")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("left")}, {QStringLiteral("label"), tr("Steer left")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("right")}, {QStringLiteral("label"), tr("Steer right")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("respawn")}, {QStringLiteral("label"), tr("Respawn")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("restart")},
                        {QStringLiteral("label"), tr("Restart (play the inputs from the start)")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("pause")}, {QStringLiteral("label"), tr("Pause / play")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("rewind")}, {QStringLiteral("label"), tr("Rewind (held)")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("stepBack")}, {QStringLiteral("label"), tr("One tick back")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("stepForward")},
                        {QStringLiteral("label"), tr("One tick forward")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("slower")}, {QStringLiteral("label"), tr("Slower")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("faster")}, {QStringLiteral("label"), tr("Faster")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("goTo")},
                        {QStringLiteral("label"), tr("Go to... (type a time, +2, cp 3, finish...)")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("goToAgain")},
                        {QStringLiteral("label"), tr("Go to again (the last place typed)")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("nextCheckpoint")},
                        {QStringLiteral("label"), tr("Next checkpoint")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("previousCheckpoint")},
                        {QStringLiteral("label"), tr("Previous checkpoint")}}};
    for (int slot = 1; slot <= savestateCount_; ++slot) {
        list.push_back(QVariantMap{{QStringLiteral("id"), QStringLiteral("load%1").arg(slot)},
                                   {QStringLiteral("label"), tr("Load savestate %1").arg(slot)}});
    }
    for (int slot = 1; slot <= savestateCount_; ++slot) {
        list.push_back(QVariantMap{{QStringLiteral("id"), QStringLiteral("save%1").arg(slot)},
                                   {QStringLiteral("label"), tr("Save savestate %1").arg(slot)}});
    }
    return list;
}

QStringList RaceControls::actionIds() const {
    QStringList ids;
    for (const QVariant &action : actions()) ids.push_back(action.toMap().value(QStringLiteral("id")).toString());
    return ids;
}

QVariantMap RaceControls::defaultBindings() const {
    QVariantMap result{
            {QStringLiteral("accelerate"), QVariantList{Key(Qt::Key_Up)}},
            {QStringLiteral("brake"), QVariantList{Key(Qt::Key_Down)}},
            {QStringLiteral("left"), QVariantList{Key(Qt::Key_Left)}},
            {QStringLiteral("right"), QVariantList{Key(Qt::Key_Right)}},
            {QStringLiteral("respawn"), QVariantList{Key(Qt::Key_Return), Key(Qt::Key_Backspace)}},
            {QStringLiteral("restart"), QVariantList{Key(Qt::Key_Delete)}},
            {QStringLiteral("pause"), QVariantList{Key(Qt::Key_Space)}},
            {QStringLiteral("rewind"), QVariantList{Key(Qt::Key_R)}},
            {QStringLiteral("stepBack"), QVariantList{Key(Qt::Key_D)}},
            {QStringLiteral("stepForward"), QVariantList{Key(Qt::Key_F)}},
            {QStringLiteral("slower"), QVariantList{Key(azerty() ? Qt::Key_A : Qt::Key_Q)}},
            {QStringLiteral("faster"), QVariantList{Key(Qt::Key_E)}},
            {QStringLiteral("goTo"), QVariantList{Key(Qt::Key_G, Qt::ControlModifier)}},
            {QStringLiteral("goToAgain"), QVariantList{}},
            {QStringLiteral("nextCheckpoint"), QVariantList{Key(Qt::Key_PageDown)}},
            {QStringLiteral("previousCheckpoint"), QVariantList{Key(Qt::Key_PageUp)}}};
    const QVariantMap pads = DefaultPadBindings();
    for (auto pad = pads.cbegin(); pad != pads.cend(); ++pad) {
        result[pad.key()] = result.value(pad.key()).toList() + pad.value().toList();
    }
    for (int slot = 1; slot <= kLargestSavestateCount; ++slot) {
        result.insert(QStringLiteral("load%1").arg(slot), QVariantList{Key(Qt::Key_F1 + slot - 1)});
        result.insert(QStringLiteral("save%1").arg(slot), QVariantList{Key(Qt::Key_F1 + slot - 1, Qt::ShiftModifier)});
    }
    return result;
}

void RaceControls::load() {
    app::AppPreferences &preferences = app::AppPreferences::Instance();
    savestateCount_ = std::clamp(preferences.uiSetting(QStringLiteral("savestateCount"), 4).toInt(), 1,
                                 kLargestSavestateCount);
    const QVariantMap defaults = defaultBindings();
    const QString stored = preferences.uiSetting(QStringLiteral("raceKeys"), QString()).toString();
    const QVariantMap saved = QJsonDocument::fromJson(stored.toUtf8()).object().toVariantMap();
    // Actions newer than the saved keys get their defaults, on keys nothing uses.
    const auto savedUses = [&saved](const QVariantMap &binding) {
        return std::any_of(saved.cbegin(), saved.cend(), [&binding](const QVariant &list) {
            return list.typeId() == QMetaType::QVariantList && Contains(list.toList(), binding);
        });
    };
    QVariantMap merged;
    for (auto entry = defaults.cbegin(); entry != defaults.cend(); ++entry) {
        const QVariant mine = saved.value(entry.key());
        if (mine.typeId() == QMetaType::QVariantList) {
            merged.insert(entry.key(), mine);
        } else if (!stored.isEmpty()) {
            QVariantList kept;
            for (const QVariant &binding : entry.value().toList()) {
                if (!savedUses(binding.toMap())) kept.push_back(binding);
            }
            merged.insert(entry.key(), kept);
        } else {
            merged.insert(entry.key(), entry.value());
        }
    }
    // Keys saved before the gamepad had actions: its defaults join them, on
    // the buttons nothing uses.
    const bool padsAdded = stored.isEmpty() ||
                           preferences.uiSetting(QStringLiteral("racePadDefaults"), false).toBool();
    if (!padsAdded) {
        const QVariantMap pads = DefaultPadBindings();
        for (auto pad = pads.cbegin(); pad != pads.cend(); ++pad) {
            QVariantList list = merged.value(pad.key()).toList();
            if (std::any_of(list.begin(), list.end(), [](const QVariant &b) { return IsPad(b.toMap()); })) continue;
            for (const QVariant &binding : pad.value().toList()) {
                const bool used = std::any_of(merged.cbegin(), merged.cend(), [&binding](const QVariant &other) {
                    return Contains(other.toList(), binding.toMap());
                });
                if (!used) list.push_back(binding);
            }
            merged.insert(pad.key(), list);
        }
    }
    bindings_ = merged;
    if (viewer_ != nullptr) viewer_->setSavestateCount(savestateCount_);
    ++revision_;
    emit bindingsChanged();
    // The first launch keeps the keys picked for this keyboard; later ones
    // keep what was set, whatever the keyboard.
    if (stored.isEmpty() || !padsAdded) {
        preferences.setUiSetting(QStringLiteral("racePadDefaults"), true);
        save();
    }
}

void RaceControls::save() {
    app::AppPreferences &preferences = app::AppPreferences::Instance();
    preferences.setUiSetting(QStringLiteral("raceKeys"),
                             QString::fromUtf8(QJsonDocument(QJsonObject::fromVariantMap(bindings_))
                                                       .toJson(QJsonDocument::Compact)));
    preferences.setUiSetting(QStringLiteral("savestateCount"), savestateCount_);
    if (viewer_ != nullptr) viewer_->setSavestateCount(savestateCount_);
    ++revision_;
    emit bindingsChanged();
}

void RaceControls::setBinding(const QString &action, int index, const QVariant &binding) {
    const QVariantMap chosen = binding.toMap();
    const bool adding = binding.isValid() && !binding.isNull() && !chosen.isEmpty();
    QVariantList list = bindings_.value(action).toList();
    if (adding) {
        while (list.size() <= index) list.push_back(QVariant());
        list[index] = chosen;
    } else if (index >= 0 && index < list.size()) {
        list.removeAt(index);
    }
    QVariantList kept;
    for (const QVariant &entry : list) {
        if (entry.isValid() && !entry.toMap().isEmpty()) kept.push_back(entry);
    }
    bindings_.insert(action, kept);
    // A key or button does one thing: it leaves any other action it was on.
    if (adding) {
        for (auto entry = bindings_.begin(); entry != bindings_.end(); ++entry) {
            if (entry.key() == action) continue;
            QVariantList others;
            for (const QVariant &other : entry.value().toList()) {
                if (!SameBinding(other.toMap(), chosen)) others.push_back(other);
            }
            entry.value() = others;
        }
    }
    save();
}

void RaceControls::setSavestates(int count) {
    savestateCount_ = std::clamp(count, 1, kLargestSavestateCount);
    save();
}

void RaceControls::resetAll() {
    bindings_ = defaultBindings();
    savestateCount_ = 4;
    save();
}

QVariantMap RaceControls::bindingFromEvent(QObject *event) const {
    if (event == nullptr) return {};
    return Key(event->property("key").toInt(), event->property("modifiers").toInt() & kModifierMask);
}

QString RaceControls::bindingText(const QVariant &value) const {
    const QVariantMap binding = value.toMap();
    if (binding.isEmpty()) return {};
    if (IsPad(binding)) return QStringLiteral("🎮 ") + PadName(binding.value(QStringLiteral("pad")).toInt());
    const int modifiers = binding.value(QStringLiteral("modifiers")).toInt();
    QString text;
    if (modifiers & Qt::ControlModifier) text += QStringLiteral("Ctrl+");
    if (modifiers & Qt::AltModifier) text += QStringLiteral("Alt+");
    if (modifiers & Qt::MetaModifier) text += QStringLiteral("Meta+");
    if (modifiers & Qt::ShiftModifier) text += QStringLiteral("Shift+");
    return text + KeyName(binding.value(QStringLiteral("key")).toInt());
}

QString RaceControls::keyText(const QString &action) const {
    const QVariantList list = bindings_.value(action).toList();
    return list.isEmpty() ? QString() : bindingText(list.front());
}

QString RaceControls::actionForKey(int key, int eventModifiers, bool pressed) const {
    const int modifiers = eventModifiers & kModifierMask;
    QString loose;
    for (const QString &id : actionIds()) {
        for (const QVariant &value : bindings_.value(id).toList()) {
            const QVariantMap binding = value.toMap();
            if (IsPad(binding) || binding.value(QStringLiteral("key")).toInt() != key) continue;
            const int bound = binding.value(QStringLiteral("modifiers")).toInt();
            if (bound == modifiers) return id;
            if ((!pressed || (bound == 0 && modifiers == Qt::ShiftModifier)) && loose.isEmpty()) loose = id;
        }
    }
    // The keypad's Enter is Enter.
    if (loose.isEmpty() && key == Qt::Key_Enter) return actionForKey(Qt::Key_Return, eventModifiers, pressed);
    return loose;
}

QString RaceControls::actionForPad(int button) const {
    for (const QString &id : actionIds()) {
        const QVariantList list = bindings_.value(id).toList();
        if (std::any_of(list.begin(), list.end(), [button](const QVariant &value) {
                const QVariantMap binding = value.toMap();
                return IsPad(binding) && binding.value(QStringLiteral("pad")).toInt() == button;
            })) {
            return id;
        }
    }
    return {};
}

bool RaceControls::handle(QObject *event, bool pressed) {
    if (event == nullptr) return false;
    const QString action =
            actionForKey(event->property("key").toInt(), event->property("modifiers").toInt(), pressed);
    if (action.isEmpty()) return false;
    event->setProperty("accepted", true);
    run(action, pressed, event->property("isAutoRepeat").toBool());
    return true;
}

bool RaceControls::handleKey(int key, int modifiers, bool pressed, bool autoRepeat) {
    const QString action = actionForKey(key, modifiers, pressed);
    if (action.isEmpty()) return false;
    run(action, pressed, autoRepeat);
    return true;
}

bool RaceControls::handlePad(int button, bool pressed) {
    const QString action = actionForPad(button);
    if (action.isEmpty()) return false;
    run(action, pressed, false);
    return true;
}

void RaceControls::run(const QString &action, bool pressed, bool autoRepeat) {
    if (viewer_ == nullptr) return;
    RaceViewerController &viewer = *viewer_;
    const bool once = pressed && !autoRepeat;
    if (action == QStringLiteral("accelerate") || action == QStringLiteral("brake") ||
        action == QStringLiteral("left") || action == QStringLiteral("right")) {
        if (!autoRepeat) viewer.setManualInput(action, pressed);
    } else if (action == QStringLiteral("respawn")) {
        if (once && viewer.manualDriving()) viewer.respawnManualDrive();
    } else if (action == QStringLiteral("restart")) {
        if (once) viewer.restartRun();
    } else if (action == QStringLiteral("pause")) {
        if (once) viewer.togglePlayback();
    } else if (action == QStringLiteral("rewind")) {
        if (once) viewer.beginRewind();
        else if (!pressed && !autoRepeat) viewer.endRewind();
    } else if (action == QStringLiteral("stepBack")) {
        if (pressed) viewer.stepTick(-1);
    } else if (action == QStringLiteral("stepForward")) {
        if (pressed) viewer.stepTick(1);
    } else if (action == QStringLiteral("slower")) {
        if (once) viewer.slower();
    } else if (action == QStringLiteral("faster")) {
        if (once) viewer.faster();
    } else if (action == QStringLiteral("goTo")) {
        if (once) emit goToRequested();
    } else if (action == QStringLiteral("goToAgain")) {
        if (pressed && !lastGoTo_.isEmpty()) viewer.goTo(lastGoTo_);
    } else if (action == QStringLiteral("nextCheckpoint")) {
        if (pressed) viewer.goTo(QStringLiteral("next"));
    } else if (action == QStringLiteral("previousCheckpoint")) {
        if (pressed) viewer.goTo(QStringLiteral("prev"));
    } else if (once && action.startsWith(QStringLiteral("load"))) {
        viewer.loadState(action.mid(4).toInt() - 1);
    } else if (once && action.startsWith(QStringLiteral("save"))) {
        viewer.saveState(action.mid(4).toInt() - 1);
    }
}

QString RaceControls::goTo(const QString &text) {
    if (viewer_ == nullptr) return {};
    const QString error = viewer_->goTo(text);
    if (error.isEmpty()) {
        lastGoTo_ = text.trimmed();
        app::AppPreferences::Instance().setUiSetting(QStringLiteral("goToLast"), lastGoTo_);
        emit lastGoToChanged();
    }
    return error;
}

}  // namespace forevertas::viewer
