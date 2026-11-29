#ifndef FOREVERTAS_VIEWER_VISUAL_LAYERS_H
#define FOREVERTAS_VIEWER_VISUAL_LAYERS_H

#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

namespace forevertas::app {
class SearchController;
}

namespace forevertas::viewer {

class RaceViewerController;

// The race view's layers, as the Graphics panel lists them (QML:
// VisualLayers): its tabs Runs (cars, trajectories), Overlays (evaluation,
// modifier windows, simulation markers, conditions) and Targets (volumes,
// pose cars, other targets), each in groups that fold. A row: a group {group,
// name} or a layer {id, name, kind, color, width, opacity, through, minimum,
// maximum, runId}. Rows stay the same objects while only what they show is
// unchanged (a drag of a target re-lists nothing).
class VisualLayers : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject *viewer READ viewer WRITE setViewer NOTIFY sourcesChanged)
    Q_PROPERTY(QObject *controller READ controller WRITE setController NOTIFY sourcesChanged)
    // 0 Runs, 1 Overlays, 2 Targets
    Q_PROPERTY(int tab READ tab WRITE setTab NOTIFY rowsChanged)
    Q_PROPERTY(QString selectedLayerId READ selectedLayerId WRITE setSelectedLayerId NOTIFY selectionChanged)
    Q_PROPERTY(QVariantList rows READ rows NOTIFY rowsChanged)
    // The rows of groups not folded
    Q_PROPERTY(QVariantList visibleRows READ visibleRows NOTIFY rowsChanged)
    Q_PROPERTY(QVariantMap collapsedGroups READ collapsedGroups NOTIFY rowsChanged)
    // The Overlays tab's time windows, whatever tab shows (the race view draws them)
    Q_PROPERTY(QVariantList timeWindows READ timeWindows NOTIFY timeWindowsChanged)
    // The layer chosen (else the first), and how it shows: {visible,
    // throughBlocks, color, width, opacity, linePattern}
    Q_PROPERTY(QVariant selectedLayer READ selectedLayer NOTIFY selectionChanged)
    Q_PROPERTY(QVariantMap selectedStyle READ selectedStyle NOTIFY selectionChanged)
    // Something is drawn through blocks (a trajectory, a car or a target):
    // the race view then draws the overlay pass.
    Q_PROPERTY(bool anyThroughBlocks READ anyThroughBlocks NOTIFY throughBlocksChanged)

public:
    explicit VisualLayers(QObject *parent = nullptr);

    QObject *viewer() const;
    void setViewer(QObject *viewer);
    QObject *controller() const;
    void setController(QObject *controller);
    int tab() const { return tab_; }
    void setTab(int tab);
    QString selectedLayerId() const { return selectedLayerId_; }
    void setSelectedLayerId(const QString &id);
    QVariantList rows() const { return rows_; }
    QVariantList visibleRows() const;
    QVariantList timeWindows() const;
    QVariant selectedLayer() const;
    QVariantMap selectedStyle() const;
    bool anyThroughBlocks() const;

    // How a layer row shows (its saved look over its defaults). QML passes
    // the viewer's visualStyleRevision so its bindings follow the looks.
    Q_INVOKABLE QVariantMap styleFor(const QVariant &row, quint64 revision = 0) const;
    // {group name: true} for the groups folded
    QVariantMap collapsedGroups() const;
    Q_INVOKABLE void toggleGroup(const QString &group);

signals:
    void sourcesChanged();
    void rowsChanged();
    void timeWindowsChanged();
    void selectionChanged();
    void throughBlocksChanged();

private:
    void connectSources();
    // once per event-loop turn, not for every intermediate edit
    void scheduleRefresh();
    void refresh();
    QVariantList build(int tab) const;
    void noteTargets();

    QPointer<RaceViewerController> viewer_;
    QPointer<app::SearchController> controller_;
    int tab_ = 1;
    QString selectedLayerId_;
    QSet<QString> collapsed_;
    QVariantList rows_;
    QVariantList windowRows_;
    QString targetSignature_;
    bool refreshScheduled_ = false;
    QList<QMetaObject::Connection> connections_;
};

}  // namespace forevertas::viewer

#endif
