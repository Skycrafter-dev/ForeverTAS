#ifndef FOREVERTAS_APP_DOCK_LAYOUT_H
#define FOREVERTAS_APP_DOCK_LAYOUT_H

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QRectF>
#include <QSizeF>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace forevertas::app {

// Panel arrangement, ImGui style. The dock area is a binary tree of splits
// whose leaves are tab groups and one "center" leaf, the race view. Tab
// groups can also float above it. Closed panels keep their place so they
// come back where they were.
struct DockNode {
    enum class Kind { Split, Tabs, Center };

    Kind kind = Kind::Center;
    QString id;
    bool row = true;        // split: children side by side, else stacked
    double ratio = 0.5;     // split: share of the first child
    // split with the race view on one side only: the other side's size in
    // px (0 = use ratio). The race view takes up window size changes, the
    // panels keep their size, as in ImGui.
    double size = 0;
    std::unique_ptr<DockNode> first;
    std::unique_ptr<DockNode> second;
    QStringList tabs;       // tabs: panel ids, in tab order
    QString current;        // tabs: the panel on top
    // tabs: how the group shows its panels: tabs across ("" or "tabs"), tabs
    // down its side ("side"), or sections one under the other ("stacked"),
    // the open ones in `expanded`.
    QString style;
    QStringList expanded;
};

struct DockFloatingGroup {
    QString id;
    QStringList tabs;
    QString current;
    QString style;
    QStringList expanded;
    QRectF rect;
    bool collapsed = false;
    // Where it was put and the area it was put in. Its place in an area of
    // another size follows from these alone, so a window shrunk and grown
    // back, or started again, finds it where it was.
    QRectF placed;
    QRectF placedArea;
    // Old saved layouts have no flag; only an untouched default can be migrated.
    std::optional<bool> firstPlacement;
};

// A group that is being moved: the panels and which one is on top.
struct DockGroup {
    QString id;
    QStringList tabs;
    QString current;
    QString style = {};
    QStringList expanded = {};
};

// The column of a group's side tabs (style "side"), beside its panels
// (DockFrame.sideWidth): a group needs it on top of its panels' widths.
inline constexpr double kDockSideTabsWidth = 132;

struct DockPanelState {
    bool shown = true;
    QSizeF minimum;
};

struct DockGeometry {
    struct Group {
        QString id;
        QRectF rect;
        QStringList tabs;   // shown tabs only
        QString current;
        bool floating = false;
        bool collapsed = false;
        QString style;
        QStringList expanded;   // stacked: the open sections (shown ones)
    };
    struct Splitter {
        QString id;
        bool row = true;
        QRectF rect;        // the gap between the two sides
        double start = 0;   // where the split node begins along its axis
        double total = 0;   // node size along the axis minus the gap
        double minimumFirst = 0;
        double minimumSecond = 0;
    };

    std::vector<Group> groups;
    std::vector<Splitter> splitters;
    QRectF center;
};

// Where a panel goes back to when it is docked again.
struct DockPlace {
    QString target;     // node id, or empty for the dock area edge
    QString side;       // left, right, top, bottom or center
    double share = 0.25;
    double size = 0;    // px, when the race view was on the other side
};

class DockTree {
public:
    using PanelState = std::function<DockPanelState(const QString &)>;

    DockTree();
    DockTree(const DockTree &other);
    DockTree &operator=(const DockTree &other);
    DockTree(DockTree &&) noexcept = default;
    DockTree &operator=(DockTree &&) noexcept = default;
    ~DockTree();

    static std::optional<DockTree> FromJson(const QJsonObject &json);
    QJsonObject toJson() const;

    QStringList panels() const;
    // An id no node uses yet, for a group that is not in the tree.
    QString reserveId();
    QString groupOf(const QString &panel) const;
    bool isFloating(const QString &group) const;
    std::optional<DockGroup> group(const QString &id) const;
    const DockNode *node(const QString &id) const;
    const DockFloatingGroup *floatingGroup(const QString &id) const;
    QStringList floatingGroups() const;

