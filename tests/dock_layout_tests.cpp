#include "app/app_settings.h"
#include "app/dock_layout.h"
#include "app/dock_defaults.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>

#include <cmath>

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using forevertas::app::DockGroup;
using forevertas::app::DockLayoutModel;
using forevertas::app::DockPanelState;
using forevertas::app::DockTree;

void Check(bool value, const char *message) {
    if (!value) throw std::runtime_error(message);
}
void Check(bool value, const std::string &message) { Check(value, message.c_str()); }

QVariantMap GroupWith(const DockLayoutModel &model, const QString &panel) {
    for (const QVariant &value : model.groups()) {
        const QVariantMap group = value.toMap();
        if (group.value("tabs").toStringList().contains(panel)) return group;
    }
    return {};
}

QRectF RectOf(const QVariantMap &group) {
    return {group.value("x").toDouble(), group.value("y").toDouble(),
            group.value("width").toDouble(), group.value("height").toDouble()};
}

// Inputs over Graphics on the left, Bruteforce + Code tabbed on the right,
// Playback floating.
QString DefaultState() {
    DockTree tree;
    tree.dock(DockGroup{{}, {"inputs"}, "inputs"}, {}, "left", 0.2, 320);
    tree.dock(DockGroup{{}, {"bruteforce", "code"}, "bruteforce"}, {}, "right", 0.25, 400);
    tree.dock(DockGroup{{}, {"graphics"}, "graphics"}, tree.groupOf("inputs"), "bottom", 0.5);
    tree.addFloating(DockGroup{{}, {"playback"}, "playback"}, QRectF(700, 880, 430, 90));
    return QString::fromUtf8(QJsonDocument(tree.toJson()).toJson(QJsonDocument::Compact));
}

void TestTree() {
    DockTree tree;
    tree.dock(DockGroup{{}, {"a"}, "a"}, {}, "left", 0.25);
    tree.dock(DockGroup{{}, {"b", "c"}, "b"}, {}, "right", 0.25);
    const auto all = [](const QString &) { return DockPanelState{true, QSizeF(200, 120)}; };
    auto geometry = tree.compute(QRectF(0, 0, 1000, 600), 10, QSizeF(160, 120), all);
    Check(geometry.groups.size() == 2, "two docked groups expected");
    Check(geometry.center.left() > 200 && geometry.center.right() < 800,
          "race view should sit between the columns");
    Check(geometry.splitters.size() == 2, "each split needs a handle");

    // A closed panel gives its space back.
    tree.setClosed("a", true);
    const auto shown = [&](const QString &panel) {
        return DockPanelState{!tree.isClosed(panel), QSizeF(200, 120)};
    };
    geometry = tree.compute(QRectF(0, 0, 1000, 600), 10, QSizeF(160, 120), shown);
    Check(geometry.center.left() == 0, "closed column should free its side");
    tree.setClosed("a", false);

    // Splitting a group and taking it out again restores the tree.
    tree.dock(DockGroup{{}, {"d"}, "d"}, tree.groupOf("a"), "bottom", 0.5);
    Check(tree.groupOf("d") != tree.groupOf("a"), "d should get its own group");
    Check(tree.placeOf(tree.groupOf("d"))->side == "bottom", "place of d");
    const auto taken = tree.removeGroup(tree.groupOf("d"));
    Check(taken && taken->tabs == QStringList{"d"}, "removed group keeps its tabs");
    Check(tree.groupOf("d").isEmpty(), "d should be gone");

    // Docking as a tab, then removing every panel leaves only the race view.
    Check(tree.dock(DockGroup{{}, {"e"}, "e"}, tree.groupOf("b"), "center", 0), "tab dock");
    Check(tree.group(tree.groupOf("b"))->tabs == (QStringList{"b", "c", "e"}), "tab order");
    for (const QString &panel : QStringList{"a", "b", "c", "e"}) tree.removePanel(panel);
    Check(tree.node("center") != nullptr && tree.panels().isEmpty(), "only the race view is left");

    // Too small an area shares out the minimums instead of overlapping.
    DockTree tight;
    tight.dock(DockGroup{{}, {"x"}, "x"}, {}, "left", 0.5);
    tight.dock(DockGroup{{}, {"y"}, "y"}, {}, "right", 0.5);
    geometry = tight.compute(QRectF(0, 0, 500, 300), 10, QSizeF(160, 120), all);
    for (const auto &group : geometry.groups)
        Check(group.rect.left() >= 0 && group.rect.right() <= 500, "groups stay inside");

    // Saving and loading keeps the tree; unknown panels go, new ones arrive.
    const std::optional<DockTree> fallback = DockTree::FromJson(
            QJsonDocument::fromJson(DefaultState().toUtf8()).object());
    Check(fallback.has_value(), "default layout parses");
    std::optional<DockTree> loaded = DockTree::FromJson(fallback->toJson());
    Check(loaded && loaded->panels() == fallback->panels(), "round trip");
    loaded->removePanel("graphics");
    loaded->dock(DockGroup{{}, {"ghost"}, "ghost"}, {}, "top", 0.2);
    loaded->reconcile({"inputs", "graphics", "bruteforce", "code", "playback"}, *fallback);
    Check(loaded->groupOf("ghost").isEmpty(), "unknown panel removed");
    Check(!loaded->groupOf("graphics").isEmpty(), "missing panel added back");
    Check(!DockTree::FromJson(QJsonDocument::fromJson("{\"version\":1}").object()),
          "broken layout rejected");

    // Bruteforce split into Base, Target, Passes and Search: a saved layout
    // gets them where Bruteforce was, with Results under them.
    DockTree saved;
    saved.dock(DockGroup{{}, {"inputs"}, "inputs"}, {}, "left", 0.25);
    saved.dock(DockGroup{{}, {"bruteforce", "code"}, "bruteforce"}, {}, "right", 0.3);
    const QString place = saved.groupOf("code");
    DockTree defaults;
    defaults.dock(DockGroup{{}, {"inputs"}, "inputs"}, {}, "left", 0.25);
    defaults.dock(DockGroup{{}, {"base", "target", "passes", "search", "code"}, "base"}, {}, "right", 0.3);
    defaults.dock(DockGroup{{}, {"results"}, "results"}, defaults.groupOf("base"), "bottom", 0.4);
    saved.reconcile({"inputs", "base", "target", "passes", "search", "results", "code"}, defaults);
    Check(saved.groupOf("bruteforce").isEmpty(), "Bruteforce gone");
    for (const char *page : {"base", "target", "passes", "search"})
        Check(saved.groupOf(page) == place, "a Bruteforce page where Bruteforce was");
    Check(!saved.groupOf("results").isEmpty() && saved.groupOf("results") != place,
          "Results in a group of its own");
}

