#ifndef FOREVERTAS_APP_MANUAL_DIAGRAM_H
#define FOREVERTAS_APP_MANUAL_DIAGRAM_H

#include <QColor>
#include <QElapsedTimer>
#include <QQuickPaintedItem>
#include <QString>
#include <QTimer>

#include <cstdint>
#include <vector>

class QPainter;

namespace forevertas::app {

// A diagram of the manual (QML: ManualDiagram), drawn in C++: `kind` names
// it (the "[[diagram:kind]]" of a chapter). An animated one plays in steps
// (an attempt, a stage), each with a sentence saying what is shown
// (`narration`); it can be paused, stepped and slowed. The pass diagrams run
// ForeverTAS's own passes on a sample run, the Pareto one the custom target's
// own comparison; evaluation-window takes the pointer (drag the window's ends).
class ManualDiagram : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(QString kind READ kind WRITE setKind NOTIFY kindChanged)
    Q_PROPERTY(QColor textColor MEMBER textColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor mutedColor MEMBER mutedColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor accentColor MEMBER accentColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor warnColor MEMBER warnColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor infoColor MEMBER infoColor_ NOTIFY colorsChanged)
    Q_PROPERTY(QColor surfaceColor MEMBER surfaceColor_ NOTIFY colorsChanged)
    // The caption under it (what it shows, in general), and its height for a width.
    Q_PROPERTY(QString caption READ caption NOTIFY kindChanged)
    Q_PROPERTY(double aspect READ aspect NOTIFY kindChanged)
    // Playing: whether it plays in steps at all, playing or paused, how fast
    // (1 = as written), the step shown and how many there are, the whole
    // play's progress (0..1, settable: scrubbing), what the step shows.
    Q_PROPERTY(bool animated READ animated NOTIFY kindChanged)
    Q_PROPERTY(bool playing READ playing WRITE setPlaying NOTIFY playingChanged)
    Q_PROPERTY(double speed READ speed WRITE setSpeed NOTIFY playingChanged)
    Q_PROPERTY(int step READ step NOTIFY progressChanged)
    Q_PROPERTY(int stepCount READ stepCount NOTIFY kindChanged)
    Q_PROPERTY(double progress READ progress WRITE seek NOTIFY progressChanged)
    Q_PROPERTY(QString stepLabel READ stepLabel NOTIFY progressChanged)
    Q_PROPERTY(QString narration READ narration NOTIFY progressChanged)

public:
    explicit ManualDiagram(QQuickItem *parent = nullptr);

    QString kind() const { return kind_; }
    void setKind(const QString &kind);
    QString caption() const;
    double aspect() const;
    bool animated() const;
    bool playing() const { return playing_; }
    void setPlaying(bool playing);
    double speed() const { return speed_; }
    void setSpeed(double speed);
    int step() const;
    int stepCount() const;
    double progress() const;
    void seek(double progress);
    QString stepLabel() const;
    QString narration() const;

    // A step forward or back, shown whole and paused; back to the start.
    Q_INVOKABLE void next();
    Q_INVOKABLE void previous();
    Q_INVOKABLE void restart();

    void paint(QPainter *painter) override;

signals:
    void kindChanged();
    void colorsChanged();
    void playingChanged();
    void progressChanged();

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void itemChange(ItemChange change, const ItemChangeData &value) override;

private:
    // One input timeline sampled per tick: steering (-1..1), accelerate.
    struct Track {
        std::vector<float> steer;
        std::vector<bool> accelerate;
    };
    struct PassRun {
        Track base;
        std::vector<Track> after;   // after each pass
    };
    // A change of one pass: the ticks where steering or acceleration differ.
    struct Change {
        int from = 0;
        int to = 0;
        bool steering = true;
        float before = 0.0f;
        float after = 0.0f;
    };

    double stepMs() const;
    bool loops() const;
    double phase() const;   // within the step, 0..1
    void tick();
    void restartTimer();
    const PassRun &passRun(const std::vector<std::string> &passes, std::uint64_t attempt) const;
    static std::vector<Change> Changes(const Track &before, const Track &after);
    QString describe(const QString &pass, const std::vector<Change> &changes) const;

    // drawing
    void background(QPainter *p, const QRectF &r) const;
    void glowLine(QPainter *p, const QPainterPath &path, const QColor &color, double width) const;
    void pill(QPainter *p, const QPointF &at, const QString &text, const QColor &color, bool filled = true) const;
    void card(QPainter *p, const QRectF &r, const QString &title, const QString &body, const QColor &color,
              double lit) const;
    void arrow(QPainter *p, QPointF from, QPointF to, const QColor &color, double width = 1.6) const;
    void legend(QPainter *p, const QRectF &r, const std::vector<std::pair<QColor, QString>> &entries) const;
    void drawTrack(QPainter *p, const QRectF &r, const Track &before, const Track &after, double morph,
                   const std::vector<Change> &changes, double calloutAlpha, const QString &label,
                   bool showBefore) const;
    void drawPasses(QPainter *p, const QRectF &r, const std::vector<std::string> &passes,
                    const QStringList &labels) const;
    void drawCoreLoop(QPainter *p, const QRectF &r) const;
    void drawSteps(QPainter *p, const QRectF &r) const;
    void drawButterfly(QPainter *p, const QRectF &r) const;
    void drawEvaluationWindow(QPainter *p, const QRectF &r) const;
    void drawBoxDiagonal(QPainter *p, const QRectF &r) const;
    void drawPreciseFinish(QPainter *p, const QRectF &r) const;
    void drawPareto(QPainter *p, const QRectF &r) const;
    void drawStrategies(QPainter *p, const QRectF &r) const;
    void drawRestarts(QPainter *p, const QRectF &r) const;
    void drawApproximate(QPainter *p, const QRectF &r) const;
    void drawTabsModel(QPainter *p, const QRectF &r) const;
    QRectF windowCurveArea() const;

    QString kind_;
    QColor textColor_{0xf0, 0xf3, 0xef};
    QColor mutedColor_{0xae, 0xb8, 0xb0};
    QColor accentColor_{0x45, 0xb7, 0x78};
    QColor warnColor_{0xe9, 0xb4, 0x5b};
    QColor infoColor_{0x69, 0xaf, 0xe5};
    QColor surfaceColor_{0x18, 0x20, 0x1c};
    QTimer timer_;
    QElapsedTimer clock_;
    bool playing_ = true;
    double speed_ = 1.0;
    // where the play is: whole steps and the part of the next one
    double position_ = 0.0;
    // evaluation-window: its ends (s) and the end being dragged (0 none, 1, 2)
    double windowFrom_ = 4.6;
    double windowTo_ = 5.6;
    int dragging_ = 0;
    // the last pass run (the same attempt is painted many times)
    mutable std::vector<std::string> cachedPasses_;
    mutable std::uint64_t cachedAttempt_ = ~0ull;
    mutable PassRun cachedRun_;
};

}  // namespace forevertas::app

#endif
