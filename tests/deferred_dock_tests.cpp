// Start with the normal layout, open the real Code and TAS Together pages via
// the dock, hide them and revisit. No map, search, login or session needed.
#include "app/app_settings.h"
#include "app/dock_defaults.h"
#include "app/dock_layout.h"
#include "app/help_catalog.h"
#include "app/remote/remote_search.h"
#include "app/together_link.h"
#include "test_tabs.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/race_timeline_item.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QHash>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>

int main(int argc, char **argv) {
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("DeferredDockTests"));
    QStandardPaths::setTestModeEnabled(true);
    if (app.arguments().contains(QStringLiteral("--saved-layouts"))) {
        QCoreApplication::setApplicationName(QStringLiteral("SavedLayoutsTests"));   // (settings of its own)
        auto &settings = forevertas::app::AppSettings::Instance();
        settings.remove(QStringLiteral("ui/layout"));
        settings.remove(QStringLiteral("dock/headersHiddenChosen"));
        settings.setValue(QStringLiteral("dock/headersHidden"), QStringLiteral("base"));
    }
    forevertas::tests::TestTabs tabs;
    const bool tabStripTest = app.arguments().contains(QStringLiteral("--tab-strip"));
    const bool savedLayoutsTest = app.arguments().contains(QStringLiteral("--saved-layouts"));
    constexpr int appended = 18;
    if (tabStripTest) {
        for (int i = 0; i < appended; ++i) tabs.tabs().newTab();
    }
    forevertas::viewer::RegisterRaceViewerQmlTypes();
    forevertas::app::remote::RemoteSearch remote;
    forevertas::app::TogetherLink together(tabs.tabs(), &remote);
    QQmlApplicationEngine engine;
    engine.addImportPath(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR));
    engine.setInitialProperties({
        {QStringLiteral("tabs"), QVariant::fromValue(tabs.object())},
        {QStringLiteral("together"), QVariant::fromValue(static_cast<QObject *>(&together))},
        {QStringLiteral("remote"), QVariant::fromValue(static_cast<QObject *>(&remote))}});
    QElapsedTimer clock;
    clock.start();
    qint64 last = 0, worst = 0, firstAnimation = -1, firstSwap = -1;
    QTimer beat;
    beat.setInterval(4);
    beat.setTimerType(Qt::PreciseTimer);
    QObject::connect(&beat, &QTimer::timeout, &app, [&] {
        const auto now = clock.elapsed();
        worst = std::max(worst, now - last);
        last = now;
    });
    beat.start();
    const QString file = qEnvironmentVariable("FOREVERTAS_TEST_MAIN_QML");
    if (file.isEmpty())
        engine.loadFromModule(QStringLiteral("ForeverTAS"), QStringLiteral("Main"));
    else
        engine.load(QUrl::fromLocalFile(file));
    auto *w = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
    if (!w) return 1;
    const auto loaded = clock.elapsed();
    const auto count = [](QObject *o) { return o->findChildren<QObject *>().size(); };
    const auto find = [&](const char *name) -> QQuickItem * {
        return w->findChild<QQuickItem *>(QString::fromLatin1(name));
    };
    QObject::connect(w, &QQuickWindow::afterAnimating, &app, [&] {
        if (firstAnimation < 0) firstAnimation = clock.elapsed();
    });
    QObject::connect(w, &QQuickWindow::frameSwapped, &app, [&] {
        if (firstSwap < 0) firstSwap = clock.elapsed();
    }, Qt::QueuedConnection);
    const auto settle = [&](auto ready, int limit) {
        QElapsedTimer step;
        step.start();
        do {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            if (ready()) return true;
            QThread::msleep(1);
        } while (step.elapsed() < limit);
        return ready();
    };
    w->show();
    w->requestUpdate();
    settle([&] { return firstAnimation >= 0; }, 3000);
    settle([] { return false; }, 250);
    if (app.arguments().contains(QStringLiteral("--view-menu-order"))) {
        auto *view = w->findChild<QObject *>(QStringLiteral("viewMenu"));
        if (!view || !QMetaObject::invokeMethod(view, "open") ||
            !settle([&] { return view->property("visible").toBool(); }, 2000)) return 61;
        const auto objectAt = [&](const char *method, int row) {
            QQmlExpression expression(qmlContext(view), view,
                                       QStringLiteral("%1(%2)").arg(QString::fromLatin1(method)).arg(row));
            return expression.evaluate().value<QObject *>();
        };
        QStringList ids;
        QString previous;
        int row = 0;
        for (; row < view->property("count").toInt(); ++row) {
            const auto *panel = objectAt("menuAt", row);
            if (!panel) break;
            const auto id = panel->property("panelId").toString();
            const auto title = panel->property("title").toString();
            if (id.isEmpty() || title.isEmpty() || ids.contains(id) ||
                (!previous.isEmpty() && QString::localeAwareCompare(previous, title) > 0)) {
                std::fprintf(stderr, "View panel out of order or duplicated: %s before %s (%s)\n",
                             qPrintable(previous), qPrintable(title), qPrintable(id));
                return 62;
            }
            if (panel->property("anchorRow").value<QObject *>() != objectAt("itemAt", row)) return 63;
            ids.push_back(id);
            previous = title;
        }
        // Every existing panel must be present. Accept future panels too,
        // provided they join the same sorted section.
        for (const auto *id : {"base", "camera", "code", "conditions", "attempts", "gearRevs", "graphics", "help",
                               "history", "inputs", "manualDrive", "passes", "playback", "race", "results",
                               "telemetry", "search", "speedometer", "splits", "target", "liveTas", "tases",
                               "triggers", "whiteboard"}) {
            if (!ids.contains(QString::fromLatin1(id))) return 64;
        }
        auto *separator = objectAt("itemAt", row);
        auto *drawings = objectAt("itemAt", row + 1);
        if (!separator || separator->objectName() != QStringLiteral("viewPanelMenuSeparator") ||
            !drawings || drawings->objectName() != QStringLiteral("viewDrawingsMenuItem") ||
            objectAt("menuAt", row + 1)) return 65;
        const bool open = drawings->property("marked").toBool();
        for (const bool expected : {!open, open}) {
            if (!QMetaObject::invokeMethod(drawings, "triggered") ||
                !settle([&] { return drawings->property("marked").toBool() == expected; }, 1000)) return 66;
        }
        std::printf("View: %d alphabetical panels, live submenu anchors, Drawings remains a separate action.\n", row);
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--short-window"))) {
        // Everything stays in reach in a 1240x650 window, at any zoom, and each window size has its own scale and
        // layout, whatever sizes came before.
        const auto fail = [](const QString &what) {
            std::fprintf(stderr, "short window: %s\n", qPrintable(what));
            return 70;
        };
        const QRectF windowRect(0, 0, 1240, 650);
        const auto sceneRect = [](QQuickItem *item) {
            return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
        };
        const auto sendWheel = [&](const QPointF &at, int steps) {
            QWheelEvent wheel(at, w->mapToGlobal(at.toPoint()), QPoint(), QPoint(0, 120 * steps), Qt::NoButton,
                              Qt::NoModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(w, &wheel);
        };
        const auto sendKey = [&](Qt::Key key) {
            QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier);
            QCoreApplication::sendEvent(w, &down);
            QKeyEvent up(QEvent::KeyRelease, key, Qt::NoModifier);
            QCoreApplication::sendEvent(w, &up);
        };
        const auto press = [&](const QPointF &at, bool release = true) {
            const QPointF global = w->mapToGlobal(at.toPoint());
            QMouseEvent down(QEvent::MouseButtonPress, at, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(w, &down);
            if (!release) return;
            QMouseEvent up(QEvent::MouseButtonRelease, at, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(w, &up);
        };
        w->showNormal();
        w->resize(1240, 650);
        w->requestActivate();
        if (!settle([&] { return w->width() == 1240 && w->height() == 650 && w->isActive(); }, 2000))
            return fail(QStringLiteral("the window did not take its size"));

        // The View menu to its last row, with the wheel and with Down; Preferences with its Close button.
        auto *view = w->findChild<QObject *>(QStringLiteral("viewMenu"));
        auto *bar = find("mainMenuBar");
        auto *preferences = w->findChild<QObject *>(QStringLiteral("preferencesDialog"));
        if (!view || !bar || !preferences) return fail(QStringLiteral("no View menu or Preferences"));
        const auto viewTitle = [&]() -> QQuickItem * {
            for (int index = 0; index < bar->property("count").toInt(); ++index) {
                QQmlExpression at(qmlContext(bar), bar, QStringLiteral("itemAt(%1)").arg(index));
                auto *item = at.evaluate().value<QQuickItem *>();
                if (item && item->property("menu").value<QObject *>() == view) return item;
            }
            return nullptr;
        };
        for (const double zoom : {1.0, 1.6, 0.7}) {
            if (!QMetaObject::invokeMethod(w, "setZoom", Q_ARG(QVariant, zoom)))
                return fail(QStringLiteral("no zoom"));
            settle([] { return false; }, 100);
            const auto at = QStringLiteral(" at zoom %1").arg(zoom);
            for (const bool keys : {false, true}) {
                auto *title = viewTitle();
                if (!title) return fail(QStringLiteral("no View title"));
                press(sceneRect(title).center());
                if (!settle([&] { return view->property("opened").toBool(); }, 2000))
                    return fail(QStringLiteral("View did not open") + at);
                settle([] { return false; }, 60);
                auto *list = view->property("contentItem").value<QQuickItem *>();
                auto *last = view->findChild<QQuickItem *>(QStringLiteral("resetLayoutMenuItem"));
                if (!list || !last) return fail(QStringLiteral("no Reset layout row"));
                const QRectF shown = sceneRect(list);
                std::printf("View%s: rows shown at y %.0f to %.0f of 650\n", qPrintable(at), shown.top(), shown.bottom());
                if (!windowRect.adjusted(0, -0.5, 0, 0.5).contains(shown))
                    return fail(QStringLiteral("the View menu runs out of the window") + at);
                // It starts right below its title, not over it nor far from it.
                const double gap = shown.top() - sceneRect(bar).bottom();
                if (gap < 0 || gap > 14 * zoom)
                    return fail(QStringLiteral("the View menu opened %1 px from the menu bar").arg(gap) + at);
                const auto reached = [&] {
                    const QRectF row = sceneRect(last);
                    return !row.isEmpty() && sceneRect(list).adjusted(0, -1, 0, 1).contains(row);
                };
                if (!keys) {
                    for (int step = 0; step < 60 && !reached(); ++step) {
                        sendWheel(QPointF(shown.left() + 12, shown.center().y()), -1);
                        settle([] { return false; }, 5);
                    }
                } else {
                    for (int step = 0; step < 80 && !(reached() && last->property("highlighted").toBool()); ++step) {
                        sendKey(Qt::Key_Down);
                        settle([] { return false; }, 5);
                    }
                }
                if (!reached() || (keys && !last->property("highlighted").toBool()))
                    return fail((keys ? QStringLiteral("Down") : QStringLiteral("the wheel")) +
                                QStringLiteral(" does not reach Reset layout") + at);
                if (!QMetaObject::invokeMethod(view, "close") ||
                    !settle([&] { return !view->property("visible").toBool(); }, 2000))
                    return fail(QStringLiteral("View did not close"));
            }
            if (!QMetaObject::invokeMethod(preferences, "open") ||
                !settle([&] { return find("preferencesSections") != nullptr; }, 2000))
                return fail(QStringLiteral("Preferences did not open") + at);
            for (int section = 0; section < find("preferencesSections")->property("count").toInt(); ++section) {
                preferences->setProperty("section", section);
                if (!settle([&] {
                        auto *close = find("closePreferencesButton");
                        return close && close->isVisible() && windowRect.contains(sceneRect(close)) &&
                               windowRect.contains(sceneRect(find("preferencesSections")));
                    }, 1000))
                    return fail(QStringLiteral("Preferences page %1: its tabs or Close are out of the window")
                                        .arg(section) + at);
            }
            QMetaObject::invokeMethod(preferences, "close");
            settle([&] { return !preferences->property("visible").toBool(); }, 2000);
        }
        QMetaObject::invokeMethod(w, "setZoom", Q_ARG(QVariant, 1.0));
        settle([] { return false; }, 100);
        std::puts("View reaches its last row by wheel and by key, and Preferences keeps Close, at every zoom");

        auto *space = find("dockSpace");
        auto *model = space ? qobject_cast<forevertas::app::DockLayoutModel *>(
                                      space->property("layout").value<QObject *>()) : nullptr;
        if (!model) return fail(QStringLiteral("no dock"));
        const auto entryOf = [&](const QString &id) {
            for (const auto &value : model->groups())
                if (value.toMap().value(QStringLiteral("id")).toString() == id) return value.toMap();
            return QVariantMap();
        };
        const auto panelOf = [&](const QString &panel) -> QQuickItem * {
            QVariant item;
            QMetaObject::invokeMethod(space, "panel", Q_RETURN_ARG(QVariant, item), Q_ARG(QVariant, panel));
            return qobject_cast<QQuickItem *>(item.value<QObject *>());
        };

        // The interface shrinks and grows with the window.
        for (const char *panel : {"help", "graphics"}) model->toggleFloating(model->groupOf(QString::fromLatin1(panel)));
        settle([] { return false; }, 700);
        auto *ui = find("uiLayer");
        if (!ui) return fail(QStringLiteral("no interface layer"));
        // where each frame is in the window (px)
        const auto layoutNow = [&] {
            QHash<QString, QRectF> frames;
            for (const auto &value : model->groups()) {
                auto *panel = panelOf(value.toMap().value(QStringLiteral("current")).toString());
                auto *frame = panel ? panel->property("frame").value<QQuickItem *>() : nullptr;
                if (frame) frames.insert(value.toMap().value(QStringLiteral("id")).toString(), sceneRect(frame));
            }
            return frames;
        };
        const auto same = [](const QHash<QString, QRectF> &one, const QHash<QString, QRectF> &other) {
            if (one.size() != other.size()) return false;
            for (auto it = one.cbegin(); it != one.cend(); ++it) {
                const QRectF rect = other.value(it.key());
                if (std::abs(rect.x() - it->x()) > 0.1 || std::abs(rect.y() - it->y()) > 0.1 ||
                    std::abs(rect.width() - it->width()) > 0.1 || std::abs(rect.height() - it->height()) > 0.1)
                    return false;
            }
            return true;
        };
        const QSize wantedSizes[]{{1420, 820}, {1240, 650}, {1920, 1080}, {1280, 800}, {2560, 1440}, {1240, 650},
                                  {1420, 820}, {1280, 800}, {1920, 1080}, {1240, 650}, {2560, 1440}, {1420, 820}};
        for (const double chosen : {1.0, 1.3}) {
            QMetaObject::invokeMethod(w, "setZoom", Q_ARG(QVariant, chosen));
            QHash<QString, QHash<QString, QRectF>> seen;
            for (const QSize &size : wantedSizes) {
                const auto at = QStringLiteral(" at %1x%2, zoom %3").arg(size.width()).arg(size.height()).arg(chosen);
                w->resize(size);
                const double expected = forevertas::app::DockDefaults::zoomFor(chosen, size.width(), size.height(), true);
                if (!settle([&] { return w->size() == size && std::abs(ui->scale() - expected) < 1e-6; }, 2000))
                    return fail(QStringLiteral("the interface is drawn at %1, not %2").arg(ui->scale()).arg(expected) + at);
                settle([] { return false; }, 30);
                const auto shown = layoutNow();
                if (shown.size() < 6) return fail(QStringLiteral("too few panels") + at);
                for (const QRectF &frame : shown)
                    if (!QRectF(QPointF(), size).adjusted(-0.5, -0.5, 0.5, 0.5).contains(frame))
                        return fail(QStringLiteral("a panel runs out of the window") + at);
                const auto key = QStringLiteral("%1x%2").arg(size.width()).arg(size.height());
                if (seen.contains(key) && !same(seen.value(key), shown))
                    return fail(QStringLiteral("the layout is not the same the second time") + at);
                seen.insert(key, shown);
            }
        }
        QMetaObject::invokeMethod(w, "setZoom", Q_ARG(QVariant, 1.0));
        for (const char *panel : {"help", "graphics"}) model->toggleFloating(model->groupOf(QString::fromLatin1(panel)));
        w->resize(1240, 650);
        settle([&] { return w->size() == QSize(1240, 650); }, 2000);
        settle([] { return false; }, 700);
        std::puts("the interface scales with the window, and each size always has the same layout");

        // A button of a floating panel's header brings the panel forward, and does its own work.
        for (const char *panel : {"inputs", "graphics"}) {
            const auto id = QString::fromLatin1(panel);
            if (!model->isFloating(model->groupOf(id))) model->toggleFloating(model->groupOf(id));
        }
        const QString back = model->groupOf(QStringLiteral("inputs")), front = model->groupOf(QStringLiteral("graphics"));
        model->placeFloating(back, QRectF(320, 120, 360, 240));
        model->placeFloating(front, QRectF(360, 220, 360, 240));
        settle([] { return false; }, 700);
        const auto orderOf = [&](const QString &id) { return entryOf(id).value(QStringLiteral("order")).toInt(); };
        const auto headerButton = [&](const char *name) -> QQuickItem * {
            auto *frame = panelOf(QStringLiteral("inputs"))->property("frame").value<QQuickItem *>();
            QList<QQuickItem *> items = frame ? frame->childItems() : QList<QQuickItem *>();
            for (qsizetype i = 0; i < items.size(); ++i) {
                if (items[i]->objectName() == QLatin1String(name)) return items[i];
                items += items[i]->childItems();
            }
            return nullptr;
        };
        for (const bool collapsed : {true, false}) {
            model->raise(front);
            settle([] { return false; }, 60);
            auto *button = headerButton("dockCollapseButton");
            if (!button || orderOf(back) >= orderOf(front)) return fail(QStringLiteral("no covered floating panel"));
            press(sceneRect(button).center());
            if (!settle([&] {
                    return orderOf(back) > orderOf(front) &&
                           entryOf(back).value(QStringLiteral("collapsed")).toBool() == collapsed;
                }, 1000))
                return fail(QStringLiteral("a header button did not bring its floating panel forward"));
            settle([] { return false; }, 700);
        }
        std::puts("a floating panel's header buttons bring it forward");
        return 0;
    }
    if (savedLayoutsTest) {
        // Whatever layout was saved, each open panel has a tab, a side tab or a section to click (reported: Target open
        // in the View menu and nowhere in the window, at every start).
        using forevertas::app::DockGroup;
        using forevertas::app::DockTree;
        auto *space = find("dockSpace");
        auto *model = space ? qobject_cast<forevertas::app::DockLayoutModel *>(space->property("layout").value<QObject *>()) : nullptr;
        if (!model) return 2;
        QStringList panels;
        for (auto *const panel : space->childItems())
            if (panel->property("isDockPanel").toBool()) panels.push_back(panel->property("panelId").toString());
        w->showNormal();
        const auto front = [&](const QString &panel) {
            for (const QVariant &group : model->groups())
                if (group.toMap().value(QStringLiteral("tabs")).toStringList().contains(panel))
                    return group.toMap().value(QStringLiteral("current")).toString();
            return QString();
        };
        const auto unreachable = [&] {
            QStringList missing;
            for (const QString &panel : panels) {
                if (!model->isShown(panel)) continue;
                QVariant found;
                QMetaObject::invokeMethod(space, "panelTabItem", Q_RETURN_ARG(QVariant, found), Q_ARG(QVariant, panel));
                auto *const item = qobject_cast<QQuickItem *>(found.value<QObject *>());
                QString why;
                if (!item || !item->isVisible()) why = QStringLiteral("no tab");
                else if (item->objectName() == QStringLiteral("dockHeaderToggle") && front(panel) != panel)
                    why = QStringLiteral("its group's tabs are hidden");
                else {
                    const QPointF middle(item->width() / 2, item->height() / 2);
                    if (item->width() < 5 || item->height() < 5) why = QStringLiteral("its tab has no size");
                    for (auto *clip = item->parentItem(); clip && why.isEmpty(); clip = clip->parentItem())
                        if ((clip->clip() || clip == w->contentItem()) && !clip->contains(clip->mapFromItem(item, middle)))
                            why = QStringLiteral("its tab is cut off");
                    // a side tab or section below its own frame lies over something else
                    QVariant owner;
                    QMetaObject::invokeMethod(space, "panel", Q_RETURN_ARG(QVariant, owner), Q_ARG(QVariant, panel));
                    auto *const body = owner.value<QObject *>()->property("frame").value<QQuickItem *>();
                    if (why.isEmpty() && body && item->objectName() != QStringLiteral("dockHeaderToggle") &&
                        !body->contains(body->mapFromItem(item, middle)))
                        why = QStringLiteral("its tab is outside its group");
                }
                if (!why.isEmpty()) missing.push_back(panel + QStringLiteral(": ") + why);
            }
            return missing;
        };
        int failed = 0;
        const auto check = [&](const QString &what) {
            if (settle([&] { return unreachable().isEmpty(); }, 1500)) return;
            ++failed;
            std::fprintf(stderr, "%s: %s\n", qPrintable(what), qPrintable(unreachable().join(QStringLiteral(", "))));
        };
        // the start: the settings 0.5.1 left after a click on Base's top edge, which hid its group's tabs
        if (model->hiddenHeaders().contains(QStringLiteral("base"))) {
            std::fprintf(stderr, "the header 0.5.1 hid in front of other tabs stays hidden\n");
            ++failed;
        }
        w->resize(1920, 1080);
        check(QStringLiteral("the start"));
        std::mt19937 random(20261220u);
        const auto pick = [&](int count) { return static_cast<int>(random() % static_cast<unsigned>(count)); };
        const QStringList styles{QString(), QStringLiteral("side"), QStringLiteral("stacked")};
        const QStringList sides{QStringLiteral("left"), QStringLiteral("right"), QStringLiteral("top"), QStringLiteral("bottom"), QStringLiteral("center")};
        const QString usual = model->defaultState();
        for (int round = 0; round < 40; ++round) {
            auto tree = DockTree::FromJson(QJsonDocument::fromJson(usual.toUtf8()).object());
            if (!tree) return 3;
            for (int step = 0; step < 12; ++step) {
                const QString panel = panels[pick(static_cast<int>(panels.size()))], other = panels[pick(static_cast<int>(panels.size()))];
                const QString group = tree->groupOf(panel);
                switch (pick(6)) {
                case 0: if (panel != other && tree->removePanel(panel))
                            if (!tree->dock(DockGroup{{}, {panel}, panel}, tree->groupOf(other), sides[pick(5)], 0.1 + 0.1 * pick(8)))
                                tree->addFloating(DockGroup{{}, {panel}, panel}, QRectF(pick(900), pick(500), 200 + pick(400), 100 + pick(300)));
                        break;
                case 1: if (tree->removePanel(panel)) tree->addFloating(DockGroup{{}, {panel}, panel}, QRectF(pick(1900), pick(1000), 200 + pick(400), 60 + pick(300))); break;
                case 2: tree->setStyle(group, styles[pick(3)]); break;
                case 3: tree->setClosed(panel, pick(2) == 0); break;
                case 4: tree->setCurrent(group, panel); tree->setExpanded(group, panel, pick(2) == 0); break;
                case 5: tree->setCollapsed(group, pick(2) == 0); break;
                }
            }
            tree->setClosed(QStringLiteral("target"), false);
            // as 0.5.1 saved it: two panels did not exist
            if (round % 2 == 1)
                for (const char *const later : {"conditions", "searchControls"}) tree->removePanel(QString::fromLatin1(later));
            QJsonObject saved = tree->toJson();
            saved.insert(QStringLiteral("area"), QJsonArray{8, 8, 1904, 1000});
            const QSize size = round % 4 < 2 ? QSize(1920, 1080) : QSize(1280, 720);
            w->resize(size);
            model->setState(QString::fromUtf8(QJsonDocument(saved).toJson(QJsonDocument::Compact)));
            check(QStringLiteral("layout %1 at %2x%3").arg(round).arg(size.width()).arg(size.height()));
        }
        std::printf("the start and 40 saved layouts: %d with a panel out of reach\n", failed);
        return failed == 0 ? 0 : 70;
    }
    if (tabStripTest) {
        const auto activeIsInStrip = [&] {
            auto *strip = find("tabStrip");
            // Repeater delegates have a visual parent and need not be QObject
            // descendants of the window. Ask the strip for its actual tab.
            QVariant item;
            if (!strip || !QMetaObject::invokeMethod(strip, "activeTabItem",
                                                    Q_RETURN_ARG(QVariant, item))) return false;
            auto *tab = qobject_cast<QQuickItem *>(item.value<QObject *>());
            if (!tab || !tab->isVisible()) return false;
            const QRectF tabRect = tab->mapRectToScene(QRectF(0, 0, tab->width(), tab->height()));
            if (tabRect.isEmpty()) return false;
            for (auto *clip = tab->parentItem(); clip; clip = clip->parentItem()) {
                if (!clip->clip()) continue;
                const QRectF area = clip->mapRectToScene(QRectF(0, 0, clip->width(), clip->height()));
                if (!area.adjusted(-1, -1, 1, 1).contains(tabRect)) return false;
            }
            return true;
        };
        w->showNormal();
        w->resize(1440, 820);
        if (!settle(activeIsInStrip, 1000)) {
            std::fprintf(stderr, "the initially selected tab is clipped out of the strip\n");
            return 60;
        }
        w->resize(1260, 690);
        if (!settle(activeIsInStrip, 1000)) return 61;
        tabs.tabs().setCurrentIndex(0);
        if (!settle(activeIsInStrip, 1000)) return 62;
        tabs.tabs().setCurrentIndex(appended);
        if (!settle(activeIsInStrip, 1000)) return 63;
        std::puts("tab overflow keeps the selected tab visible at startup, after resize and after selection");
        return 0;
    }
    auto *dock = find("dockSpace");
    auto *code = find("codePanel");
    auto *live = find("liveTasPanel");
    auto *layout = dock ? dock->property("layout").value<QObject *>() : nullptr;
    if (!layout || !code || !live) return 2;
    const bool hiddenAtStart = !code->property("onTop").toBool() &&
                               !live->property("onTop").toBool() && !find("simulationDebuggerPanel") &&
                               !find("liveTasScroll");
    std::printf("startup load_ms=%lld first_animation_ms=%lld first_swap_ms=%lld worst_heartbeat_ms=%lld objects=%lld code_descendants=%lld live_descendants=%lld hidden=%d\n",
                static_cast<long long>(loaded), static_cast<long long>(firstAnimation),
                static_cast<long long>(firstSwap), static_cast<long long>(worst),
                static_cast<long long>(count(w)), static_cast<long long>(count(code)), static_cast<long long>(count(live)), hiddenAtStart);
    if (qEnvironmentVariableIsSet("FOREVERTAS_DOCK_COUNTS")) {
        const auto all = dock->findChildren<QQuickItem *>();
        for (auto *panel : all) {
            if (panel->property("isDockPanel").toBool())
                std::printf("panel %s shown=%d descendants=%lld\n",
                            qPrintable(panel->property("panelId").toString()), panel->property("onTop").toBool(),
                            static_cast<long long>(count(panel)));
        }
    }
    const auto select = [&](const QString &id) {
        QString group;
        return QMetaObject::invokeMethod(layout, "setOpen", Q_ARG(QString, id), Q_ARG(bool, true)) &&
               QMetaObject::invokeMethod(layout, "groupOf", Q_RETURN_ARG(QString, group), Q_ARG(QString, id)) &&
               !group.isEmpty() && QMetaObject::invokeMethod(layout, "setCurrent", Q_ARG(QString, group), Q_ARG(QString, id));
    };
    const auto listingSize = [](QObject *body) {
        const auto value = body->property("groupSessions");
        if (value.metaType() == QMetaType::fromType<QJSValue>())
            return value.value<QJSValue>().property(QStringLiteral("length")).toInt();
        return static_cast<int>(value.toList().size());
    };
    for (const auto &pair : {std::pair{"code", "simulationDebuggerPanel"}, {"liveTas", "liveTasScroll"}}) {
        const auto before = clock.elapsed();
        if (!select(QString::fromLatin1(pair.first))) return 3;
        if (!settle([&] { const auto *v = find(pair.second); return v && v->isVisible(); }, 5000)) {
            std::fprintf(stderr, "%s not visible after selection\n", pair.first);
            return 4;
        }
        auto item = QPointer<QQuickItem>(find(pair.second));
        std::printf("opened %s show_ms=%lld children=%lld\n", pair.first,
                    static_cast<long long>(clock.elapsed() - before), static_cast<long long>(count(item)));
        const bool debugger = QString::fromLatin1(pair.first) == QStringLiteral("code");
        if (debugger && !item->setProperty("inspectionTab", 1)) return 5;
        QQuickItem *togetherBody = nullptr;
        if (!debugger) {
            togetherBody = item;
            while (togetherBody && togetherBody->metaObject()->indexOfProperty("groupSessions") < 0)
                togetherBody = togetherBody->parentItem();
            if (!togetherBody) return 10;
            // A stale local listing disappears on reopening. There are no
            // registered groups in the fixture, hence no network request.
            if (!togetherBody->setProperty("groupSessions", QVariantList{QVariantMap{
                    {QStringLiteral("name"), QStringLiteral("outdated")},
                    {QStringLiteral("groupName"), QStringLiteral("offline test")},
                    {QStringLiteral("map"), QVariantMap{{QStringLiteral("name"), QStringLiteral("test map")}}}}}) ||
                listingSize(togetherBody) != 1) return 10;
        }
        if (!select(QStringLiteral("base")) || !settle([&] { return item && !item->isVisible(); }, 2000)) return 6;
        if (!select(QString::fromLatin1(pair.first)) || !settle([&] { return item && item->isVisible(); }, 2000) ||
            item.data() != find(pair.second) || (debugger && item->property("inspectionTab").toInt() != 1)) return 7;
        if (togetherBody && !settle([&] {
                return listingSize(togetherBody) == 0;
            }, 2000)) return 11;
        if (!select(QStringLiteral("base"))) return 8;
    }
    auto *history = find("historyPanel"); // native selected-result identity remains live
    if (!history || history->findChild<QObject *>(QStringLiteral("historyRowMenu"))) return 12;
    if (!QMetaObject::invokeMethod(history, "closeVoiceResultMenu") ||
        history->findChild<QObject *>(QStringLiteral("historyRowMenu"))) return 13;
    if (!select(QStringLiteral("history")) || !settle([&]{
            return history->findChild<QObject *>(QStringLiteral("historyRowMenu")) != nullptr;
        }, 2000)) return 14;
    if (!select(QStringLiteral("results"))) return 15;
    for (const auto &pair : {std::pair{"setupsDialog", "setupListScroll"},
                             {"preferencesDialog", "preferencesSections"}}) {
        auto *dialog = w->findChild<QObject *>(QString::fromLatin1(pair.first));
        if (!dialog || find(pair.second)) return 16;
        const bool preferences = QString::fromLatin1(pair.first) == QStringLiteral("preferencesDialog");
        if (preferences) {
            w->showNormal();
            w->resize(1240, 650);
            if (!dialog->setProperty("section", 2)) return 17;
        }
        const auto before = clock.elapsed();
        if (!QMetaObject::invokeMethod(dialog, "open") ||
            !settle([&]{return dialog->property("visible").toBool() && find(pair.second);}, 2000)) return 18;
        QPointer<QQuickItem> page(find(pair.second));
        std::printf("opened %s show_ms=%lld\n", pair.first, static_cast<long long>(clock.elapsed()-before));
        if (preferences) {
            if (page->property("currentIndex").toInt() != 2) return 19;
            for (int section = 0; section < page->property("count").toInt(); ++section) {
                if (!dialog->setProperty("section", section) || !settle([&] {
                    auto *close = find("closePreferencesButton");
                    if (!close || !close->isVisible() ||
                        page->property("currentIndex").toInt() != section) return false;
                    const QRectF rect = close->mapRectToScene(QRectF(0, 0, close->width(), close->height()));
                    return !rect.isEmpty() &&
                           QRectF(0, 0, w->width(), w->height()).contains(rect);
                }, 1000)) {
                    std::fprintf(stderr, "Preferences Close is off-screen at %dx%d in section %d\n",
                                 w->width(), w->height(), section);
                    return 64;
                }
            }
        }
        if (!QMetaObject::invokeMethod(dialog, "close") ||
            !settle([&]{return !dialog->property("visible").toBool();}, 2000)) return 20;
        if (!QMetaObject::invokeMethod(dialog, "open") ||
            !settle([&]{return dialog->property("visible").toBool();}, 2000) ||
            !page || page.data() != find(pair.second)) return 21;
        if (!QMetaObject::invokeMethod(dialog, "close") ||
            !settle([&]{return !dialog->property("visible").toBool();}, 2000)) return 22;
    }
    auto *viewMenu = w->findChild<QObject *>(QStringLiteral("viewMenu"));
    const auto submenuFor = [&](const QString &id) -> QObject * {
        if (viewMenu) for (auto *o : viewMenu->findChildren<QObject *>()) {
            if (o->metaObject()->indexOfProperty("actionsCreated") >= 0 &&
                o->property("panelId").toString() == id) return o;
        }
        return nullptr;
    };
    if (!viewMenu || submenuFor(QStringLiteral("inputs"))) return 23;
    const auto menuStart = clock.elapsed();
    if (!QMetaObject::invokeMethod(viewMenu, "open") ||
        !settle([&]{return viewMenu->property("visible").toBool() && submenuFor(QStringLiteral("help"));}, 2000)) return 24;
    auto *inputMenu = submenuFor(QStringLiteral("inputs"));
    auto *helpMenu = submenuFor(QStringLiteral("help"));
    if (!inputMenu || !helpMenu || inputMenu->property("count").toInt() != 0 ||
        helpMenu->property("count").toInt() != 0) return 25;
    std::printf("opened View panel menu shells_ms=%lld\n", static_cast<long long>(clock.elapsed()-menuStart));
    if (!QMetaObject::invokeMethod(inputMenu, "open") ||
        !settle([&]{return inputMenu->property("visible").toBool() && inputMenu->property("count").toInt()==5;}, 2000)) return 26;
    auto *header = inputMenu->findChild<QObject *>(QStringLiteral("panelHeaderMenuItem"));
    const auto hiddenHeaders = [&]{return layout->property("hiddenHeaders").toStringList();};
    const auto initialHeaders = hiddenHeaders();
    if (!header || !QMetaObject::invokeMethod(header, "triggered") ||
        !settle([&]{return hiddenHeaders().contains(QStringLiteral("inputs")) != initialHeaders.contains(QStringLiteral("inputs"));}, 1000)) return 27;
    if (!QMetaObject::invokeMethod(header, "triggered") ||
        !settle([&]{return hiddenHeaders() == initialHeaders;}, 1000) ||
        helpMenu->property("count").toInt() != 0) return 28;
    if (!QMetaObject::invokeMethod(inputMenu, "close")) return 29;
    // An open, unselected Target tab can be brought forward directly.
    auto *targetMenu = submenuFor(QStringLiteral("target"));
    auto *unselectedTarget = find("targetPanel");
    if (!select(QStringLiteral("base")) || !targetMenu || !unselectedTarget ||
        !QMetaObject::invokeMethod(targetMenu, "open") ||
        !settle([&] { return targetMenu->property("count").toInt() == 5; }, 1000)) return 52;
    auto *reveal = targetMenu->findChild<QObject *>(QStringLiteral("panelRevealMenuItem"));
    for (const char *name : {"panelRevealMenuItem", "panelShownMenuItem", "panelHeaderMenuItem",
                             "panelFloatingMenuItem", "panelCollapsedMenuItem"}) {
        const auto *action = targetMenu->findChild<QObject *>(QString::fromLatin1(name));
        const auto help = forevertas::app::HelpCatalog::Instance().entry(QString::fromLatin1(name));
        if (!action || help.value(QStringLiteral("title")).toString() != action->property("text").toString()) {
            std::fprintf(stderr, "the Help panel does not explain %s under its name\n", name);
            return 58;
        }
    }
    if (!reveal || unselectedTarget->property("onTop").toBool() ||
        !reveal->property("enabled").toBool() || !QMetaObject::invokeMethod(reveal, "triggered") ||
        !settle([&] { return unselectedTarget->property("onTop").toBool(); }, 1000)) return 53;
    if (!QMetaObject::invokeMethod(targetMenu, "close") ||
        !QMetaObject::invokeMethod(viewMenu, "close")) return 29;
    // One document switch can remove the first two available pages of a
    // stack at once. Neither paint nor recreate an intermediate current page.
    auto *base = find("basePanel");
    auto *target = find("targetPanel");
    if (!base || !target) return 30;
    select(QStringLiteral("base"));
    QObject *frame = base->property("frame").value<QObject *>();
    const auto current = [&]{ return frame ? frame->property("currentPanel").toString() : QString(); };
    if (!frame || target->property("frame").value<QObject *>() != frame || current() != "base") return 31;
    base->setProperty("available", false);
    target->setProperty("available", false);
    if (current() != "base") {
        std::fprintf(stderr, "dock frames applied intermediate availability synchronously\n");
        return 32;
    }
    if (!settle([&]{ return !current().isEmpty() && current() != "base" && current() != "target"; },1000)) return 33;
    base->setProperty("available", true);
    target->setProperty("available", true);
    // An explicit selection is immediate, even with panel metadata awaiting the next turn.
    select(QStringLiteral("target"));
    if (current() != "target") return 34;
    QCoreApplication::processEvents();
    if (current() != "target" || base->property("frame").value<QObject *>() != frame ||
        target->property("frame").value<QObject *>() != frame) return 35;
    std::puts("dock availability coalesces: correct settled groups and immediate explicit selection");
    // With no map, the race view's hint sits where no floating panel covers it.
    {
        auto *hint = find("raceViewHint");
        // a desktop-sized window: the offscreen default leaves no race view between the panels
        w->resize(1600, 1000);
        settle([&]{ return layout->property("freeCenter").toRectF().width() > 200; }, 2000);
        if (!hint || !hint->isVisible()) return 50;
        const QRectF free = layout->property("freeCenter").toRectF();
        const QPointF middle = hint->mapToItem(dock, QPointF(hint->width() / 2, hint->height() / 2));
        if (free.isEmpty() || !free.contains(middle)) {
            std::fprintf(stderr, "race view hint at %.0f,%.0f, outside the free center %.0f,%.0f %.0fx%.0f\n",
                         middle.x(), middle.y(), free.x(), free.y(), free.width(), free.height());
            return 51;
        }
        std::puts("the empty race view's hint sits in the free part of the race view");
    }
    // Press the body of a floating panel while another is higher. The
    // observer must raise just that group without swallowing the control.
    {
        auto *model = qobject_cast<forevertas::app::DockLayoutModel *>(layout);
        auto *inputs = find("inputsPanel");
        auto *graphics = find("graphicsPanel");
        if (!model || !inputs || !graphics || !select(QStringLiteral("inputs")) ||
            !select(QStringLiteral("graphics"))) return 54;
        model->toggleFloating(model->groupOf(QStringLiteral("inputs")));
        model->toggleFloating(model->groupOf(QStringLiteral("graphics")));
        const QString inputsGroup = model->groupOf(QStringLiteral("inputs"));
        const QString graphicsGroup = model->groupOf(QStringLiteral("graphics"));
        model->placeFloating(inputsGroup, QRectF(150, 360, 280, 220));
        model->placeFloating(graphicsGroup, QRectF(350, 360, 280, 220));
        model->raise(graphicsGroup);
        auto *inputsFrame = qobject_cast<QQuickItem *>(inputs->property("frame").value<QObject *>());
        auto *graphicsFrame = qobject_cast<QQuickItem *>(graphics->property("frame").value<QObject *>());
        if (!inputsFrame || !graphicsFrame || inputsFrame->z() >= graphicsFrame->z()) return 55;

        QQmlComponent fixture(&engine);
        fixture.setData(R"(
            import QtQuick
            MouseArea {
                x: 8; y: 8; width: 40; height: 40; z: 1
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                property int clicks: 0
                onClicked: ++clicks
            }
        )", QUrl());
        const std::unique_ptr<QObject> child(fixture.create());
        auto *button = qobject_cast<QQuickItem *>(child.get());
        if (!button) return 56;
        button->setParentItem(inputs);
        const auto press = [&](Qt::MouseButton mouseButton, int expectedClicks) {
            model->raise(graphicsGroup);
            if (inputsFrame->z() >= graphicsFrame->z()) return false;
            const QPointF local = button->mapToScene(QPointF(20, 20));
            const QPointF global = w->mapToGlobal(local.toPoint());
            QMouseEvent down(QEvent::MouseButtonPress, local, global,
                             mouseButton, mouseButton, Qt::NoModifier);
            QCoreApplication::sendEvent(w, &down);
            QMouseEvent up(QEvent::MouseButtonRelease, local, global,
                           mouseButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(w, &up);
            return settle([&] { return inputsFrame->z() > graphicsFrame->z() &&
                                      button->property("clicks").toInt() == expectedClicks; }, 1000);
        };
        if (!press(Qt::LeftButton, 1) || !press(Qt::RightButton, 2)) {
            std::fprintf(stderr, "floating body press did not raise and deliver the click; clicks=%d\n",
                         button->property("clicks").toInt());
            return 57;
        }
        std::puts("floating body raises on left and right press without losing the click");
    }
    return hiddenAtStart && firstAnimation >= 0 ? 0 : 9;
}
