#ifndef FOREVERTAS_VIEWER_RACE_CONTROLS_H
#define FOREVERTAS_VIEWER_RACE_CONTROLS_H

#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

namespace forevertas::viewer {

class RaceViewerController;

// The race's keys and gamepad buttons (QML: RaceControls): which do what
// (the user's choice, saved), and what a key or a button does with them.
// A binding: {key, modifiers} or {pad} (an SDL gamepad button).
class RaceControls : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject *viewer READ viewer WRITE setViewer NOTIFY viewerChanged)
    Q_PROPERTY(QObject *keyWindow READ keyWindow WRITE setKeyWindow NOTIFY keyWindowChanged)
    Q_PROPERTY(bool commandKeysEnabled MEMBER commandKeysEnabled_)
    Q_PROPERTY(bool voiceKeyEnabled MEMBER voiceKeyEnabled_)
    // Keyboards whose letters sit like AZERTY ones: the defaults follow the
    // keys' places (QWERTY Q is AZERTY A).
    Q_PROPERTY(bool azerty READ azerty CONSTANT)
    Q_PROPERTY(int savestateCount READ savestateCount NOTIFY bindingsChanged)
    // Every action, savestates included, in the order shown: [{id, label}]
    Q_PROPERTY(QVariantList actions READ actions NOTIFY bindingsChanged)
    // action id -> [binding]
    Q_PROPERTY(QVariantMap bindings READ bindings NOTIFY bindingsChanged)
    Q_PROPERTY(int revision READ revision NOTIFY bindingsChanged)
    // The last place gone to by typing it ("Go to again" goes there again).
    Q_PROPERTY(QString lastGoTo READ lastGoTo NOTIFY lastGoToChanged)

public:
    explicit RaceControls(QObject *parent = nullptr);

    QObject *viewer() const;
    void setViewer(QObject *viewer);
    bool azerty() const;
    QObject *keyWindow() const { return keyWindow_; }
    void setKeyWindow(QObject *window);
    int savestateCount() const { return savestateCount_; }
    QVariantList actions() const;
    QVariantMap bindings() const { return bindings_; }
    int revision() const { return revision_; }
    QString lastGoTo() const { return lastGoTo_; }

    // `binding` at `index` of an action's list (null: removes it); a key or
    // button does one thing, so it leaves any other action.
    Q_INVOKABLE void setBinding(const QString &action, int index, const QVariant &binding);
    Q_INVOKABLE void setSavestates(int count);
    Q_INVOKABLE void resetAll();
    // A key event's binding (its Latin key and the modifiers that count).
    Q_INVOKABLE QVariantMap bindingFromEvent(QObject *event) const;
    // A key event's key; on a keyboard of another script (Russian, Greek...)
    // the Latin one at its place, which the race's keys are named by.
    Q_INVOKABLE int latinKey(QObject *event) const;
    // The number of a key of the row of numbers, also where it types
    // something else without Shift (& on AZERTY is 1), unless that is a race
    // key; any other key as it is.
    Q_INVOKABLE int numberRowKey(QObject *event) const;
    // A binding as shown: "Ctrl+G", "🎮 LB".
    Q_INVOKABLE QString bindingText(const QVariant &binding) const;
    // The first key of an action, as hints show it.
    Q_INVOKABLE QString keyText(const QString &action) const;
    // The action a key is bound to: the exact keys first; a key bound
    // without modifiers also answers with Shift (steering while Shift is
    // held), and a release answers whatever modifiers are left.
    Q_INVOKABLE QString actionForKey(int key, int modifiers, bool pressed) const;
    Q_INVOKABLE QString actionForPad(int button) const;
    // A key in the race view (a QML KeyEvent, accepted when it is a race
    // key) or given by its code; a gamepad button. True when it was bound.
    Q_INVOKABLE bool handle(QObject *event, bool pressed);
    Q_INVOKABLE bool handleKey(int key, int modifiers, bool pressed, bool autoRepeat);
    Q_INVOKABLE bool handlePad(int button, bool pressed);
    // The race view lost the keys: the rewind key's release will not come here.
    Q_INVOKABLE void releaseKeys();
    // Goes where the text says; "" when it went, else why not.
    Q_INVOKABLE QString goTo(const QString &text);

signals:
    void keyWindowChanged();
    void talkKey(bool pressed);
    void cancelTalkKey();
    void commandFieldRequested();
    void viewerChanged();
    void bindingsChanged();
    void lastGoToChanged();
    // "Go to..." was pressed: the window asks where.
    void goToRequested();

private:
    bool eventFilter(QObject*, QEvent*) override;
    QPointer<QObject> keyWindow_;
    bool commandKeysEnabled_ = false, voiceKeyEnabled_ = false;
    int heldVoiceKey_ = 0;
    QTimer pendingVoiceRelease_;
    quint64 releaseStamp_ = 0;
    quint32 releaseScan_ = 0;
    void finishVoiceKeyRelease();
    void load();
    void save();
    void run(const QString &action, bool pressed, bool autoRepeat);
    QStringList actionIds() const;
    bool binds(int key) const;
    // The key a press counts as: itself when it is bound, else its Latin key.
    int boundKey(int key, quint32 nativeScanCode) const;
    QVariantMap defaultBindings() const;

    QPointer<RaceViewerController> viewer_;
    // The race rewound by a key being held (not a gamepad button).
    QPointer<RaceViewerController> keyRewind_;
    int savestateCount_ = 4;
    QVariantMap bindings_;
    int revision_ = 0;
    QString lastGoTo_;
};

}  // namespace forevertas::viewer

#endif