void TestSearchControlsMigration() {
    const auto json = forevertas::app::DockDefaults::state(1240, 615, 10, 8, 32);
    const auto defaults = DockTree::FromJson(QJsonDocument::fromJson(json.toUtf8()).object());
    Check(defaults.has_value(), "normal layout is not readable");
    const auto controls = QStringLiteral("searchControls");
    const auto result = QStringLiteral("results"), history = QStringLiteral("history");
    const auto search = QStringLiteral("search");
    const auto dockGroup = defaults->groupOf(result), defaultGroup = defaults->groupOf(controls);
    const auto defaultPlace = defaults->placeOf(defaultGroup);
    Check(!defaultGroup.isEmpty() && defaultGroup != dockGroup && defaultPlace &&
          defaultPlace->target == dockGroup && defaultPlace->side == "top" && !defaults->isClosed(controls),
          "first run did not put visible search controls above the results group");
    auto legacy = DockTree::FromJson(defaults->toJson());
    legacy->removePanel(controls);
    legacy->setCurrent(dockGroup, history);
    const auto saved = legacy->toJson();
    legacy = DockTree::FromJson(saved);
    const auto originalHistory = legacy->groupOf(history);
    legacy->reconcile(defaults->panels(), *defaults);
    const auto added = legacy->groupOf(controls);
    const auto migratedPlace = legacy->placeOf(added);
    const auto migratedHistory = legacy->group(originalHistory);
    Check(!added.isEmpty() && added != originalHistory && migratedPlace &&
          migratedPlace->target == originalHistory && migratedPlace->side == "top" &&
          migratedHistory && migratedHistory->current == history,
          "migration moved or hid History instead of adding independent controls");
    legacy->setClosed(controls, true);
    auto restored = DockTree::FromJson(legacy->toJson());
    restored->reconcile(defaults->panels(), *defaults);
    Check(restored->isClosed(controls) && restored->panels().count(controls) == 1,
          "migration reopened deliberately closed controls or made a duplicate");

    auto custom = DockTree::FromJson(saved);
    const auto floating = custom->removeGroup(originalHistory);
    Check(floating.has_value(), "could not prepare a legacy floated Results group");
    const auto name = custom->addFloating(*floating, QRectF(92, 75, 400, 280));
    custom->reconcile(defaults->panels(), *defaults);
    const auto fallbackPlace = custom->placeOf(custom->groupOf(controls));
    Check(custom->floatingGroup(name) != nullptr && fallbackPlace &&
          fallbackPlace->target == custom->groupOf(search) && !custom->isClosed(controls),
          "floating legacy Results failed to get detached, docked controls without moving its float");
}

// The Conditions were the lower part of Target: a saved layout gets their panel
// next to it, as open as it, and keeps the panel in front.
void TestConditionsMigration() {
    const auto json = forevertas::app::DockDefaults::state(1920, 1040, 10, 8, 32);
    const auto defaults = DockTree::FromJson(QJsonDocument::fromJson(json.toUtf8()).object());
    Check(defaults.has_value(), "normal layout is not readable");
    const auto conditions = QStringLiteral("conditions"), target = QStringLiteral("target");
    const auto place = defaults->group(defaults->groupOf(target));
    Check(place && place->tabs.indexOf(conditions) == place->tabs.indexOf(target) + 1 && !defaults->isClosed(conditions),
          "a first start does not have Conditions next to Target");
    const auto saved = [&](const auto &change) {
        auto tree = DockTree::FromJson(defaults->toJson());
        tree->removePanel(conditions);
        change(*tree);
        auto loaded = DockTree::FromJson(tree->toJson());
        loaded->reconcile(defaults->panels(), *defaults);
        Check(loaded->panels().count(conditions) == 1 && loaded->groupOf(conditions) == loaded->groupOf(target),
              "a saved layout did not get Conditions with Target");
        return *loaded;
    };
    const auto next = [&](const DockTree &tree) {
        const auto group = tree.group(tree.groupOf(target));
        return group && group->tabs.indexOf(conditions) == group->tabs.indexOf(target) + 1;
    };
    const auto tabs = saved([&](DockTree &tree) { tree.setCurrent(tree.groupOf(target), "passes"); });
    Check(next(tabs) && tabs.group(tabs.groupOf(target))->current == "passes" && !tabs.isClosed(conditions),
          "Conditions came in front of the panel shown, or not next to Target");
    const auto stacked = saved([&](DockTree &tree) {
        const auto group = tree.groupOf(target);
        tree.setCurrent(group, "passes");
        tree.setStyle(group, "stacked");
        tree.setExpanded(group, target, true);
    });
    Check(next(stacked) && stacked.group(stacked.groupOf(target))->expanded.contains(conditions),
          "an open Target section did not get an open Conditions section");
    const auto floating = saved([&](DockTree &tree) {
        tree.removePanel(target);
        tree.addFloating(DockGroup{{}, {target}, target}, QRectF(300, 200, 320, 500));
    });
    Check(next(floating) && floating.isFloating(floating.groupOf(conditions)) &&
                  floating.group(floating.groupOf(target))->current == target,
          "a floating Target did not keep its place with Conditions behind it");
    const auto closed = saved([&](DockTree &tree) { tree.setClosed(target, true); });
    Check(closed.isClosed(conditions), "a closed Target opened a Conditions panel");
}

void TestSnapping() {
    using forevertas::app::SnapDockMove;
    using forevertas::app::SnapDockResize;
    const QRectF area(0, 0, 1000, 800);
    Check(SnapDockMove(QRectF(213, 100, 100, 50), {QRectF(0, 90, 200, 100)}, area, 10, 8).x() == 210,
          "should stick one gap right of the neighbour");
    const QRectF corner = SnapDockMove(QRectF(950, -30, 100, 50), {}, area, 10, 8);
    Check(corner.x() == 900 && corner.y() == 0, "should stay inside the window");
    Check(SnapDockResize(QRectF(0, 0, 395, 50), Qt::RightEdge, {QRectF(400, 0, 100, 100)}, area, 10, 8)
                  .width() == 390,
          "resize should stop one gap before the neighbour");
}

