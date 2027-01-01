#ifndef FOREVERTAS_APP_GUIDED_RUN_H
#define FOREVERTAS_APP_GUIDED_RUN_H

#include <QObject>
#include <QPointer>
#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QTimer>

#include <functional>

class QQuickItem;
class QQuickWindow;

namespace forevertas::app {

class TabManager;
class TabSession;

// The guide's installed replay, not an arbitrary file picker input.
QString InstalledA12GuideReplay(const QString &packsDirectory);

// The guided first run (QML: Guide): A12-Speed's demo run from the game's
// install opened as a TAS, then, step by step, what to look at and what to do:
// a demo of two searches, each on its own (the finish: Finish time on the
// last 4 s; the start: the Start trick the player applies). A step names the
// control it is about (ringed in the window, its panel brought forward) and
// either goes on with Next or waits for the player to do it, then goes on.
class GuidedRun : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(int step READ step NOTIFY changed)
    Q_PROPERTY(int stepCount READ stepCount CONSTANT)
    Q_PROPERTY(QString title READ title NOTIFY changed)
    Q_PROPERTY(QString text READ text NOTIFY changed)
    // What the step waits for, in words ("" when Next goes on).
    Q_PROPERTY(QString waitingFor READ waitingFor NOTIFY changed)
    Q_PROPERTY(bool last READ last NOTIFY changed)
    // The control the step is about, in the window's coordinates (empty: none).
    Q_PROPERTY(QRectF highlight READ highlight NOTIFY highlightChanged)
    // The panel it is in: the card stays clear of it.
    Q_PROPERTY(QRectF area READ area NOTIFY highlightChanged)
    // What the base run does now, on the steps that watch or change it ("" none).
    Q_PROPERTY(QString outcome READ outcome NOTIFY outcomeChanged)
    // Offered once, on a first launch.
    Q_PROPERTY(bool offered READ offered NOTIFY offeredChanged)
    // Opening the sample, or why it can't be ("" none).
    Q_PROPERTY(bool opening READ opening NOTIFY changed)
    Q_PROPERTY(QString problem READ problem NOTIFY changed)

public:
    static GuidedRun &Instance();

    bool active() const { return active_; }
    int step() const { return step_; }
    int stepCount() const;
    QString title() const;
    QString text() const;
    QString waitingFor() const;
    bool last() const;
    QRectF highlight() const { return highlight_; }
    QRectF area() const { return area_; }
    QString outcome() const { return outcome_; }
    bool offered() const;
    bool opening() const { return opening_; }
    QString problem() const { return problem_; }

    // The window it rings controls in, its tabs and its panels' layout.
    Q_INVOKABLE void attach(QObject *window, QObject *tabs, QObject *layout);
    // Opens the sample in a new tab and starts at the first step.
    Q_INVOKABLE void start();
    struct LocalOpen { quint64 ticket=0; QString problem; };
    using SourceStillValid=std::function<bool()>;
    using Opened=std::function<void(TabSession *, const QString &)>;
    // Same native guide and installed sample. Never reuses even an unsaved
    // source tab, never listens to the file picker, and applies only if the
    // caller's held source scope still belongs to this request.
    LocalOpen startLocal(TabManager &tabs, SourceStillValid valid, Opened done);
    void cancelLocal(quint64 ticket);
    bool showingSample(const TabSession *tab) const;
    Q_INVOKABLE void next();
    Q_INVOKABLE void back();
    Q_INVOKABLE void close();
    // The offer was seen (started or declined): not offered again.
    Q_INVOKABLE void markOffered();
    // Where the step's card goes: beside the ringed control, inside the window.
    Q_INVOKABLE QPointF cardPosition(const QSizeF &card, const QSizeF &window, const QRectF &area) const;

signals:
    void changed();
    void highlightChanged();
    void outcomeChanged();
    void offeredChanged();

private:
    GuidedRun();
    LocalOpen openSample(bool isolated, SourceStillValid valid, Opened done);
    void enter(int step);
    void follow();
    void watchTab();
    bool waitDone() const;
    void goOnWhenDone();
    QQuickItem *find(const QString &objectName) const;
    TabSession *sampleTab() const;

    QPointer<QQuickWindow> window_;
    QPointer<TabManager> tabs_;
    QPointer<QObject> layout_;
    QString sampleTabId_;
    bool active_ = false;
    bool opening_ = false;
    quint64 openSerial_ = 0;
    int step_ = 0;
    QString problem_;
    QRectF highlight_;
    QRectF area_;
    QString outcome_;
    QTimer follow_;
    // what happened in this step (the waits)
    bool played_ = false;
    bool ran_ = false;
    bool stopped_ = false;
    bool kept_ = false;
    bool leftStart_ = false;
    QString followedWaiting_;
    QList<QMetaObject::Connection> connections_;
};

}  // namespace forevertas::app

#endif
