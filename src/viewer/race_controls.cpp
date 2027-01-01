#include "viewer/race_controls.h"

#include "app/app_preferences.h"
#include "viewer/race_viewer_controller.h"

#include <QGuiApplication>
#include <QKeyEvent>
#include <QKeySequence>
#include <QQuickWindow>
#include <QQuickItem>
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
    // the accent keys, which type nothing by themselves (^ on an AZERTY keyboard)
    switch (key) {
    case Qt::Key_Dead_Grave: return QStringLiteral("`");
    case Qt::Key_Dead_Acute: return QStringLiteral("´");
    case Qt::Key_Dead_Circumflex: return QStringLiteral("^");
    case Qt::Key_Dead_Tilde: return QStringLiteral("~");
    case Qt::Key_Dead_Diaeresis: return QStringLiteral("¨");
    default: break;
    }
    if (key > 0x20 && key < Qt::Key_Escape && QChar::isPrint(static_cast<char32_t>(key))) {
        const char32_t character = QChar::toUpper(static_cast<char32_t>(key));
        return QString::fromUcs4(&character, 1);
    }
    // Pause, Menu, Volume Up...: Qt's name, when it has one
    const QString name = QKeySequence(key).toString(QKeySequence::NativeText);
    const QKeySequence named = QKeySequence::fromString(name, QKeySequence::NativeText);
    return !name.isEmpty() && named.count() == 1 && named[0].toCombined() == key ? name
                                                                               : QStringLiteral("#%1").arg(key);
}

// Where a key sits, as PC keyboards number their keys (2 to 11: the row of
// numbers; 16: a US keyboard's Q). 0: not known.
int KeyPlace(quint32 nativeScanCode) {
#if defined(Q_OS_WIN)
    return nativeScanCode < 0x100u ? static_cast<int>(nativeScanCode) : 0;   // (above: the keys beside the main block)
#elif defined(Q_OS_LINUX)
    return nativeScanCode > 8u && nativeScanCode < 0x100u ? static_cast<int>(nativeScanCode) - 8 : 0;
#else
    Q_UNUSED(nativeScanCode)
    return 0;
#endif
}