void TestModel() {
    DockLayoutModel model;
    model.setDefaultState(DefaultState());
    model.setArea(QRectF(0, 0, 1600, 1000));
    for (const QString &panel : QStringList{"inputs", "graphics", "bruteforce", "code", "playback", "splits"})
        model.setPanel(panel, panel != "splits", 220, 140);
    model.setState(QString());
    Check(model.groups().size() == 4, "default layout has four groups");
    Check(GroupWith(model, "splits").isEmpty(), "empty panel stays hidden");
    model.setPanel("splits", true, 220, 140);
    Check(!GroupWith(model, "splits").isEmpty(), "panel shows once it has content");

    // Close and reopen: same place.
    const QRectF before = RectOf(GroupWith(model, "graphics"));
    model.setOpen("graphics", false);
    Check(GroupWith(model, "graphics").isEmpty(), "closed panel hidden");
    Check(RectOf(GroupWith(model, "inputs")).height() > before.height(), "inputs takes the room");
    model.setOpen("graphics", true);
    Check(RectOf(GroupWith(model, "graphics")) == before, "reopened in the same place");

    // Drag Code out of the Bruteforce tabs and drop it under Inputs.
    const QString source = model.groupOf("code");
    const QString dragged = model.beginDrag(source, "code", QRectF(0, 0, 400, 300));
    Check(model.dragging() && dragged != source, "tab drag gets its own group");
    Check(GroupWith(model, "bruteforce").value("tabs").toStringList() == QStringList{"bruteforce"},
          "source group keeps the other tab");
    model.previewDrop(model.groupOf("inputs"), "bottom");
    Check(model.previewRect().isValid(), "ghost shown while hovering a target");
    const QString landed = model.endDrag(QRectF(500, 300, 400, 300));
    Check(!model.dragging() && !model.isFloating(landed), "code docked");
    Check(RectOf(GroupWith(model, "code")).left() < 400, "code is in the left column");

    // Float it with the button, then dock it back to the same spot.
    const QRectF docked = RectOf(GroupWith(model, "code"));
    model.toggleFloating(landed);
    Check(model.isFloating(model.groupOf("code")), "toggle floats");
    model.toggleFloating(model.groupOf("code"));
    Check(RectOf(GroupWith(model, "code")) == docked, "toggle docks back where it was");

    // Kept in place: every floating panel docks back, each where it was.
    model.toggleFloating(model.groupOf("code"));
    Check(model.isFloating(model.groupOf("code")), "floats again");
    model.dockFloating();
    Check(!model.isFloating(model.groupOf("code")) && RectOf(GroupWith(model, "code")) == docked,
          "panels kept in place dock where they were");

    // Floating panels can't leave the window.
    const QString playback = model.groupOf("playback");
    const QRectF moved = model.moveFloating(playback, QRectF(1500, 990, 430, 90));
    Check(moved.right() <= 1600 && moved.bottom() <= 1000, "kept inside");

    // State survives a reload; a broken state falls back to the default.
    const QString saved = model.state();
    DockLayoutModel reloaded;
    reloaded.setDefaultState(DefaultState());
    reloaded.setArea(model.area());
    for (const QString &panel : QStringList{"inputs", "graphics", "bruteforce", "code", "playback", "splits"})
        reloaded.setPanel(panel, true, 220, 140);
    reloaded.setState(saved);
    Check(RectOf(GroupWith(reloaded, "code")) == RectOf(GroupWith(model, "code")), "reload keeps layout");
    reloaded.setState("not json");
    Check(GroupWith(reloaded, "code").value("tabs").toStringList().contains("bruteforce"),
          "broken state gives the default layout");

    // Panels beside the race view keep their width: the race view takes a
    // window resize, and the space of a column that goes away.
    const double rightWidth = RectOf(GroupWith(model, "bruteforce")).width();
    Check(rightWidth == 400, "docked column keeps its size in px");
    model.setArea(QRectF(0, 0, 1900, 1000));
    Check(RectOf(GroupWith(model, "bruteforce")).width() == rightWidth,
          "window resize changed a docked column");
    model.setOpen("inputs", false);
    model.setOpen("graphics", false);
    model.setOpen("code", false);
    Check(RectOf(GroupWith(model, "bruteforce")).width() == rightWidth,
          "hiding the left column widened the right one");
    model.setOpen("inputs", true);
    model.setOpen("graphics", true);
    model.setOpen("code", true);
    model.setArea(QRectF(0, 0, 1600, 1000));

    // A floating panel by the race view's right edge follows that edge when
    // the window narrows: it does not end up over the docked right column.
    {
        DockTree tree;
        tree.dock(DockGroup{{}, {"inputs"}, "inputs"}, {}, "left", 0.2, 300);
        tree.dock(DockGroup{{}, {"bruteforce"}, "bruteforce"}, {}, "right", 0.25, 390);
        tree.addFloating(DockGroup{{}, {"camera"}, "camera"}, QRectF(1250, 200, 260, 80));
        DockLayoutModel narrow;
        narrow.setDefaultState(QString::fromUtf8(QJsonDocument(tree.toJson()).toJson(QJsonDocument::Compact)));
        narrow.setArea(QRectF(0, 0, 1920, 1000));
        for (const QString &panel : QStringList{"inputs", "bruteforce", "camera"}) narrow.setPanel(panel, true, 220, 60);
        narrow.setState(QString());
        const double edgeGap = RectOf(GroupWith(narrow, "bruteforce")).left() -
                               RectOf(GroupWith(narrow, "camera")).right();
        narrow.setArea(QRectF(0, 0, 1420, 800));
        const QRectF camera = RectOf(GroupWith(narrow, "camera"));
        const QRectF column = RectOf(GroupWith(narrow, "bruteforce"));
        Check(camera.right() <= column.left(), "a floating panel ended up over a docked column");
        Check(std::abs(column.left() - camera.right() - edgeGap) < 1.0,
              "a floating panel by the race view's edge did not keep its gap to it");
    }

    // The default made for one size, applied while the area is another (the
    // window's size and its default can change in either order): its floating
    // panels are placed for the area there is.
    {
        DockTree tree;
        tree.dock(DockGroup{{}, {"inputs"}, "inputs"}, {}, "left", 0.2, 300);
        tree.dock(DockGroup{{}, {"bruteforce"}, "bruteforce"}, {}, "right", 0.25, 390);
        tree.addFloating(DockGroup{{}, {"camera"}, "camera"}, QRectF(1250, 200, 260, 80));
        QJsonObject wide = tree.toJson();
        wide.insert(QStringLiteral("area"), QJsonArray{0, 0, 1920, 1000});
        DockLayoutModel late;
        late.setArea(QRectF(0, 0, 1420, 800));
        for (const QString &panel : QStringList{"inputs", "bruteforce", "camera"}) late.setPanel(panel, true, 220, 60);
        late.setDefaultState(QString::fromUtf8(QJsonDocument(wide).toJson(QJsonDocument::Compact)));
        late.setState(QString());
        Check(RectOf(GroupWith(late, "camera")).right() <= RectOf(GroupWith(late, "bruteforce")).left(),
              "a default made for a wider area put a floating panel over a docked column");
    }

    // Each group shows its panels its own way: tabs across, side tabs, or
    // stacked sections; kept in the saved layout and through moves.
    {
        DockLayoutModel styled;
        styled.setDefaultState(DefaultState());
        styled.setArea(QRectF(0, 0, 1600, 1000));
        for (const QString &panel : QStringList{"inputs", "graphics", "bruteforce", "code", "playback"})
            styled.setPanel(panel, true, 220, 60);
        styled.setState(QString());
        const QString right = GroupWith(styled, "bruteforce").value("id").toString();
        Check(GroupWith(styled, "bruteforce").value("style").toString() == "tabs", "groups start as tabs");
        styled.setGroupStyle(right, "stacked");
        QVariantMap group = GroupWith(styled, "bruteforce");
        Check(group.value("style").toString() == "stacked" &&
                      group.value("expanded").toStringList() == QStringList{"bruteforce"},
              "stacked: the panel on top opens");
        styled.setSectionExpanded(right, "code", true);
        const QVariantMap sections = styled.sections(right, 500);
        const QVariantMap first = sections.value("bruteforce").toMap();
        const QVariantMap second = sections.value("code").toMap();
        Check(first.value("expanded").toBool() && second.value("expanded").toBool() &&
                      std::abs(first.value("contentHeight").toDouble() - second.value("contentHeight").toDouble()) < 0.01 &&
                      second.value("headerY").toDouble() > first.value("contentY").toDouble() +
                                                                   first.value("contentHeight").toDouble() - 0.01,
              "open sections share the height, one under the other");
        // a copy of the layout is the layout: "hide search controls" said or typed is made on one, then applied
        const QString saved = styled.state();
        {
            const auto original = DockTree::FromJson(QJsonDocument::fromJson(saved.toUtf8()).object());
            Check(original.has_value(), "the saved layout reads back");
            const DockTree copy = *original;
            Check(copy.toJson() == original->toJson(), "a copied layout lost a group's style or open sections");
        }
        DockLayoutModel restored;
        restored.setArea(QRectF(0, 0, 1600, 1000));
        for (const QString &panel : QStringList{"inputs", "graphics", "bruteforce", "code", "playback"})
            restored.setPanel(panel, true, 220, 60);
        restored.setState(saved);
        Check(GroupWith(restored, "code").value("style").toString() == "stacked" &&
                      GroupWith(restored, "code").value("expanded").toStringList().size() == 2,
              "a group's style is not kept in the saved layout");
        // floated and docked back, the group keeps its style
        styled.toggleFloating(right);
        Check(GroupWith(styled, "bruteforce").value("style").toString() == "stacked", "floating lost the style");
        styled.toggleFloating(GroupWith(styled, "bruteforce").value("id").toString());
        Check(GroupWith(styled, "bruteforce").value("style").toString() == "stacked", "docking lost the style");
        // from a menu: into another group, then a group of its own
        styled.setGroupStyle(GroupWith(styled, "inputs").value("id").toString(), "side");
        styled.movePanelTo("code", GroupWith(styled, "inputs").value("id").toString());
        Check(GroupWith(styled, "code").value("tabs").toStringList() == QStringList({"inputs", "code"}) &&
                      GroupWith(styled, "code").value("style").toString() == "side" &&
                      !GroupWith(styled, "bruteforce").value("tabs").toStringList().contains("code"),
              "moving a panel into another group");
        styled.splitPanel("code");
        Check(GroupWith(styled, "code").value("tabs").toStringList() == QStringList{"code"} &&
                      GroupWith(styled, "inputs").value("tabs").toStringList() == QStringList{"inputs"},
              "a panel into a group of its own");
        styled.setGroupStyle(GroupWith(styled, "bruteforce").value("id").toString(), "nonsense");
        Check(GroupWith(styled, "bruteforce").value("style").toString() == "tabs", "unknown style not refused");
    }

    // Hide all panels: the race view gets the whole area.
    model.setHideAll(true);
    Check(model.groups().isEmpty() && model.center() == model.area(), "hide all");
}