    bool removePanel(const QString &panel);
    std::optional<DockGroup> removeGroup(const QString &id);
    // target: a node id, or empty for the edge of the whole dock area.
    // side "center" adds the tabs to a tab group (docked or floating).
    // size: the new group's size in px, kept when the race view is on the
    // other side (0 = use share).
    bool dock(const DockGroup &group, const QString &target,
              const QString &side, double share, double size = 0);
    QString addFloating(const DockGroup &group, const QRectF &rect);
    void raise(const QString &floatingGroup);
    // total: the split's size along its axis minus the gap.
    bool setRatio(const QString &split, double ratio, double total = 0);
    bool setCurrent(const QString &group, const QString &panel);
    // A tab to another place in its group's row.
    bool moveTab(const QString &group, const QString &panel, int index);
    bool setCollapsed(const QString &floatingGroup, bool collapsed);
    // How a group shows its panels ("tabs", "side", "stacked"); stacked, the
    // panel on top opens if none is.
    bool setStyle(const QString &group, const QString &style);
    // A stacked group's section opened or closed.
    bool setExpanded(const QString &group, const QString &panel, bool expanded);
    // Every section of a stacked group closed.
    bool collapseSections(const QString &group);
    // The race view's part of an area.
    using CenterOf = std::function<QRectF(const QRectF &)>;
    // The area grew or shrank: floating panels keep their place from the
    // nearest edges of the race view's part of the area they were put in (a
    // panel in its middle third stays centred), as the docked panels beside
    // it keep their width.
    void followArea(const QRectF &area, const CenterOf &centerOf);
    // The layout was changed in `area`: floating panels put since, and those
    // a change beside them would now place elsewhere, are taken as put here.
    void anchorFloating(const QRectF &area, const CenterOf &centerOf);
    bool setFloatingRect(const QString &floatingGroup, const QRectF &rect);
    void markFirstPlacement(const QString &floatingGroup, bool value);
    // Where a docked group would go back to if it were taken out now.
    std::optional<DockPlace> placeOf(const QString &group) const;

    bool isClosed(const QString &panel) const;
    void setClosed(const QString &panel, bool closed);

    DockGeometry compute(const QRectF &area, double gap,
                         const QSizeF &centerMinimum,
                         const PanelState &state) const;

    // Drop unknown or repeated panels; add missing ones the way the
    // fallback layout has them.
    void reconcile(const QStringList &known, const DockTree &fallback);

private:
    // One floating rectangle, put in `from`, as it lies in `to` (each an area
    // or the race view's part of one), kept inside `bounds`.
    static QRectF followed(const QRectF &placed, const QRectF &from, const QRectF &to, const QRectF &bounds);
    static QRectF placeIn(const DockFloatingGroup &floating, const QRectF &area, const CenterOf &centerOf);
    QString newId();
    DockNode *findNode(const QString &id) const;
    DockNode *findParent(const DockNode *child) const;
    DockNode *findTabs(const QString &panel) const;
    void replaceNode(DockNode *oldNode, std::unique_ptr<DockNode> newNode);
    void pruneEmpty(DockNode *tabs);
    bool insertAfter(const QString &panel, const QString &other);

    int nextId_ = 1;
    std::unique_ptr<DockNode> root_;
    std::vector<DockFloatingGroup> floating_;
    QStringList closed_;
};

QRectF ClampDockRect(const QRectF &rect, const QRectF &area);
// Pull a moving rectangle onto nearby edges: the area border and other
// panels, which end up one gap apart like docked ones.
QRectF SnapDockMove(const QRectF &rect, const std::vector<QRectF> &others,
                    const QRectF &area, double gap, double reach);
// Snap the edges being dragged during a resize.
QRectF SnapDockResize(const QRectF &rect, Qt::Edges edges,
                      const std::vector<QRectF> &others, const QRectF &area,
                      double gap, double reach);

// QML side of the layout. QML registers each panel, reads the computed
// group rectangles and splitters, and calls back while the user drags.
class DockLayoutModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QRectF area READ area WRITE setArea NOTIFY areaChanged)
    Q_PROPERTY(qreal gap READ gap WRITE setGap NOTIFY gapChanged)
    Q_PROPERTY(qreal headerHeight READ headerHeight WRITE setHeaderHeight
                       NOTIFY headerHeightChanged)
    Q_PROPERTY(bool hideAll READ hideAll WRITE setHideAll NOTIFY
                       hideAllChanged)
    Q_PROPERTY(QString state READ state WRITE setState NOTIFY stateChanged)
    Q_PROPERTY(QString defaultState READ defaultState WRITE setDefaultState
                       NOTIFY defaultStateChanged)
    // Whether the window is shown: a first start's default follows its size for 2 s from then (it is maximized
    // just after showing), then stays as it is.
    Q_PROPERTY(bool shown READ shown WRITE setShown NOTIFY shownChanged)
    Q_PROPERTY(QVariantList groups READ groups NOTIFY geometryChanged)
    Q_PROPERTY(QVariantList splitters READ splitters NOTIFY geometryChanged)
    Q_PROPERTY(QRectF center READ center NOTIFY geometryChanged)
    // the biggest part of center that no floating panel covers (where the race view can say something)
    Q_PROPERTY(QRectF freeCenter READ freeCenter NOTIFY geometryChanged)
    Q_PROPERTY(bool dragging READ dragging NOTIFY draggingChanged)
    Q_PROPERTY(QString dragGroup READ dragGroup NOTIFY draggingChanged)
    Q_PROPERTY(QRectF previewRect READ previewRect NOTIFY geometryChanged)
    Q_PROPERTY(int revision READ revision NOTIFY stateChanged)
    // While a drag goes: the drop targets it offers ([{target, side, x, y,
    // size, edge?}]) and the one under the pointer ("target|side"; "" none).
    Q_PROPERTY(QVariantList dropTargets READ dropTargets NOTIFY dropTargetsChanged)
    Q_PROPERTY(QString hitKey READ hitKey NOTIFY dropTargetsChanged)
    // Panels whose header is hidden (their content takes its place).
    Q_PROPERTY(QStringList hiddenHeaders READ hiddenHeaders NOTIFY headersChanged)
    // Where the hidden headers are kept (AppSettings key; "" not kept).
    Q_PROPERTY(QString headersKey READ headersKey WRITE setHeadersKey NOTIFY headersChanged)