// A letter of another script (Russian, Greek...) as the Latin key at its
// place, which the race's keys are named by; any other key as it is.
int LatinKey(int key, quint32 nativeScanCode, bool azerty) {
    if (key < 0x7f || key >= Qt::Key_Escape) return key;
    const auto character = static_cast<char32_t>(key);
    const QChar::Script script = QChar::script(character);
    if (!(QChar::isLetter(character) || QChar::isMark(character)) || script == QChar::Script_Latin ||
        script == QChar::Script_Common || script == QChar::Script_Inherited) {
        return key;
    }
    const int place = KeyPlace(nativeScanCode);
    const auto in = [place](int first, const QByteArray &row) {
        return place >= first && place < first + row.size() ? static_cast<int>(row.at(place - first)) : 0;
    };
    int latin = in(16, QByteArrayLiteral("QWERTYUIOP[]"));
    if (latin == 0) latin = in(30, QByteArrayLiteral("ASDFGHJKL;'`"));
    if (latin == 0) latin = in(44, QByteArrayLiteral("ZXCVBNM,./"));
    if (latin == 0) return key;
    if (azerty) {
        switch (latin) {
        case Qt::Key_Q: return Qt::Key_A;
        case Qt::Key_A: return Qt::Key_Q;
        case Qt::Key_W: return Qt::Key_Z;
        case Qt::Key_Z: return Qt::Key_W;
        default: break;
        }
    }
    return latin;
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
      lastGoTo_(app::AppPreferences::Instance().uiSetting(QStringLiteral("goToLast"), QString()).toString()) {
    // Core X11 can encode one auto-repeat as a release and press of the same
    // scan code at the same server timestamp. Depending on when those events
    // reach Qt, the otherwise-identical release may not be marked repeat.
    pendingVoiceRelease_.setSingleShot(true);
    pendingVoiceRelease_.setTimerType(Qt::PreciseTimer);
    pendingVoiceRelease_.setInterval(12);
    connect(&pendingVoiceRelease_, &QTimer::timeout, this, &RaceControls::finishVoiceKeyRelease);
}

void RaceControls::finishVoiceKeyRelease() {
    pendingVoiceRelease_.stop();
    releaseStamp_ = 0;
    releaseScan_ = 0;
    if (!heldVoiceKey_) return;
    heldVoiceKey_ = 0;
    auto *win = qobject_cast<QQuickWindow *>(keyWindow_.data());
    if (voiceKeyEnabled_ && win && win->isActive()) emit talkKey(false);
    else emit cancelTalkKey();
}

QObject *RaceControls::viewer() const { return viewer_.data(); }

void RaceControls::setViewer(QObject *viewer) {
    auto *const race = qobject_cast<RaceViewerController *>(viewer);
    if (race == viewer_) return;
    viewer_ = race;
    emit viewerChanged();
    if (viewer_ != nullptr) load();
}

void RaceControls::setKeyWindow(QObject *window) {
    if (keyWindow_ == window) return;
    if (keyWindow_) keyWindow_->removeEventFilter(this);
    pendingVoiceRelease_.stop();
    if (heldVoiceKey_) { heldVoiceKey_ = 0; emit cancelTalkKey(); }
    keyWindow_ = qobject_cast<QQuickWindow *>(window);
    if (keyWindow_) keyWindow_->installEventFilter(this);
    emit keyWindowChanged();
}

bool RaceControls::eventFilter(QObject *watched, QEvent *event) {
    if (!keyWindow_ || watched != keyWindow_) return false;
    auto *win = static_cast<QQuickWindow *>(watched);
    if (event->type() == QEvent::WindowDeactivate) {
        pendingVoiceRelease_.stop();
        if (heldVoiceKey_) { heldVoiceKey_ = 0; emit cancelTalkKey(); }
        return false;
    }
    const auto type = event->type();
    if (type != QEvent::ShortcutOverride && type != QEvent::KeyPress && type != QEvent::KeyRelease) return false;
    auto *key = static_cast<QKeyEvent *>(event);
    // Always consume the matching up edge even when a command changed focus.
    if (heldVoiceKey_ && key->key() == heldVoiceKey_ && pendingVoiceRelease_.isActive() && type == QEvent::KeyPress) {
        // Equal nonzero timestamp AND scan, not merely two fast key events.
        // A genuine rapid re-press with another timestamp is not swallowed.
        if (key->nativeScanCode() == releaseScan_ &&
            (key->isAutoRepeat() || key->timestamp() == releaseStamp_)) {
            pendingVoiceRelease_.stop();
            key->accept();
            return true;
        }
        finishVoiceKeyRelease();
    }
    if (heldVoiceKey_ && key->key() == heldVoiceKey_) {
        if (type == QEvent::KeyRelease && !key->isAutoRepeat()) {
            if (QGuiApplication::platformName() == QStringLiteral("xcb") &&
                key->nativeScanCode() && key->timestamp()) {
                releaseScan_ = key->nativeScanCode();
                releaseStamp_ = key->timestamp();
                pendingVoiceRelease_.start();
            } else {
                finishVoiceKeyRelease();
            }
        }
        key->accept(); return true;
    }
    if (!commandKeysEnabled_ || !win->isActive() || type == QEvent::KeyRelease) return false;
    bool editor = false;
    for (auto *i = win->activeFocusItem(); i; i = i->parentItem()) {
        // Leave dialogs, popups and their native navigation alone.
        if (i->inherits("QQuickPopupItem")) return false;
        editor |= i->flags().testFlag(QQuickItem::ItemAcceptsInputMethod)
               || i->inherits("QQuickTextInput") || i->inherits("QQuickTextEdit") || i->inherits("QQuickSpinBox");
    }
    const auto mods = int(key->modifiers()) & kModifierMask;
    const int pressed = boundKey(key->key(), key->nativeScanCode());
    if (editor && !mods) return false;
    auto bound = [&](const char *id) {
        return Contains(bindings_.value(QLatin1String(id)).toList(), Key(pressed, mods));
    };
    const bool cmd = bound("commandPalette") && (!editor || (mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)));
    const bool talk = voiceKeyEnabled_ && !editor && bound("voiceTalk");
    const bool play = !editor && key->key() == Qt::Key_Space && bound("pause");
    if (!cmd && !talk && !play) return false;
    key->accept();
    if (type == QEvent::KeyPress && !key->isAutoRepeat()) {
        if (cmd) emit commandFieldRequested();
        else if (talk) { heldVoiceKey_ = key->key(); emit talkKey(true); }
        else run(QStringLiteral("pause"), true, false);
    }
    return true;
}