// A window manager may expose the saved normal-sized window before its
// maximized area settles. Saving while it is smaller must not replace the
// user's floating panel anchors or z-order.
void TestLayoutRestoreAcrossStartupResize() {
    const QRectF large(0,0,1800,1020), small(0,0,1240,580);
    DockTree tree;
    tree.dock(DockGroup{{}, {"base","code"}, "code"}, {}, "left", .2, 300);
    tree.dock(DockGroup{{}, {"passes","search"}, "passes"}, {}, "right", .2, 320);
    tree.setStyle(tree.groupOf("base"),"side");
    tree.setStyle(tree.groupOf("passes"),"stacked");
    const auto target=tree.addFloating(DockGroup{{}, {"target"}, "target"}, QRectF(620,130,320,640));
    tree.addFloating(DockGroup{{}, {"results"}, "results"}, QRectF(635,145,320,640));
    tree.raise(target);
    auto json=tree.toJson();
    json["area"]=QJsonArray{large.x(),large.y(),large.width(),large.height()};
    const QString saved=QString::fromUtf8(QJsonDocument(json).toJson());
    const auto setup=[](DockLayoutModel &m,const QRectF &area,const QString &state) {
        for(const auto &p:QStringList{"base","code","passes","search","target","results"})
            m.setPanel(p,true,220,140);
        m.setArea(area);
        m.setState(state);
    };
    DockLayoutModel original;
    setup(original,large,saved);
    const auto expect=GroupWith(original,"target");
    Check(original.isOpen("target") && expect.value("current")=="target","floating Target should be visible");
    Check(expect.value("order").toInt()>GroupWith(original,"results").value("order").toInt(),"Target should be above Results");
    DockLayoutModel same;
    setup(same,large,original.state());
    Check(same.groups()==original.groups(),"saved large layout should reopen identically");

    DockLayoutModel direct;
    setup(direct,small,saved);
    direct.setArea(large);
    Check(direct.groups()==original.groups(),"normal-sized startup should settle to the saved layout");

    DockLayoutModel transient;
    setup(transient,small,saved);
    transient.raise(transient.groupOf("results"));
    transient.raise(transient.groupOf("target"));
    DockLayoutModel reread;
    setup(reread,small,transient.state());
    reread.setArea(large);
    Check(reread.groups()==original.groups(),"saving at the provisional size must preserve anchors, active panel, styles and stacking");
}

void TestLayoutSavedDuringDrag() {
    DockTree tree;
    tree.dock(DockGroup{{}, {"base","passes"}, "passes"}, {}, "right", .28);
    tree.addFloating(DockGroup{{}, {"target"}, "target"}, QRectF(625,170,365,525));
    DockLayoutModel model;
    for(const auto &p:QStringList{"base","passes","target"})model.setPanel(p,true,220,140);
    model.setArea(QRectF(0,0,1580,940));
    model.setState(QString::fromUtf8(QJsonDocument(tree.toJson()).toJson()));
    const auto target=GroupWith(model,"target");
    const auto before=model.state();
    const auto id=target.value("id").toString();
    Check(!model.beginDrag(id,{},RectOf(target)).isEmpty(),"drag own floating Target");
    Check(model.state()==before,"save during a drag must serialize the complete committed layout");
    model.endDrag(QRectF(350,200,365,525));
    Check(model.state()!=before,"after drop the new placement is saved");
}