public:
    explicit DockLayoutModel(QObject *parent = nullptr);

    QRectF area() const;
    void setArea(const QRectF &value);
    qreal gap() const;
    void setGap(qreal value);
    qreal headerHeight() const;
    void setHeaderHeight(qreal value);
    bool hideAll() const;
    void setHideAll(bool value);
    QString state() const;
    void setState(const QString &value);
    bool shown() const { return shown_; }
    void setShown(bool shown);
    QString defaultState() const;
    void setDefaultState(const QString &value);
    QVariantList groups() const;
    QVariantList splitters() const;
    QRectF center() const;
    QRectF freeCenter() const;
    bool dragging() const;
    QString dragGroup() const;
    QRectF previewRect() const;
    int revision() const;

    // Panels tell the layout whether they have anything to show and how
    // small they may get (header included).
    Q_INVOKABLE void setPanel(const QString &panel, bool available,
                              qreal minimumWidth, qreal minimumHeight);
    Q_INVOKABLE bool isOpen(const QString &panel) const;
    Q_INVOKABLE void setOpen(const QString &panel, bool open);
    Q_INVOKABLE bool revealPanel(const QString &panel);
    Q_INVOKABLE bool isShown(const QString &panel) const;
    // Stage a pure layout copy, then commit a compare-and-swap against the
    // current window. Undo/redo must not clobber intervening dock edits.
    std::optional<QString> stageVoiceSearchControls(bool show) const;
    bool applyVoiceSearchControls(const QString &expected, const QString &wanted);
    Q_INVOKABLE QString groupOf(const QString &panel) const;
    Q_INVOKABLE bool isFloating(const QString &group) const;
    Q_INVOKABLE bool isCollapsed(const QString &group) const;
    Q_INVOKABLE bool headerShown(const QString &panel) const;
    Q_INVOKABLE void setHeaderShown(const QString &panel, bool shown);
    QStringList hiddenHeaders() const { return hiddenHeaders_; }
    QString headersKey() const { return headersKey_; }
    void setHeadersKey(const QString &key);
    Q_INVOKABLE void resetLayout();

    Q_INVOKABLE void setCurrent(const QString &group, const QString &panel);
    Q_INVOKABLE void moveTab(const QString &group, const QString &panel, int index);
    Q_INVOKABLE void setRatio(const QString &split, qreal ratio);
    Q_INVOKABLE void raise(const QString &group);
    Q_INVOKABLE void setCollapsed(const QString &group, bool collapsed);
    // How a group shows its panels: "tabs" across, "side" tabs down its side,
    // or "stacked" sections that open and close.
    Q_INVOKABLE void setGroupStyle(const QString &group, const QString &style);
    // A group's header taller than headerHeight by its rows of tabs that wrap
    // (DockFrame): a collapsed group keeps them.
    Q_INVOKABLE void setHeaderExtra(const QString &group, qreal extra);
    Q_INVOKABLE void setSectionExpanded(const QString &group, const QString &panel, bool expanded);
    Q_INVOKABLE void collapseSections(const QString &group);
    // A panel into another group (its tabs, or its sections), or into a group
    // of its own beside the one it is in: what a drag does, from a menu.
    Q_INVOKABLE void movePanelTo(const QString &panel, const QString &group);
    Q_INVOKABLE void splitPanel(const QString &panel);
    // Where a stacked group's sections lie in the frame's body (below its
    // header): {panel: {headerY, contentY, contentHeight, expanded}} for a
    // body `height` tall.
    Q_INVOKABLE QVariantMap sections(const QString &group, qreal height) const;
    static constexpr qreal kSectionHeight = 30;
    static constexpr qreal kSectionGap = 4;
    // Floating groups: snapped against the other panels and kept inside
    // the area. Returns the rectangle actually used.
    Q_INVOKABLE QRectF moveFloating(const QString &group, const QRectF &rect);
    Q_INVOKABLE QRectF resizeFloating(const QString &group,
                                      const QRectF &rect, int edges);
    // A floating group exactly at rect (kept inside the area, not snapped):
    // its header shown or hidden around content that stays still.
    Q_INVOKABLE QRectF placeFloating(const QString &group, const QRectF &rect);
    // Docked group: float it next to where it is. Floating: dock it back.
    Q_INVOKABLE void toggleFloating(const QString &group);
    // Every floating group docked back (panels kept in place).
    Q_INVOKABLE void dockFloating();

    // Dragging. beginDrag takes the panel (or the whole group when panel is
    // empty or alone) out of the layout. previewDrop shows where it would
    // land; endDrag puts it there, or floats it at floatingRect.
    Q_INVOKABLE QString beginDrag(const QString &group, const QString &panel,
                                  const QRectF &rect);
    Q_INVOKABLE void previewDrop(const QString &target, const QString &side);
    Q_INVOKABLE QString endDrag(const QRectF &floatingRect);
    Q_INVOKABLE QRectF snapDrag(const QRectF &rect) const;
    // A drag of the frame at `frame`, pressed at `press`: its size (a docked
    // panel keeps its size floated, within reason) and where the pointer
    // holds it, {size, grabOffset}.
    Q_INVOKABLE QVariantMap dragGrip(const QRectF &frame, bool floating, bool singleTab,
                                     const QPointF &press) const;
    // The dragged frame with the pointer at `pointer` (in a space of
    // `space`): the targets offered (the four sides and the middle of the
    // group under it, the race view's sides, the window's edges; pushing
    // against a window edge docks there too), the one hit (previewed), and
    // the frame's place: in the window, snapped to others when it floats.
    Q_INVOKABLE QRectF dragTo(const QPointF &pointer, const QPointF &grabOffset, const QSizeF &size,
                              const QSizeF &space, qreal edgeReach);
    QVariantList dropTargets() const { return dropTargets_; }
    QString hitKey() const { return hitKey_; }

