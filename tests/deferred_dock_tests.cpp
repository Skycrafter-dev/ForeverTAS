// Start with the normal layout, open the real Code and TAS Together pages via
// the dock, hide them and revisit. No map, search, login or session needed.
#include "app/remote/remote_search.h"
#include "app/together_link.h"
#include "test_tabs.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/race_timeline_item.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QJSValue>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <cstdio>

int main(int argc, char **argv) {
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("DeferredDockTests"));
    QStandardPaths::setTestModeEnabled(true);
    forevertas::tests::TestTabs tabs;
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
        if (preferences && !dialog->setProperty("section", 2)) return 17;
        const auto before = clock.elapsed();
        if (!QMetaObject::invokeMethod(dialog, "open") ||
            !settle([&]{return dialog->property("visible").toBool() && find(pair.second);}, 2000)) return 18;
        QPointer<QQuickItem> page(find(pair.second));
        std::printf("opened %s show_ms=%lld\n", pair.first, static_cast<long long>(clock.elapsed()-before));
        if (preferences && page->property("currentIndex").toInt() != 2) return 19;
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
        !settle([&]{return inputMenu->property("visible").toBool() && inputMenu->property("count").toInt()==4;}, 2000)) return 26;
    auto *header = inputMenu->findChild<QObject *>(QStringLiteral("panelHeaderMenuItem"));
    const auto hiddenHeaders = [&]{return layout->property("hiddenHeaders").toStringList();};
    const auto initialHeaders = hiddenHeaders();
    if (!header || !QMetaObject::invokeMethod(header, "triggered") ||
        !settle([&]{return hiddenHeaders().contains(QStringLiteral("inputs")) != initialHeaders.contains(QStringLiteral("inputs"));}, 1000)) return 27;
    if (!QMetaObject::invokeMethod(header, "triggered") ||
        !settle([&]{return hiddenHeaders() == initialHeaders;}, 1000) ||
        helpMenu->property("count").toInt() != 0) return 28;
    if (!QMetaObject::invokeMethod(inputMenu, "close") ||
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
    return hiddenAtStart && firstAnimation >= 0 ? 0 : 9;
}