void TestRevealDockPanel() {
    DockTree tree;
    tree.dock(DockGroup{{}, {"base","target"}, "base"}, {}, "left", .24, 300);
    tree.setStyle(tree.groupOf("base"),"stacked");
    const auto a=tree.addFloating(DockGroup{{}, {"a"}, "a"}, QRectF(525,160,360,360));
    tree.addFloating(DockGroup{{}, {"b"}, "b"}, QRectF(555,190,360,360));
    tree.setCollapsed(a,true);
    DockLayoutModel m;
    for(const auto &p:QStringList{"base","target","a","b"})m.setPanel(p,true,220,140);
    m.setArea(QRectF(0,0,1580,940));
    m.setState(QString::fromUtf8(QJsonDocument(tree.toJson()).toJson()));
    Check(m.isOpen("target") && GroupWith(m,"target").value("current")=="base","an open tab can be out of view");
    Check(m.revealPanel("target"),"reveal an open, unselected tab");
    auto target=GroupWith(m,"target");
    Check(target.value("current")=="target" && target.value("expanded").toStringList().contains("target"),
          "revealing a section both selects and expands it");
    Check(m.revealPanel("a"),"reveal collapsed floating panel");
    const auto aa=GroupWith(m,"a");
    Check(!aa.value("collapsed").toBool() && aa.value("order").toInt()>GroupWith(m,"b").value("order").toInt(),
          "raise a floating panel above its overlap and uncollapse it");
    m.setPanel("b",false,220,140);
    Check(!m.revealPanel("b") && m.isOpen("b"),"unavailable panel remains open but cannot be revealed yet");
}
void TestFirstFloatPlacementAvoidsControls() {
    // The Speedometer's initial slot would cover the live Playback buttons.
    const QString state = QStringLiteral(R"json({
        "version":1,"nextId":40,"area":[10,10,1200,630],
        "root":{"type":"center","id":"center"},
        "floating":[
          {"id":"g25","current":"playback","tabs":["playback"],"rect":{"x":570,"y":470,"w":360,"h":105}},
          {"id":"g27","current":"speedometer","tabs":["speedometer"],"rect":{"x":760,"y":475,"w":230,"h":116},"firstPlacement":true},
          {"id":"g28","current":"gearRevs","tabs":["gearRevs"],"rect":{"x":760,"y":475,"w":240,"h":97},"firstPlacement":true},
          {"id":"g23","current":"telemetry","tabs":["telemetry"],"rect":{"x":940,"y":100,"w":205,"h":156}}
        ],
        "closed":["speedometer","gearRevs"]
    })json");
    const auto init = [&](DockLayoutModel &model, const QString &saved) {
        model.setDefaultState(state);
        model.setArea({10,10,1200,630});
        for (const auto &name : QStringList{"playback","speedometer","gearRevs","telemetry"})
            model.setPanel(name,true,160,50);
        model.setState(saved);
    };
    DockLayoutModel model;
    init(model,state);
    const auto playback=RectOf(GroupWith(model,"playback"));
    const auto telemetry=RectOf(GroupWith(model,"telemetry"));
    Check(!model.isOpen("speedometer"),"speedometer starts closed");
    model.setOpen("speedometer",true);
    const auto speed=RectOf(GroupWith(model,"speedometer"));
    Check(speed.size()==QSizeF(230,116) && model.area().contains(speed)
          && !speed.intersects(playback) && !speed.intersects(telemetry),
          "first opened overlay should find free space without changing its size");
    Check(RectOf(GroupWith(model,"playback"))==playback &&
          RectOf(GroupWith(model,"telemetry"))==telemetry,
          "auto placement moved an existing floating group");
    Check(model.revealPanel("gearRevs"),"bring a closed default overlay forward");
    const auto gear=RectOf(GroupWith(model,"gearRevs"));
    Check(gear.size()==QSizeF(240,97) && !gear.intersects(playback) && !gear.intersects(speed),
          "Bring to front should place a newly visible overlay in a free slot");

    // An established position is authoritative, even if the user later
    // moves a different window across it or reopens after a restart.
    model.setOpen("speedometer",false);
    model.placeFloating(model.groupOf("playback"),QRectF(speed.topLeft(),playback.size()));
    const auto moved=RectOf(GroupWith(model,"playback"));
    DockLayoutModel restored;
    init(restored,model.state());
    restored.setOpen("speedometer",true);
    Check(RectOf(GroupWith(restored,"speedometer"))==speed &&
          RectOf(GroupWith(restored,"playback"))==moved && speed.intersects(moved),
          "reopening after restart must preserve an established/user-positioned rectangle");
}