signals:
    void areaChanged();
    void gapChanged();
    void headerHeightChanged();
    void hideAllChanged();
    void stateChanged();
    void shownChanged();
    void defaultStateChanged();
    void geometryChanged();
    void draggingChanged();
    void dropTargetsChanged();
    void headersChanged();

private:
    DockPanelState panelState(const QString &panel) const;
    void recompute();
    // The race view's part of `area` with `tree`'s open docked panels.
    QRectF centerOf(const DockTree &tree, const QRectF &area) const;
    void followArea();
    void anchorFloats();
    void changed();
    std::vector<QRectF> otherRects(const QString &group) const;
    QRectF roomForNewFloat(const QRectF &preferred, const QString &ignore) const;
    void placeFirstOpenedFloat(const QString &group);
    QRectF targetRect() const;
    double shareFor(const QString &side) const;
    double sizeFor(const QString &side) const;
    void rememberPlace(const QString &group, const QString &panel);
    void restoreFromJson(const QString &json);

    struct Panel {
        bool available = true;
        QSizeF minimum{200, 120};
    };

    QRectF area_;
    qreal gap_ = 8;
    qreal headerHeight_ = 32;
    QHash<QString, qreal> headerExtras_;
    // a collapsed group's height: its header, every row of it
    qreal collapsedHeight(const QString &group) const;
    bool hideAll_ = false;
    QStringList hiddenHeaders_;
    // Up to 0.5.1 a click on a panel's top edge hid its header, and with it the tabs of its whole group. The headers
    // such a version hid in front of other open tabs come back once; what is chosen since stays.
    void bringBackTabs();
    void saveHiddenHeaders() const;
    bool oldHiddenHeaders_ = false;
    QString headersKey_;
    bool followsDefault_ = false;
    // A first start's window may still change size (maximized just after it shows): until this ends the default is
    // made again for each size. Then it is the user's layout, saved, and the same after a restart in another size.
    QTimer settling_;
    bool shown_ = false;
    QString defaultState_;
    QStringList order_;
    QHash<QString, Panel> panels_;
    QHash<QString, DockPlace> places_;
    DockTree tree_;
    DockGeometry geometry_;
    std::optional<DockGroup> drag_;
    QSizeF dragSize_;
    QString previewTarget_;
    QString previewSide_;
    QVariantList dropTargets_;
    QString hoverTarget_ = QStringLiteral("-");
    QString hitKey_;
    QRectF previewRect_;
    QString settledStateBeforeDrag_;
    int revision_ = 0;
};

}  // namespace forevertas::app

#endif