bool RaceControls::azerty() const { return app::AppPreferences::Instance().keyboardIsAzerty(); }

QVariantList RaceControls::actions() const {
    QVariantList list{
            QVariantMap{{QStringLiteral("id"), QStringLiteral("voiceTalk")}, {QStringLiteral("label"), tr("Voice: talk / mute")}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("commandPalette")}, {QStringLiteral("label"), tr("Open command field")}},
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
            {QStringLiteral("voiceTalk"), QVariantList{Key(Qt::Key_V)}},
            {QStringLiteral("commandPalette"), QVariantList{Key(Qt::Key_E, Qt::ControlModifier)}},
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
    return Key(latinKey(event), event->property("modifiers").toInt() & kModifierMask);
}

int RaceControls::latinKey(QObject *event) const {
    if (event == nullptr) return 0;
    return LatinKey(event->property("key").toInt(), event->property("nativeScanCode").toUInt(), azerty());
}

int RaceControls::numberRowKey(QObject *event) const {
    if (event == nullptr) return 0;
    const int key = event->property("key").toInt();
    if (key >= Qt::Key_0 && key <= Qt::Key_9) return key;
    const int place = KeyPlace(event->property("nativeScanCode").toUInt());
    if (place < 2 || place > 11 || (event->property("modifiers").toInt() & kModifierMask) != 0 || binds(key)) return key;
    return place == 11 ? static_cast<int>(Qt::Key_0) : Qt::Key_1 + place - 2;
}

bool RaceControls::binds(int key) const {
    return std::any_of(bindings_.cbegin(), bindings_.cend(), [key](const QVariant &action) {
        const QVariantList list = action.toList();
        return std::any_of(list.begin(), list.end(), [key](const QVariant &value) {
            const QVariantMap binding = value.toMap();
            return !IsPad(binding) && binding.value(QStringLiteral("key")).toInt() == key;
        });
    });
}

int RaceControls::boundKey(int key, quint32 nativeScanCode) const {
    const int latin = LatinKey(key, nativeScanCode, azerty());
    return latin == key || binds(key) ? key : latin;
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
            actionForKey(boundKey(event->property("key").toInt(), event->property("nativeScanCode").toUInt()),
                         event->property("modifiers").toInt(), pressed);
    if (action.isEmpty() || action == "voiceTalk" || action == "commandPalette") return false;
    event->setProperty("accepted", true);
    const bool autoRepeat = event->property("isAutoRepeat").toBool();
    run(action, pressed, autoRepeat);
    if (action == QStringLiteral("rewind") && !autoRepeat) keyRewind_ = pressed ? viewer_ : nullptr;
    return true;
}

bool RaceControls::handleKey(int key, int modifiers, bool pressed, bool autoRepeat) {
    const QString action = actionForKey(key, modifiers, pressed);
    if (action.isEmpty()) return false;
    run(action, pressed, autoRepeat);
    return true;
}

void RaceControls::releaseKeys() {
    if (keyRewind_ != nullptr) keyRewind_->cancelRewind();
    keyRewind_ = nullptr;
}

bool RaceControls::handlePad(int button, bool pressed) {
    const QString action = actionForPad(button);
    if (action.isEmpty()) return false;
    run(action, pressed, false);
    return true;
}

void RaceControls::run(const QString &action, bool pressed, bool autoRepeat) {
    if (action == "voiceTalk") { if (voiceKeyEnabled_ && !autoRepeat) emit talkKey(pressed); return; }
    if (action == "commandPalette") { if (commandKeysEnabled_ && pressed && !autoRepeat) emit commandFieldRequested(); return; }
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