// A crowded layout as the app starts with it: the race view's panels are there only once the map has
// loaded, one after the other; Drawings and Manual drive only while they are used.
const QStringList kCrowded{"telemetry", "playback", "whiteboard", "target", "camera", "speedometer", "splits"};
const QStringList kOccasional{"drawings", "manualDrive"};
QString CrowdedLayout() {
    DockTree tree;
    tree.dock(DockGroup{{}, {"inputs"}, "inputs"}, {}, "left", 0.2, 300);
    tree.dock(DockGroup{{}, {"base"}, "base"}, {}, "right", 0.3, 390);
    tree.dock(DockGroup{{}, {"race"}, "race"}, "center", "top", 0.11, 84);
    tree.addFloating(DockGroup{{}, {"drawings"}, "drawings"}, QRectF(330, 318, 330, 420));
    tree.addFloating(DockGroup{{}, {"telemetry"}, "telemetry"}, QRectF(700, 234, 300, 78));
    tree.addFloating(DockGroup{{}, {"manualDrive"}, "manualDrive"}, QRectF(535, 574, 260, 68));
    tree.addFloating(DockGroup{{}, {"playback"}, "playback"}, QRectF(450, 650, 430, 90));
    tree.addFloating(DockGroup{{}, {"whiteboard"}, "whiteboard"}, QRectF(330, 114, 402, 78));
    tree.addFloating(DockGroup{{}, {"target"}, "target"}, QRectF(583, 450, 390, 192));
    tree.addFloating(DockGroup{{}, {"camera"}, "camera"}, QRectF(548, 143, 260, 112));
    tree.addFloating(DockGroup{{}, {"speedometer"}, "speedometer"}, QRectF(532, 326, 230, 116));
    tree.addFloating(DockGroup{{}, {"splits", "help"}, "splits"}, QRectF(770, 320, 230, 262));
    auto json = tree.toJson();
    json["area"] = QJsonArray{10, 10, 1400, 742};
    return QString::fromUtf8(QJsonDocument(json).toJson());
}
void StartApp(DockLayoutModel &model, const QRectF &area, const QString &state, bool backwards = false) {
    const QStringList late{"camera", "speedometer", "telemetry", "whiteboard"};
    model.setHeaderHeight(32);
    for (const auto &name : QStringList{"inputs", "race", "playback", "splits", "target", "base", "help"})
        model.setPanel(name, true, 160, 50);
    for (const auto &name : late + kOccasional) model.setPanel(name, false, 160, 50);
    model.setArea(area);
    model.setState(state);
    for (int i = 0; i < late.size(); ++i) model.setPanel(late.at(backwards ? late.size() - 1 - i : i), true, 160, 50);
}
// (the open ones that are there)
QVariantMap Places(const DockLayoutModel &model) {
    QVariantMap out;
    for (const QVariant &value : model.groups()) {
        const QVariantMap group = value.toMap();
        if (group.value("floating").toBool()) out.insert(group.value("tabs").toStringList().first(), RectOf(group));
    }
    return out;
}
// One window size, one arrangement: whatever sizes the window had before, after a start, and before and after the map.
void TestShortWindowIsAlwaysTheSame() {
    const QRectF resized(10, 10, 1400, 742), full(10, 10, 1900, 1002);
    const QRectF shortWindow(10, 10, 1220, 572);
    DockLayoutModel model;
    StartApp(model, shortWindow, CrowdedLayout());
    const QVariantMap shown = Places(model);
    Check(shown.size() == kCrowded.size(), "the crowded layout did not open");

    DockLayoutModel otherOrder;
    StartApp(otherOrder, shortWindow, CrowdedLayout(), true);
    Check(Places(otherOrder) == shown, "the order the panels come in changes their places");

    for (const QRectF &other : {full, resized, QRectF(10, 10, 1080, 522)}) {
        model.setArea(other);
        const QVariantMap there = Places(model);
        model.setArea(shortWindow);
        Check(Places(model) == shown, "resizing and back moved the floating panels");
        for (int step = 0; step <= 20; ++step)   // (a window's edge dragged)
            model.setArea(QRectF(10, 10, 1220 + (other.width() - 1220) * step / 20,
                                 572 + (other.height() - 572) * step / 20));
        Check(Places(model) == there, "the other size's places are not the same the second time");
        DockLayoutModel restarted;
        StartApp(restarted, other, model.state());
        Check(Places(restarted) == there, "a restart moved panels in the other size");
        restarted.setArea(shortWindow);
        Check(Places(restarted) == shown, "a restart in another size changed the short window's places");
        for (int step = 20; step >= 0; --step)
            model.setArea(QRectF(10, 10, 1220 + (other.width() - 1220) * step / 20,
                                 572 + (other.height() - 572) * step / 20));
        Check(Places(model) == shown, "dragging the window's edge and back moved the floating panels");
    }
    for (int start = 0; start < 3; ++start) {
        DockLayoutModel restarted;
        StartApp(restarted, shortWindow, model.state());
        Check(Places(restarted) == shown, "a restart moved the floating panels");
        restarted.setArea(full);
        restarted.setArea(shortWindow);
        Check(Places(restarted) == shown, "maximizing after a restart moved the floating panels");
    }

    // A map closed and opened, everything hidden, drawing: nothing else moves.
    model.setHideAll(true);
    model.setArea(full);
    model.setArea(shortWindow);
    model.setHideAll(false);
    Check(Places(model) == shown, "hiding the panels while resizing moved them");
    for (const auto &name : kOccasional) {
        model.setPanel(name, true, 160, 50);
        auto others = Places(model);
        Check(others.contains(name), "an occasional panel did not come");
        const QVariant place = others.take(name);
        Check(others == shown, "an occasional panel moved the others");
        model.setArea(full);
        model.setArea(shortWindow);
        Check(Places(model).value(name) == place, "an occasional panel came back elsewhere");
        model.setPanel(name, false, 160, 50);
    }

    // Dropped somewhere: it stays there and so do the others, through a resize and a restart.
    model.beginDrag(model.groupOf("camera"), {}, shown.value("camera").toRectF());
    const QRectF dropped(420, 250, 260, 112);
    model.endDrag(dropped);
    auto moved = shown;
    moved.insert("camera", dropped);
    Check(Places(model) == moved, "a drop moved the other panels, or not to where it was dropped");
    model.setArea(full);
    model.setArea(shortWindow);
    Check(Places(model) == moved, "maximizing and restoring undid a drop's arrangement");
    DockLayoutModel restarted;
    StartApp(restarted, shortWindow, model.state());
    Check(Places(restarted) == moved, "a restart undid a drop's arrangement");
}

// Whatever is done to the layout, a restart and a detour over another size show the same places.
void TestShortWindowKeepsPlacesThroughEdits() {
    const QRectF shortWindow(10, 10, 1220, 572), other(10, 10, 1100, 600), full(10, 10, 1900, 1002);
    unsigned seed = 7;
    const auto random = [&](int below) {
        seed = seed * 1103515245u + 12345u;
        return static_cast<int>((seed >> 16) % static_cast<unsigned>(below));
    };
    DockLayoutModel model;
    StartApp(model, shortWindow, CrowdedLayout());
    for (int step = 0; step < 300; ++step) {
        const QString panel = kCrowded.at(random(kCrowded.size()));
        const QString group = model.groupOf(panel);
        const QVariantMap before = Places(model);
        const int action = random(9);
        QStringList touched{panel};
        if (action == 0) {
            const QRectF from = before.value(panel).toRectF();
            if (!from.isValid()) continue;
            model.beginDrag(group, {}, from);
            model.endDrag(QRectF(QPointF(10 + random(900), 10 + random(400)), from.size()));
        } else if (action == 1) {
            model.raise(group);
        } else if (action == 2) {
            model.setCollapsed(group, random(2) == 0);
        } else if (action == 3) {
            if (panel != "splits" && panel != "playback") model.setOpen(panel, !model.isOpen(panel));
        } else if (action == 4) {
            const QVariantList splitters = model.splitters();
            const QVariantMap splitter = splitters.at(random(splitters.size())).toMap();
            model.setRatio(splitter.value("id").toString(), 0.1 + 0.01 * random(50));
        } else if (action == 5) {
            model.revealPanel(panel);
        } else if (action == 6) {
            model.setPanel("drawings", random(2) == 0, 160, 50);
            touched << "drawings";
        } else if (action == 7) {
            model.setOpen("inputs", !model.isOpen("inputs"));
        } else {
            model.setArea(step % 2 ? other : full);
            model.setOpen("base", !model.isOpen("base"));
            model.setArea(shortWindow);
        }
        const QVariantMap now = Places(model);
        // (a window's own size: an edit in another one may rearrange this one)
        for (auto it = before.cbegin(); action != 8 && it != before.cend(); ++it)
            if (!touched.contains(it.key()) && now.contains(it.key()))
                Check(now.value(it.key()) == it.value(), "an edit moved another floating panel: " +
                                                                 it.key().toStdString());
        if (action == 1 || action == 2 || action == 5)
            Check(!before.contains(panel) || now.value(panel).toRectF().topLeft() == before.value(panel).toRectF().topLeft(),
                  "a click moved its panel");
        DockLayoutModel restarted;
        StartApp(restarted, shortWindow, model.state());
        if (now.contains("drawings")) restarted.setPanel("drawings", true, 160, 50);
        Check(Places(restarted) == now, "a restart moved the floating panels after an edit");
        model.setArea(full);
        const QVariantMap wide = Places(model);
        restarted.setArea(full);
        Check(Places(restarted) == wide, "a restart changed the larger window's places");
        model.setArea(other);
        model.setArea(shortWindow);
        Check(Places(model) == now, "a resize and back moved the floating panels after an edit");
    }
}

// A small window draws the whole interface smaller instead of moving panels: the layout has at least the room of the
// reference window, so its panels keep their sizes and their distances to each other and to the edges.
void TestInterfaceScalesWithTheWindow() {
    using forevertas::app::DockDefaults;
    const auto near = [](qreal one, qreal other) { return std::abs(one - other) < 1e-9; };
    for (const QSizeF &size : {QSizeF(1420, 820), QSizeF(1920, 1080), QSizeF(2560, 1440)})
        for (const qreal chosen : {0.7, 1.0, 1.6})
            Check(near(DockDefaults::zoomFor(chosen, size.width(), size.height(), true), chosen),
                  "a window of the default size or larger changed the chosen zoom");
    Check(near(DockDefaults::zoomFor(1, 1240, 650, true), 650.0 / 820), "1240x650 is held by its height");
    Check(near(DockDefaults::zoomFor(1, 1280, 800, true), 1280.0 / 1420), "1280x800 is held by its width");
    Check(near(DockDefaults::zoomFor(1.5, 1280, 800, true), 1.5 * 1280 / 1420), "the chosen zoom is not kept in proportion");
    Check(near(DockDefaults::zoomFor(1, 900, 400, true), 0.7) && near(DockDefaults::zoomFor(0.7, 1240, 580, true), 0.7),
          "the interface got too small to read");
    Check(near(DockDefaults::zoomFor(1, 720, 820, false), 1) && DockDefaults::zoomFor(1, 500, 820, false) < 1,
          "without the race view, the window need only be as wide as the panels");
    Check(near(DockDefaults::zoomFor(1.2, 0, 0, true), 1.2), "a window without a size yet changed the zoom");
    qreal last = 0;
    for (int height = 580; height <= 900; ++height) {
        const qreal zoom = DockDefaults::zoomFor(1, 1600, height, true);
        Check(zoom >= last && zoom - last < 0.0013 + (last == 0 ? 1 : 0), "the zoom jumps while the window grows");
        last = zoom;
    }

    // The menu and tab bars take 58 of the interface's own pixels, the margins 10 on each side.
    const auto areaOf = [](qreal width, qreal height) {
        const qreal zoom = DockDefaults::zoomFor(1, width, height, true);
        return QRectF(10, 10, width / zoom - 20, height / zoom - 78);
    };
    const auto reference = areaOf(1420, 820);
    Check(reference == QRectF(10, 10, 1400, 742), "the reference window's area");
    DockLayoutModel model;
    StartApp(model, reference, CrowdedLayout());
    const QVariantMap made = Places(model);
    for (const QSizeF &size : {QSizeF(1240, 650), QSizeF(1280, 800), QSizeF(1240, 580), QSizeF(1366, 728),
                               QSizeF(1920, 1080), QSizeF(2560, 1440)}) {
        model.setArea(areaOf(size.width(), size.height()));
        const QVariantMap now = Places(model);
        Check(now.size() == made.size(), "a panel left a scaled window");
        for (auto it = made.cbegin(); it != made.cend(); ++it) {
            const QRectF rect = now.value(it.key()).toRectF();
            Check(rect.size() == it->toRectF().size() && model.area().adjusted(-0.01, -0.01, 0.01, 0.01).contains(rect),
                  "a floating panel was squeezed or left a scaled window");
            // (those that were clear of each other are not pushed together)
            for (auto other = made.cbegin(); other != it; ++other)
                Check(it->toRectF().intersects(other->toRectF()) || !rect.intersects(now.value(other.key()).toRectF()),
                      "a scaled window pushed two floating panels together");
        }
        // (whole pixels of an area that is not)
        Check(std::abs(RectOf(GroupWith(model, "base")).width() - 390) < 1 &&
                      std::abs(RectOf(GroupWith(model, "inputs")).width() - 300) < 1,
              "a scaled window changed a docked column");
    }
    model.setArea(reference);
    Check(Places(model) == made, "the reference window's places changed after a detour");
    // (exactly the same shape: exactly the same layout)
    model.setArea(areaOf(1420 * 0.8, 820 * 0.8));
    Check(Places(model) == made, "a window of the same shape shows another layout");
}

// A first start's layout is the user's once the window has settled: saved, and the same at each size after restarts.
void TestFirstStartLayoutIsKept() {
    using forevertas::app::DockDefaults;
    const auto defaultFor = [](const QRectF &area) {
        return DockDefaults::state(area.width(), area.height(), 10, 8, 32);
    };
    const auto start = [&](DockLayoutModel &model, const QRectF &area, const QString &saved) {
        for (const auto &name : QStringList{"inputs", "race", "base", "help", "results", "whiteboard", "camera",
                                            "telemetry", "splits", "playback"})
            model.setPanel(name, true, 160, 50);
        model.setArea(area);
        model.setDefaultState(defaultFor(area));
        model.setState(saved);
        model.setShown(true);
    };
    const auto resize = [&](DockLayoutModel &model, const QRectF &area) {
        model.setArea(area);
        model.setDefaultState(defaultFor(area));
    };
    const QRectF opened(10, 10, 1400, 742), maximized(10, 10, 1900, 1002);
    DockLayoutModel model;
    QString saved;
    QObject::connect(&model, &DockLayoutModel::stateChanged, &model, [&] { saved = model.state(); });
    start(model, opened, {});
    resize(model, maximized);
    DockLayoutModel wide;
    start(wide, maximized, {});
    Check(Places(model) == Places(wide), "a window maximized as it starts keeps the default of the smaller one");
    const QVariantMap large = Places(model);
    saved.clear();
    QEventLoop wait;
    QTimer::singleShot(2300, &wait, &QEventLoop::quit);
    wait.exec();
    Check(!saved.isEmpty(), "a first start's layout is not saved once the window has settled");
    resize(model, opened);
    const QVariantMap small = Places(model);
    for (const QRectF &area : {opened, maximized}) {
        DockLayoutModel restarted;
        start(restarted, area, saved);
        Check(Places(restarted) == (area == opened ? small : large), "a restart in another size changed the layout");
        resize(restarted, opened);
        Check(Places(restarted) == small, "the small window's layout differs after a restart");
        resize(restarted, maximized);
        Check(Places(restarted) == large, "the large window's layout differs after a restart");
    }
}

// Where the race view's own words go: inside the free center, under no floating panel.
void TestFreeCenter() {
    DockLayoutModel model;
    model.setDefaultState(DefaultState());
    model.setArea(QRectF(0, 0, 1600, 1000));
    for (const QString &panel : QStringList{"inputs", "graphics", "bruteforce", "code", "playback", "splits"})
        model.setPanel(panel, true, 220, 140);
    model.setState(QString());
    const QRectF center = model.center();
    const QRectF free = model.freeCenter();
    int floating = 0;
    for (const QVariant &value : model.groups()) {
        const QVariantMap group = value.toMap();
        if (!group.value("floating").toBool()) continue;
        ++floating;
        const QRectF rect(group.value("x").toDouble(), group.value("y").toDouble(), group.value("width").toDouble(),
                          group.value("height").toDouble());
        Check(!free.intersects(rect), "the free center is under a floating panel");
    }
    Check(floating > 0, "the default layout has floating panels");
    Check(center.contains(free) && free.width() > 200 && free.height() > 100, "the free center is a usable part of center");
    for (const QVariant &value : model.groups()) {
        const QVariantMap group = value.toMap();
        if (group.value("floating").toBool()) model.setOpen(group.value("tabs").toStringList().value(0), false);
    }
    Check(model.freeCenter() == model.center(), "with no floating panel the whole center is free");
}

}  // namespace

// Side tabs: the group keeps its panels' minimum widths beside the column of tabs.
void TestSideTabsKeepPanelMinimum() {
    DockTree tree;
    tree.dock(DockGroup{{}, {"graphics", "tases"}, "graphics"}, {}, "left", 0.2, 300);
    const auto minimums = [](const QString &) { return DockPanelState{true, QSizeF(220, 120)}; };
    const QRectF area(0, 0, 1400, 800);
    auto geometry = tree.compute(area, 10, QSizeF(160, 120), minimums);
    Check(geometry.groups.size() == 1 && geometry.groups.front().rect.width() == 300, "a 300 px column of tabs");
    Check(tree.setStyle(tree.groupOf("graphics"), "side"), "side tabs");
    geometry = tree.compute(area, 10, QSizeF(160, 120), minimums);
    Check(geometry.groups.front().rect.width() >= 220 + forevertas::app::kDockSideTabsWidth,
          "as side tabs the column keeps 220 px for its panels next to the tabs");
    DockTree floating;
    floating.addFloating(DockGroup{{}, {"graphics"}, "graphics", "side"}, QRectF(100, 100, 260, 300));
    geometry = floating.compute(area, 10, QSizeF(160, 120), minimums);
    Check(geometry.groups.size() == 1 && geometry.groups.front().rect.width() >= 220 + forevertas::app::kDockSideTabsWidth,
          "a floating group of side tabs too");
}

// A collapsed group keeps every row of its tabs (DockFrame tells the layout how much taller its header is).
void TestCollapsedGroupKeepsItsTabRows() {
    DockLayoutModel model;
    model.setDefaultState(DefaultState());
    model.setArea(QRectF(0, 0, 1400, 900));
    model.setHeaderHeight(32);
    for (const QString &panel : QStringList{"inputs", "graphics", "bruteforce", "code", "playback"})
        model.setPanel(panel, true, 220, 140);
    model.setState(QString());
    const QString group = model.groupOf("bruteforce");
    model.toggleFloating(group);
    Check(model.isFloating(model.groupOf("bruteforce")), "a floating group");
    const QString floating = model.groupOf("bruteforce");
    model.setCollapsed(floating, true);
    Check(RectOf(GroupWith(model, "bruteforce")).height() == 32, "collapsed: one header row");
    model.setHeaderExtra(floating, 28);
    Check(RectOf(GroupWith(model, "bruteforce")).height() == 60, "collapsed: its two rows of tabs");
    model.setCollapsed(floating, false);
    Check(RectOf(GroupWith(model, "bruteforce")).height() > 60, "expanded again");
}

// Headers hidden are hidden at the next start (reported: they came back), read again from the settings file.
void TestHiddenHeadersAreKept() {
    const QString key = QStringLiteral("dock/headersHiddenTest");
    forevertas::app::AppSettings::Instance().remove(key);
    DockLayoutModel first;
    first.setHeadersKey(key);
    for (const QString &panel : QStringList{"inputs", "target", "search"}) first.setHeaderShown(panel, false);
    first.setHeaderShown("target", true);
    forevertas::app::AppSettings::Instance().sync();
    // as a new start reads it: from the file
    forevertas::app::AppSettings::Instance().setValue(key, QSettings().value(key, QString()));
    DockLayoutModel next;
    next.setHeadersKey(key);
    Check(next.hiddenHeaders() == QStringList{"inputs", "search"} && next.headerShown("target") && !next.headerShown("search"),
          "hidden headers are kept");
    forevertas::app::AppSettings::Instance().remove(key);
    forevertas::app::AppSettings::Instance().remove(key + QStringLiteral("Chosen"));
}

// Up to 0.5.1 a click on a panel's top edge hid its header and the tabs of its group (reported: Target open and nowhere
// to be seen). Those come back once; the header of a panel alone, and what is chosen since, stay hidden.
void TestOldHiddenHeadersGiveTabsBack() {
    auto &settings = forevertas::app::AppSettings::Instance();
    const QString key = QStringLiteral("dock/headersHiddenOld");
    settings.remove(key + QStringLiteral("Chosen"));
    settings.setValue(key, QStringLiteral("base,inputs,passes"));
    forevertas::app::DockTree tree;
    tree.dock({{}, {"base", "target"}, "base"}, {}, "right", 0.3);
    tree.dock({{}, {"inputs"}, "inputs"}, {}, "left", 0.2);
    tree.dock({{}, {"passes", "search"}, "passes"}, {}, "bottom", 0.2);
    tree.setClosed("search", true);
    const auto start = [&](DockLayoutModel &model) {
        model.setHeadersKey(key);
        for (const QString &panel : QStringList{"base", "target", "inputs", "passes", "search"}) model.setPanel(panel, true, 0, 0);
        model.setState(QString::fromUtf8(QJsonDocument(tree.toJson()).toJson()));
    };
    DockLayoutModel first;
    start(first);
    Check(first.headerShown("base"), "a header hidden in front of other tabs comes back");
    Check(!first.headerShown("inputs") && !first.headerShown("passes"), "a header over no other open tab stays hidden");
    first.setHeaderShown("base", false);
    DockLayoutModel second;
    start(second);
    Check(!second.headerShown("base") && !second.headerShown("inputs"), "a header hidden since stays hidden");
    settings.remove(key);
    settings.remove(key + QStringLiteral("Chosen"));
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("DockLayoutTests"));
    QStandardPaths::setTestModeEnabled(true);   // never the user's own settings
    try {
        TestHiddenHeadersAreKept();
        TestOldHiddenHeadersGiveTabsBack();
        TestTree();
        TestSearchControlsMigration();
        TestConditionsMigration();
        TestSnapping();
        TestModel();
        TestFreeCenter();
        TestLayoutSavedDuringDrag();
        TestLayoutRestoreAcrossStartupResize();
        TestRevealDockPanel();
        TestFirstFloatPlacementAvoidsControls();
        TestShortWindowIsAlwaysTheSame();
        TestShortWindowKeepsPlacesThroughEdits();
        TestInterfaceScalesWithTheWindow();
        TestFirstStartLayoutIsKept();
        TestSideTabsKeepPanelMinimum();
        TestCollapsedGroupKeepsItsTabRows();
    } catch (const std::exception &error) {
        std::cerr << "dock layout test failed: " << error.what() << '\n';
        return 1;
    }
    std::cout << "dock layout tests passed\n";
    return 0;
}
