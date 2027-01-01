// What is typed or picked in the window goes to the tab, trigger, row or
// saved script it was meant for: tabs switched, moved or closed meanwhile,
// lists refreshed under an open menu, bindings kept after a first edit.
// With PACKS REPLAY, also a switch to a tab that is searching. With "fields",
// instead: a number typed and entered stays, in every field.
#include "app/app_preferences.h"
#include "app/code_font.h"
#include "app/edit_history.h"
#include "app/manual_catalog.h"
#include "app/script_bank.h"
#include "app/search_controller.h"
#include "app/unit_display.h"
#include "history_fixture.h"
#include "test_tabs.h"
#include "viewer/race_timeline_item.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/whiteboard_model.h"

#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QElapsedTimer>
#include <QWheelEvent>
#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QJSValue>
#include <QKeyEvent>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTest>
#include <QThread>

#include <iostream>
#include <memory>

namespace {

using forevertas::app::SearchController;
using forevertas::app::TabManager;

int failures = 0;

void Settle(int milliseconds = 60) {
    QElapsedTimer timer;
    timer.start();
    do {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QThread::msleep(1);
    } while (timer.elapsed() < milliseconds);
}

template <typename Ready>
bool WaitFor(Ready ready, int milliseconds) {
    QElapsedTimer timer;
    timer.start();
    while (!ready()) {
        if (timer.elapsed() > milliseconds) return false;
        Settle(20);
    }
    return true;
}

bool Check(bool passed, const char *what) {
    std::cout << (passed ? "ok      " : "FAILED  ") << what << std::endl;
    if (!passed) ++failures;
    return passed;
}

QVariant Run(QObject *scope, const QString &source) {
    QQmlExpression expression(qmlContext(scope), scope, source);
    const QVariant value = expression.evaluate();
    if (expression.hasError()) {
        std::cerr << "script: " << expression.error().toString().toStdString() << '\n';
        ++failures;
    }
    return value.metaType() == QMetaType::fromType<QJSValue>() ? value.value<QJSValue>().toVariant() : value;
}

void Type(QQuickItem *item, const QString &text) {
    for (const QChar character : text) {
        QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(character));
        QCoreApplication::sendEvent(item, &press);
    }
}

void Press(QQuickItem *item, int code, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QKeyEvent press(QEvent::KeyPress, code, modifiers);
    QCoreApplication::sendEvent(item, &press);
}

// All of a field's text replaced by typing.
void Retype(QQuickItem *field, const QString &text) {
    field->forceActiveFocus();
    Settle(20);
    QMetaObject::invokeMethod(field, "selectAll");
    Type(field, text);
}

QString Base(SearchController *search) { return search->property("baseInputScript").toString(); }

struct Fixture {
    QQmlApplicationEngine &engine;
    QQuickWindow *window;
    TabManager &tabs;

    template <typename T = QQuickItem>
    T *find(const char *name) const { return window->findChild<T *>(QString::fromLatin1(name)); }
    SearchController *search(int tab) const { return tabs.tabAt(tab)->controller(); }
    void openPanel(const char *id) const {
        Run(window, QStringLiteral("dockSpace.setOpen('%1', true); dockSpace.selectShownPanel('%1')")
                            .arg(QLatin1String(id)));
        Settle(80);
    }
};

// Tabs 0 and 1, idle, the first shown.
void TestBaseDrafts(const Fixture &f) {
    f.openPanel("base");
    auto *const editor = f.find("baseInputScriptTextArea");
    if (!Check(editor != nullptr, "the Base editor is there")) return;
    f.search(0)->setProperty("baseInputScript", QStringLiteral("0.00 press up\n"));
    f.search(1)->setProperty("baseInputScript", QStringLiteral("1.00 press left\n"));
    Settle();
    editor->forceActiveFocus();
    Press(editor, Qt::Key_Home, Qt::ControlModifier);
    Type(editor, QStringLiteral("9"));
    f.tabs.setCurrentIndex(1);
    Settle();
    Check(Base(f.search(0)) == QStringLiteral("90.00 press up\n"), "a typed base is stored in the tab it was typed in");
    Check(Base(f.search(1)) == QStringLiteral("1.00 press left\n"), "the tab shown next keeps its base");
    Check(editor->property("text").toString() == QStringLiteral("1.00 press left\n"), "the editor shows the new tab's base");
    editor->setFocus(false);
    Settle();
    Check(Base(f.search(1)) == QStringLiteral("1.00 press left\n"), "leaving the editor changes nothing not typed");

    editor->forceActiveFocus();
    Press(editor, Qt::Key_Home, Qt::ControlModifier);
    Type(editor, QStringLiteral("8"));
    const int made = f.tabs.newTab();
    Settle();
    Check(Base(f.search(1)) == QStringLiteral("81.00 press left\n"), "a typed base is stored before a new tab opens");
    f.tabs.closeTab(made);
    f.tabs.setCurrentIndex(0);
    Settle();

    // Ctrl+Z with nothing typed: the base's earlier version
    f.search(0)->setProperty("baseInputScript", QStringLiteral("0.10 press up\n"));
    f.search(0)->setProperty("baseInputScript", QStringLiteral("0.20 press up\n"));
    Settle();
    editor->forceActiveFocus();
    Settle(20);
    Run(f.window, QStringLiteral("undoEdit()"));
    Settle();
    Check(editor->property("text").toString() == QStringLiteral("0.10 press up\n"), "the Base box shows the base undone");
    editor->setFocus(false);
    Settle();
    Check(Base(f.search(0)) == QStringLiteral("0.10 press up\n"), "leaving the box does not bring the undone base back");
}

void TestUndoAcrossTabs(const Fixture &f) {
    auto *const history = f.find<forevertas::app::EditHistory>("editHistory");
    if (!Check(history != nullptr, "the window has its undo history")) return;
    Settle(300);
    f.search(0)->setProperty("simulationHorizonMs", QStringLiteral("7000"));
    Settle(300);
    f.search(0)->setProperty("simulationHorizonMs", QStringLiteral("7100"));
    Settle(300);
    f.tabs.setCurrentIndex(1);
    Settle(300);
    f.tabs.setCurrentIndex(0);
    Settle(300);
    Check(history->canUndo(), "Undo is still there after visiting another tab");
    history->undo();
    Check(f.search(0)->property("simulationHorizonMs").toString() == QStringLiteral("7000"), "Undo takes the tab's own edit back");
}

void TestNumberDrafts(const Fixture &f) {
    f.openPanel("search");
    f.search(0)->setProperty("simulationHorizonMs", QStringLiteral("5000"));
    f.search(1)->setProperty("simulationHorizonMs", QStringLiteral("6000"));
    Settle();
    auto *const field = f.find("simulationHorizonField");
    if (!Check(field != nullptr && field->isVisible(), "the Search end field shows")) return;
    Retype(field, QStringLiteral("4000 ms"));
    Check(field->hasActiveFocus(), "the number field is typed in");
    f.tabs.setCurrentIndex(1);
    Settle();
    Check(f.search(0)->property("simulationHorizonMs").toString() == QStringLiteral("4000"), "a typed number is stored in the tab it was typed in");
    Check(f.search(1)->property("simulationHorizonMs").toString() == QStringLiteral("6000"), "the tab shown next keeps its number");
    field->setFocus(false);
    f.tabs.setCurrentIndex(0);
    Settle();
    Check(f.search(1)->property("simulationHorizonMs").toString() == QStringLiteral("6000"), "and still does once the field is left");

    // the Gates box, in both tabs
    f.openPanel("target");
    for (int tab : {0, 1}) f.search(tab)->setEvaluationTargetId(QStringLiteral("gate-entry"));
    const QString first = QStringLiteral("x=1,y=2,z=3,dir=0,hw=8"), second = QStringLiteral("x=4,y=5,z=6,dir=0,hw=8");
    f.search(0)->setEvaluationTargetSetting(QStringLiteral("gates"), first);
    f.search(1)->setEvaluationTargetSetting(QStringLiteral("gates"), second);
    Settle(150);
    auto *const gates = f.find("gateEntryTextArea");
    if (!Check(gates != nullptr, "the Gates box shows")) return;
    gates->forceActiveFocus();
    Settle(20);
    f.tabs.setCurrentIndex(1);
    Settle();
    gates->setFocus(false);
    Settle(500);
    const auto stored = [&](int tab) { return f.search(tab)->evaluationTargetSettings().value(QStringLiteral("gates")).toString(); };
    Check(stored(0) == first && stored(1) == second, "each tab keeps its own gates");
    f.tabs.setCurrentIndex(0);
    Settle();
}

void TestTabMenus(const Fixture &f) {
    auto *const menu = f.window->findChild<QObject *>(QStringLiteral("tabMenu"));
    auto *const dialog = f.window->findChild<QObject *>(QStringLiteral("closeTabDialog"));
    if (!Check(menu != nullptr && dialog != nullptr, "the tab menu and the close question are there")) return;
    const auto open = [&] {
        QMetaObject::invokeMethod(menu, "popupFor", Q_ARG(QVariant, 0));
        Settle();
    };
    open();
    QMetaObject::invokeMethod(menu, "close");
    f.tabs.moveTab(0, 1);
    Settle();
    open();
    auto *const clicked = f.tabs.tabAt(0);
    Check(menu->property("session").value<QObject *>() == clicked, "a second right click on the same place is for the tab there now");
    f.tabs.moveTab(0, 1);
    Settle();
    QVariant index;
    QMetaObject::invokeMethod(menu, "tabIndex", Q_RETURN_ARG(QVariant, index));
    Check(index.toInt() == 1, "a tab moved under its open menu is still the menu's");
    QMetaObject::invokeMethod(menu, "close");

    f.tabs.renameTab(0, QStringLiteral("One"));
    f.tabs.renameTab(1, QStringLiteral("Two"));
    dialog->setProperty("session", QVariant::fromValue(static_cast<QObject *>(f.tabs.tabAt(0))));
    f.tabs.moveTab(0, 1);
    Settle();
    Check(dialog->property("title").toString().contains(QStringLiteral("One")), "the close question names its tab after a move");
    const int before = f.tabs.count();
    f.tabs.newTab();
    QMetaObject::invokeMethod(dialog, "accepted");
    Settle();
    Check(f.tabs.count() == before && f.tabs.tabAt(0)->name() == QStringLiteral("Two") &&
                  f.tabs.tabAt(1)->name() != QStringLiteral("One"), "and closes that one");
    f.tabs.setCurrentIndex(0);
    Settle();
}

void TestTriggers(const Fixture &f) {
    f.openPanel("triggers");
    SearchController *const search = f.search(f.tabs.currentIndex());
    search->setEvaluationTargetId(QStringLiteral("velocity"));
    auto *const boxes = search->cuboidTargets();
    const int used = boxes->selectedIndex();
    const QVariantMap usedBox = boxes->selectedTarget();
    const int first = search->addTrigger(QStringLiteral("box"), QVector3D(10, 20, 30));
    const int second = search->addTrigger(QStringLiteral("box"), QVector3D(40, 50, 60));
    Settle(250);
    auto *const editor = f.find("triggerShapeEditor");
    auto *const center = editor ? editor->findChild<QObject *>(QStringLiteral("cuboidCenterSettings")) : nullptr;
    auto *const size = editor ? editor->findChild<QObject *>(QStringLiteral("cuboidSizeSettings")) : nullptr;
    auto *const name = editor ? editor->findChild<QQuickItem *>(QStringLiteral("shapeTargetNameField")) : nullptr;
    if (!Check(center != nullptr && size != nullptr && name != nullptr && name->isVisible(), "the box editor shows")) return;
    Run(center, QStringLiteral("updateSetting('centerX', '41')"));
    Run(size, QStringLiteral("updateSetting('sizeY', '7')"));
    const auto number = [](const QVariantMap &box, const char *key) { return box.value(QLatin1String(key)).toDouble(); };
    Check(number(boxes->editedTarget(), "centerX") == 41.0 && number(boxes->editedTarget(), "sizeY") == 7.0, "the box edited moves and grows");
    Check(boxes->selectedIndex() == used && number(boxes->selectedTarget(), "centerX") == number(usedBox, "centerX") &&
                  number(boxes->selectedTarget(), "sizeY") == number(usedBox, "sizeY"), "the target's box stays");

    // its name, then another box's
    const QString firstName = boxes->targets().at(first).toMap().value(QStringLiteral("name")).toString();
    Retype(name, QStringLiteral("Gate"));
    Press(name, Qt::Key_Return);
    Settle();
    Check(boxes->editedTarget().value(QStringLiteral("name")).toString() == QStringLiteral("Gate"), "the box takes the typed name");
    search->editTrigger(QStringLiteral("box"), first);
    Settle();
    Check(name->property("text").toString() == firstName, "the name field follows the box edited");
    name->setFocus(false);
    Settle();
    Check(boxes->targets().at(first).toMap().value(QStringLiteral("name")).toString() == firstName, "leaving the field renames nothing");

    // a number typed, then another row clicked
    const auto fields = center->findChildren<QQuickItem *>();
    QQuickItem *x = nullptr;
    for (QQuickItem *item : fields)
        if (!x && item->property("scrubbable").toBool()) x = item;
    auto *const panel = f.window->findChild<QObject *>(QStringLiteral("triggersScroll"));
    if (Check(x != nullptr && panel != nullptr, "the box's first number field is there")) {
        Retype(x, QStringLiteral("12"));
        Run(panel, QStringLiteral("root.leaveField(); root.controller.editTrigger('box', %1)").arg(second));
        Settle();
        x->setFocus(false);
        Settle();
        Check(number(boxes->targets().at(first).toMap(), "centerX") == 12.0 &&
                      number(boxes->targets().at(second).toMap(), "centerX") == 41.0, "a typed number stays with the box it was typed for");
    }

    // an outline drawn whatever the target
    auto *const shapes = search->customVolumeTargets();
    const int shape = search->addTrigger(QStringLiteral("shape"), QVector3D(1, 2, 3));
    const int other = search->addTrigger(QStringLiteral("shape"), QVector3D(5, 6, 7));
    const auto outline = [&](int at) { return shapes->targets().at(at).toMap().value(QStringLiteral("polygon")).toString(); };
    const QString before = outline(other), untouched = outline(shape);
    search->beginCustomVolumeDrawing();
    Check(search->customVolumeDrawing(), "a shape is drawn with another kind of target");
    shapes->addVertexWorld(5, 6, 7);
    // (the drawn shape stays the edited one until its outline is finished or cancelled)
    search->editTrigger(QStringLiteral("shape"), shape);
    search->editTrigger(QStringLiteral("box"), first);
    Check(search->customVolumeDrawing() && shapes->editedIndex() == other && outline(shape) == untouched,
          "editing another trigger leaves the outline being drawn with its shape");
    search->cancelCustomVolumeDrawing();
    Check(!search->customVolumeDrawing() && outline(other) == before && outline(shape) == untouched,
          "a cancelled outline gives the shape its outline back");
}

// The items shown, rows of lists too (they are not the window's QObject children).
QList<QQuickItem *> ItemsShown(QQuickItem *root) {
    QList<QQuickItem *> out;
    for (QQuickItem *const item : root->childItems())
        if (item->isVisible()) out << item << ItemsShown(item);
    return out;
}

// Every number field shown now: a number typed and entered is the one shown and stored, at once, a moment later
// and after the field is left. (Reported: a typed time went back to the old one on Enter, "with most boxes".)
void EnterEveryField(const Fixture &f, const QString &where, int &tried) {
    static const QRegularExpression first(QStringLiteral("-?[0-9]+(?:[.][0-9]+)?(?!.*[0-9])"));
    // a function of the field itself
    const auto call = [](QQuickItem *field, const char *function, const QString &text) {
        QVariant result;
        if (text.isNull()) QMetaObject::invokeMethod(field, function, Q_RETURN_ARG(QVariant, result));
        else QMetaObject::invokeMethod(field, function, Q_RETURN_ARG(QVariant, result), Q_ARG(QVariant, QVariant(text)));
        return result;
    };
    const auto fields = [&] {
        QList<QPointer<QQuickItem>> shown;
        for (QQuickItem *const item : ItemsShown(f.window->contentItem()))
            if (item->property("scrubLabel").isValid() && item->property("syncedText").isValid() && item->isVisible() && item->isEnabled()) shown.append(item);
        return shown;
    };
    for (QQuickItem *const item : ItemsShown(f.window->contentItem()))
        if (QByteArray(item->metaObject()->className()).startsWith("MoreFold")) item->setProperty("open", true);
    Settle(60);
    const auto all = fields();
    for (const QPointer<QQuickItem> &field : all) {
        if (!field || !field->isVisible() || !field->isEnabled()) continue;
        field->forceActiveFocus();
        Settle(10);
        if (!field) continue;
        const QString before = field->property("text").toString();
        const QRegularExpressionMatch match = first.match(before);
        if (!match.hasMatch()) continue;
        // one up, or one down at the top of the range
        const double number = match.captured().toDouble();
        QString typed;
        for (const double step : {1.0, -1.0, 0.1, -0.1}) {
            const QString text = QString(before).replace(match.capturedStart(), match.capturedLength(),
                                                         QString::number(number + step, 'f', match.captured().contains(u'.') ? 2 : step == 1.0 || step == -1.0 ? 0 : 1));
            const QVariant kept = call(field, "committedText", text);
            if (kept.toString().isEmpty() || kept.toString() == before) continue;
            typed = text;
            break;
        }
        if (typed.isEmpty()) continue;
        const QString expected = call(field, "committedText", typed).toString();
        const QString name = field->objectName();
        QMetaObject::invokeMethod(field, "selectAll");
        Type(field, typed);
        Press(field, Qt::Key_Return);
        ++tried;
        std::cout << where.toStdString() << ": " << name.toStdString() << ' ' << before.toStdString() << " -> " << typed.toStdString() << std::endl;
        const auto shows = [&](const char *when) {
            if (!field) {
                std::cout << "FAILED  " << where.toStdString() << ": " << name.toStdString() << " is gone " << when << std::endl;
                ++failures;
                return false;
            }
            const QString now = call(field, "displayValue", {}).toString();
            if (now == expected) return true;
            std::cout << "FAILED  " << where.toStdString() << ": " << name.toStdString() << ", " << before.toStdString() << " -> "
                      << typed.toStdString() << ", shows " << now.toStdString() << ' ' << when << std::endl;
            ++failures;
            return false;
        };
        if (!shows("on Enter")) continue;
        Settle(40);
        if (!shows("a moment later")) continue;
        field->setFocus(false);
        Settle(20);
        if (!shows("once left")) continue;
        if (field->property("pendingText").toString().size() > 0) {
            std::cout << "FAILED  " << where.toStdString() << ": " << name.toStdString() << " is not stored" << std::endl;
            ++failures;
        }
    }
}

void TestEveryNumberField(const Fixture &f) {
    SearchController *const search = f.search(f.tabs.currentIndex());
    const auto ids = [&](const char *options) {
        QStringList out;
        for (const QVariant &option : search->property(options).toList()) out.append(option.toMap().value(QStringLiteral("id")).toString());
        return out;
    };
    int tried = 0;
    f.openPanel("target");
    for (const QString &id : ids("evaluationTargetOptions")) {
        search->setEvaluationTargetId(id);
        Settle(120);
        EnterEveryField(f, QStringLiteral("target ") + id, tried);
    }
    f.openPanel("search");
    for (const QString &id : ids("searchAlgorithmOptions")) {
        search->setSearchAlgorithmId(id);
        Settle(120);
        EnterEveryField(f, QStringLiteral("search ") + id, tried);
    }
    f.openPanel("passes");
    for (const QString &id : ids("modifierOptions")) {
        while (!search->modifierPasses().isEmpty()) search->removeModifierPass(0);
        Settle(50);
        auto *const composition = f.find("modifierComposition");
        if (!Check(composition != nullptr, "the passes panel is there")) return;
        QMetaObject::invokeMethod(composition, "addPass", Q_ARG(QVariant, id));
        const QVariantMap settings = search->modifierPasses().value(0).toMap().value(QStringLiteral("settings")).toMap();
        for (const QString &key : settings.keys())
            if (key.endsWith(QStringLiteral("Enabled"))) search->setModifierPassSetting(0, key, QStringLiteral("true"));
        for (const QString &mode : settings.contains(QStringLiteral("steerMode"))
                                       ? QStringList{QStringLiteral("offset"), QStringLiteral("absolute")} : QStringList{QString()}) {
            if (!mode.isEmpty()) search->setModifierPassSetting(0, QStringLiteral("steerMode"), mode);
            Settle(200);
            const int before = tried;
            EnterEveryField(f, QStringLiteral("pass ") + id + u' ' + mode, tried);
            Check(tried > before + 1, "the pass's own fields are typed in");
        }
    }
    std::cout << tried << " fields typed in" << std::endl;
    Check(tried > 60, "the target, search and pass fields were found");
}

// Up or Down, an edit, then Up or Down again: the column is the caret's after the edit (Qt keeps the one before).
void CheckColumnAfterEdit(QQuickItem *editor, const QString &text, const char *what) {
    const auto column = [&] {
        const int cursor = editor->property("cursorPosition").toInt();
        return cursor == 0 ? 0 : cursor - static_cast<int>(editor->property("text").toString().lastIndexOf(u'\n', cursor - 1)) - 1;
    };
    editor->forceActiveFocus();
    for (const bool type : {true, false}) {
        editor->setProperty("text", text);
        Settle(30);
        editor->setProperty("cursorPosition", 6);
        Press(editor, Qt::Key_Down);
        const int moved = column();
        if (type) Type(editor, QStringLiteral("1"));
        else Press(editor, Qt::Key_Backspace);
        const int edited = column();
        Press(editor, Qt::Key_Down);
        if (!Check(moved == 6 && edited == (type ? 7 : 5) && column() == edited, what))
            std::cout << "        " << (type ? "typed" : "deleted") << ": column " << moved << ", then " << edited << ", down to " << column() << std::endl;
    }
}

// Passes shown and typed in are the tab's shown (reported: after switching tabs they stayed the first tab's).
void TestPassesAcrossTabs(const Fixture &f) {
    const auto start = [&](int tab) {
        return f.search(tab)->modifierPasses().value(0).toMap().value(QStringLiteral("settings")).toMap()
                .value(QStringLiteral("minTimeMs")).toString();
    };
    const auto shown = [&]() -> QQuickItem * {
        for (QQuickItem *const item : ItemsShown(f.find("passesScroll")))
            if (item->objectName() == QStringLiteral("minimumTimeField")) return item;
        return nullptr;
    };
    f.openPanel("passes");
    f.search(0)->setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("1000"));
    f.search(1)->setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("2000"));
    for (const int tab : {1, 0, 1}) {
        f.tabs.setCurrentIndex(tab);
        Settle(150);
        QQuickItem *const field = shown();
        if (!Check(field != nullptr, "the pass's window shows")) return;
        const QString text = field->property("text").toString();
        if (!Check(text.startsWith(tab == 0 ? u'1' : u'2'), "a pass's window is the shown tab's"))
            std::cout << "        tab " << tab << " shows " << text.toStdString() << std::endl;
    }
    Retype(shown(), QStringLiteral("2500 ms"));
    Press(shown(), Qt::Key_Return);
    Settle();
    Check(start(1) == QStringLiteral("2500") && start(0) == QStringLiteral("1000"), "a pass's time goes to the tab it is typed in");
    f.tabs.setCurrentIndex(0);
    Settle();
}

// The clock of a pass's window takes the shown tab's time (reported: the first tab's). Tab 1's race view is loaded.
void TestPassClock(const Fixture &f) {
    f.openPanel("passes");
    f.tabs.setCurrentIndex(0);
    Settle(100);
    f.tabs.setCurrentIndex(1);
    f.tabs.current()->viewer()->setTimeMs(700);
    Settle(200);
    QQuickItem *clock = nullptr;
    for (QQuickItem *const item : ItemsShown(f.find("passesScroll")))
        if (item->objectName() == QStringLiteral("minimumTimeFieldNow")) clock = item;
    if (!Check(clock != nullptr && clock->isEnabled(), "the pass's clock can be pressed")) return;
    QMetaObject::invokeMethod(clock, "clicked");
    Settle();
    const auto start = [&](int tab) {
        return f.search(tab)->modifierPasses().value(0).toMap().value(QStringLiteral("settings")).toMap()
                .value(QStringLiteral("minTimeMs")).toString();
    };
    Check(start(1) == QStringLiteral("700") && start(0) != QStringLiteral("700"), "the clock sets the shown tab's time in the shown tab");
    f.tabs.setCurrentIndex(0);
    Settle();
}

// Restarts saved meanwhile leave the rows in view where they are (reported: the list jumped to its top).
void TestHistoryKeepsItsPlace(const Fixture &f) {
    using namespace forevertas;
    tests::FixtureSession session;
    session.mapKey = QStringLiteral("window-edits-scroll");
    app::TasLibrary::NewTas values;
    values.mapKey = session.mapKey;
    values.mapName = QStringLiteral("Map");
    values.name = QStringLiteral("Scroll");
    values.baseScript = QStringLiteral("0.00 press up\n");
    app::Tas *const tas = f.tabs.library().create(values);
    f.tabs.openTas(tas->id(), true);
    session.tasId = tas->id();
    session.tasName = values.name;
    for (int i = 0; i < 80; ++i)
        session.restarts.push_back({i, 100.0 + i, 90.0, 1, 1000, 10000, QStringLiteral("0.00 press up\n"), (100 - i) * 1000});
    const QString directory = tests::WriteSession(session);
    f.openPanel("history");
    auto *const history = f.tabs.history();
    history->reload();
    if (!Check(WaitFor([&] { return Run(f.window, QStringLiteral("tabs.history.searches.count")).toInt() == 1; }, 8000), "the long search is read")) return;
    history->setProperty("search", Run(f.window, QStringLiteral("tabs.history.searches.get(0).key")));
    if (!Check(WaitFor([&] { return Run(f.window, QStringLiteral("tabs.history.count")).toInt() == 80; }, 8000), "its 80 restarts show")) return;
    auto *const table = f.find("historyTable");
    if (!Check(table != nullptr && table->isVisible(), "the restarts' list shows")) return;
    const auto top = [&] {
        int row = -1;
        QMetaObject::invokeMethod(table, "indexAt", Q_RETURN_ARG(int, row), Q_ARG(double, 5.0),
                                  Q_ARG(double, table->property("contentY").toDouble() + 3.0));
        return history->get(row).value(QStringLiteral("key")).toString();
    };
    for (const char *const sort : {"when", "result"}) {
        for (const bool ascending : {false, true}) {
            history->setSortOrder(QString::fromLatin1(sort), ascending);
            Settle(100);
            QMetaObject::invokeMethod(table, "positionViewAtIndex", Q_ARG(int, 40), Q_ARG(int, 0));
            Settle(100);
            const QString before = top();
            // another restart, the best and the latest
            const int next = static_cast<int>(session.restarts.size());
            session.restarts.push_back({next, 100.0 + next, 90.0, 1, 1000, 10000, QStringLiteral("0.00 press up\n"), 0});
            tests::FixtureSession one = session;
            one.mapKey = QStringLiteral("window-edits-spare");
            one.restarts = {session.restarts.back()};
            const QString spare = tests::WriteSession(one);
            for (const QFileInfo &file : QDir(spare).entryInfoList({QStringLiteral("restart-*")}, QDir::Files))
                QFile::copy(file.filePath(), directory + u'/' + file.fileName());
            history->reload();
            if (!Check(WaitFor([&] { return Run(f.window, QStringLiteral("tabs.history.count")).toInt() == next + 1; }, 8000), "another restart is there")) return;
            Settle(100);
            if (!Check(!before.isEmpty() && top() == before, "the rows in view stay when a restart comes"))
                std::cout << "        by " << sort << (ascending ? " up" : " down") << ": row " << history->indexOfKey(before) << " was at the top, now "
                          << history->indexOfKey(top()) << std::endl;
        }
    }
    // a result that changes moves its row alone; at the top, the top stays in view
    history->setSortOrder(QStringLiteral("result"), false);
    for (const int row : {40, 0}) {
        Settle(100);
        QMetaObject::invokeMethod(table, "positionViewAtIndex", Q_ARG(int, row), Q_ARG(int, 0));
        Settle(100);
        const QString before = top();
        const double y = table->property("contentY").toDouble() - table->property("originY").toDouble();
        QFile file(directory + (row == 40 ? QStringLiteral("/restart-000005.json") : QStringLiteral("/restart-000006.json")));
        if (!Check(file.open(QIODevice::ReadWrite), "a restart's record opens")) return;
        QJsonObject record = QJsonDocument::fromJson(file.readAll()).object();
        record[QStringLiteral("score")] = 900.0 - row;
        record[QStringLiteral("metrics")] = QJsonArray{900.0 - row, 12340.0};
        file.resize(0);
        file.seek(0);
        file.write(QJsonDocument(record).toJson());
        file.close();
        history->reload();
        Check(WaitFor([&] { return history->get(0).value(QStringLiteral("restart")).toInt() == (row == 40 ? 5 : 6); }, 8000), "its better result puts it first");
        Settle(100);
        if (row == 40) Check(top() == before, "and the rows in view stay");
        else if (!Check(y == 0 && table->property("contentY").toDouble() == table->property("originY").toDouble(), "and the top of the list stays in view"))
            std::cout << "        " << table->property("contentY").toDouble() << " origin " << table->property("originY").toDouble() << std::endl;
    }
    f.tabs.closeTab(f.tabs.currentIndex());
    f.tabs.setCurrentIndex(0);
    Settle();
}

// The telemetry's editor stays where it is whatever its text, its error or its preview (reported: it jumped under the mouse).
void TestTelemetryEditorStays(const Fixture &f) {
    auto *const dialog = f.window->findChild<QObject *>(QStringLiteral("telemetryEditorDialog"));
    if (!Check(dialog != nullptr, "the telemetry editor is there")) return;
    f.tabs.setCurrentIndex(1);
    Settle(100);
    QMetaObject::invokeMethod(dialog, "open");
    Settle(400);
    auto *const editor = f.window->findChild<QQuickItem *>(QStringLiteral("telemetryScriptEditor"));
    if (!Check(editor != nullptr && editor->isVisible(), "it opens")) return;
    const QPointF place = editor->parentItem()->parentItem()->mapToScene({0, 0});
    QString lines;
    for (int i = 0; i < 12; ++i) lines += QStringLiteral("speed {kmh(car.speed):1}\n");
    for (const QString &text : {QStringLiteral("x"), lines, QStringLiteral("{kmh(car.speed"), QStringLiteral("{nothing.known} ").repeated(20)}) {
        editor->setProperty("text", text);
        Settle(80);
        for (const int end : {1, static_cast<int>(text.size())}) {
            QMetaObject::invokeMethod(editor, "select", Q_ARG(int, 0), Q_ARG(int, end));
            Settle(40);
            Check(editor->parentItem()->parentItem()->mapToScene({0, 0}) == place, "the telemetry editor stays in its place");
            Check(editor->property("selectedText").toString().size() == end, "and keeps the selection");
        }
    }
    CheckColumnAfterEdit(editor, QStringLiteral("speed {car.speed}\n").repeated(3), "Telemetry: Down keeps the column after Down and an edit");
    QMetaObject::invokeMethod(dialog, "reject");
    f.tabs.setCurrentIndex(0);
    Settle(300);
}

// Up and Down keep the column, just after typing or deleting too (reported: they landed a letter off), and the
// conditions editor stays where it is whatever is typed in it.
void TestConditionsCursor(const Fixture &f) {
    f.tabs.setCurrentIndex(0);
    f.openPanel("conditions");
    Settle(150);
    QQuickItem *editor = nullptr;
    for (QQuickItem *const item : ItemsShown(f.window->contentItem()))
        if (item->objectName() == QStringLiteral("conditionScriptTextArea")) editor = item;
    if (!Check(editor != nullptr, "the conditions editor shows")) return;
    editor->forceActiveFocus();
    // the same column is the same place only where every letter is as wide
    const QFont code = editor->property("font").value<QFont>();
    const QFontMetricsF widths(code);
    const QStringList fonts = QFontDatabase::families();
    std::cout << "        the conditions' font: " << code.family().toStdString() << ", instead: "
              << QFont::substitutes(code.family()).join(QStringLiteral(", ")).toStdString() << "; it came out as "
              << QFontInfo(code).family().toStdString() << ", i " << widths.horizontalAdvance(u'i') << " and m " << widths.horizontalAdvance(u'm')
              << " wide\n        of " << fonts.size() << " fonts, Consolas "
              << (fonts.contains(QStringLiteral("Consolas")) ? "there" : "missing") << ", Courier New "
              << (fonts.contains(QStringLiteral("Courier New")) ? "there" : "missing") << ", QT_QPA_FONTDIR '"
              << qEnvironmentVariable("QT_QPA_FONTDIR").toStdString() << "'" << std::endl;
    Check(widths.horizontalAdvance(u'i') == widths.horizontalAdvance(u'm'), "the conditions are in a font with letters of one width");
    const QString line = QStringLiteral("car.wheel.fl.x > 1111\n"), other = QStringLiteral("kmh(car.speed) > 88.5\n");
    const auto column = [&] {
        const QString text = editor->property("text").toString();
        const int cursor = editor->property("cursorPosition").toInt();
        return std::pair{static_cast<int>(text.left(cursor).count(u'\n')), cursor - (cursor == 0 ? 0 : static_cast<int>(text.lastIndexOf(u'\n', cursor - 1)) + 1)};
    };
    CheckColumnAfterEdit(editor, line + line + line, "Conditions: Down keeps the column after Down and an edit");
    const QPointF place = editor->mapToScene({0, 0});
    const auto keepsColumn = [&](const QString &around, const QString &edited, const QString &letter, const char *what) {
        for (const bool type : {true, false}) {
            for (const int at : {1, 4, 9, 14}) {
                for (const int key : {Qt::Key_Down, Qt::Key_Up}) {
                    editor->setProperty("text", around + edited + around);
                    Settle(20);
                    editor->setProperty("cursorPosition", static_cast<int>(around.size()) + at);
                    if (type) Type(editor, letter);
                    else Press(editor, Qt::Key_Backspace);
                    const auto before = column();
                    Press(editor, key);
                    const auto after = column();
                    if (!Check(before.second == at + (type ? 1 : -1) && after.first == before.first + (key == Qt::Key_Down ? 1 : -1) && after.second == before.second,
                               what))
                        std::cout << "        " << (type ? "typed" : "deleted") << " at " << at << ": line " << before.first << " column " << before.second
                                  << " -> line " << after.first << " column " << after.second << std::endl;
                }
            }
        }
    };
    keepsColumn(line, other, QStringLiteral("i"), "Up and Down keep the column after an edit");
    // digits are of one width in nearly every font: these hold whatever font there is
    keepsColumn(QStringLiteral("123456789012345678901\n"), QStringLiteral("987654321098765432109\n"), QStringLiteral("5"),
                "Up and Down keep the column after an edit, digits alone");
    QMetaObject::invokeMethod(editor, "select", Q_ARG(int, 2), Q_ARG(int, 30));
    Settle(600);
    Check(editor->mapToScene({0, 0}) == place && editor->property("selectedText").toString().size() == 28,
          "the conditions editor stays in its place and keeps the selection");
    editor->setProperty("text", QString());
    Settle(300);
    // the custom target's script
    f.search(0)->setEvaluationTargetId(QStringLiteral("scripted-target"));
    f.openPanel("target");
    Settle(150);
    QQuickItem *script = nullptr;
    for (QQuickItem *const item : ItemsShown(f.window->contentItem()))
        if (item->objectName() == QStringLiteral("scriptedTargetTextArea")) script = item;
    if (Check(script != nullptr, "the custom target's editor shows"))
        CheckColumnAfterEdit(script, line + line + line, "Custom target: Down keeps the column after Down and an edit");
    // the Base box, an editor of its own: its column is where the next letter goes
    f.openPanel("base");
    auto *const base = f.find("baseInputScriptTextArea");
    f.search(0)->setBaseInputScript(QStringLiteral("1.00 press up\n").repeated(3));
    Settle(100);
    base->forceActiveFocus();
    Press(base, Qt::Key_Home, Qt::ControlModifier);
    for (int i = 0; i < 6; ++i) Press(base, Qt::Key_Right);
    Press(base, Qt::Key_Down);
    Type(base, QStringLiteral("1"));
    Press(base, Qt::Key_Down);
    Type(base, QStringLiteral("2"));
    Check(base->property("text").toString() == QStringLiteral("1.00 press up\n1.00 p1ress up\n1.00 pr2ess up\n"),
          "Base: Down keeps the column after Down and an edit");
}

// A menu answers the mouse at once, and the window draws no more once it has (reported: the entry under the mouse lit up
// about 0.3 s late; each entry passed over had kept the whole window drawing for up to 2 s).
void TestMenuFollowsMouse(const Fixture &f) {
    auto *const menu = f.window->findChild<QObject *>(QStringLiteral("fileMenu"));
    if (!Check(menu != nullptr, "the File menu is there")) return;
    int frames = 0;
    const auto counter = QObject::connect(f.window, &QQuickWindow::afterFrameEnd, f.window, [&frames] { ++frames; }, Qt::DirectConnection);
    QTest::mouseMove(f.window, QPoint(700, 780));
    Settle(500);
    frames = 0;
    Settle(500);
    const int idle = frames;
    QMetaObject::invokeMethod(menu, "open");
    Settle(700);
    int late = 0, tried = 0, most = 0;
    for (const char *const name : {"newTabMenuItem", "openMapMenuItem", "packsFolderMenuItem", "newTabMenuItem"}) {
        auto *const item = f.window->findChild<QQuickItem *>(QString::fromLatin1(name));
        if (item == nullptr || !item->isVisible() || !item->isEnabled()) continue;
        ++tried;
        frames = 0;
        QElapsedTimer timer;
        timer.start();
        QTest::mouseMove(f.window, item->mapToScene({item->width() / 2, item->height() / 2}).toPoint());
        const bool lit = WaitFor([&] { return item->property("highlighted").toBool() || item->property("hovered").toBool(); }, 1000);
        const qint64 took = timer.elapsed();
        if (!lit || took > 100) ++late;
        Settle(1000);
        most = std::max(most, frames);
        std::cout << "        " << name << ": lit " << lit << " after " << took << " ms, " << frames << " frames in the next second (idle: " << idle << " in 0.5 s)" << std::endl;
    }
    Check(tried >= 3 && late == 0, "a menu's entry lights up as the mouse comes");
    Check(most <= 10, "and the window rests again");
    QObject::disconnect(counter);
    QMetaObject::invokeMethod(menu, "close");
    Settle(200);
}

// Each target's tile chosen, also twice: one tile shows as chosen, the target in use (reported: two at once).
void TestOneTargetChosen(const Fixture &f) {
    f.tabs.setCurrentIndex(0);
    f.openPanel("target");
    Settle(150);
    int wrong = 0, clicked = 0;
    for (int index = 0; index < 20; ++index) {
        for (int times = 0; times < 2; ++times) {
            QQuickItem *tile = nullptr;
            for (QQuickItem *const item : ItemsShown(f.window->contentItem()))
                if (item->objectName() == QStringLiteral("evaluationTargetIcon%1").arg(index)) tile = item;
            if (tile == nullptr || !tile->isEnabled()) break;
            QMetaObject::invokeMethod(tile, "click");
            ++clicked;
            Settle(40);
            QStringList chosen;
            bool checked = false;
            for (QQuickItem *const item : ItemsShown(f.window->contentItem())) {
                if (!item->objectName().startsWith(QStringLiteral("evaluationTargetIcon"))) continue;
                if (item->property("selected").toBool()) chosen.push_back(item->objectName());
                checked = checked || item->property("checked").toBool();
            }
            if (chosen != QStringList{QStringLiteral("evaluationTargetIcon%1").arg(index)} || checked) {
                ++wrong;
                std::cout << "        tile " << index << ": chosen " << chosen.join(u' ').toStdString() << std::endl;
            }
        }
    }
    Check(clicked >= 16 && wrong == 0, "one target shows as chosen, the one clicked");
}

void TestWindowDrag(const Fixture &f) {
    SearchController *const search = f.search(f.tabs.currentIndex());
    search->setEvaluationTargetId(QStringLiteral("velocity"));
    search->setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("1000"));
    search->setEvaluationTargetSetting(QStringLiteral("maxTimeMode"), QStringLiteral("horizon"));
    Settle();
    const auto drag = [&](const char *endpoint) {
        Run(f.window, QStringLiteral("evaluationOverlay.dragPreview = {kind: 'evaluation', index: -1, minimum: 1500, maximum: 3000};"
                                     "evaluationOverlay.commitDrag({kind: 'evaluation', index: -1, endpoint: '%1'})")
                              .arg(QLatin1String(endpoint)));
    };
    const auto setting = [&](const char *key) { return search->evaluationTargetSettings().value(QLatin1String(key)).toString(); };
    drag("minTimeMs");
    Check(setting("minTimeMs") == QStringLiteral("1500") && setting("maxTimeMode") == QStringLiteral("horizon"),
          "dragging a window's start keeps its end at the search end");
    drag("maxTimeMs");
    Check(setting("maxTimeMs") == QStringLiteral("3000") && setting("maxTimeMode") == QStringLiteral("fixed"),
          "dragging its end fixes it");
}

void TestWhiteboard(const Fixture &f) {
    // (one whiteboard for the window: a tab with no map loaded turns it off)
    auto *const board = f.tabs.tabAt(1)->viewer()->whiteboard();
    f.tabs.setCurrentIndex(1);
    board->setActive(true);
    Settle();
    const int before = board->count();
    Run(f.window, QStringLiteral("whiteboardOverlay.beginTextEntry(-1, 'Brake here', 0.4, 0.4)"));
    Settle();
    auto *const text = f.find("whiteboardTextEditor");
    Check(text != nullptr && text->isVisible(), "a note is typed");
    f.tabs.setCurrentIndex(0);
    Check(board->count() == before + 1, "a note typed is stored as its tab is left");
    f.tabs.setCurrentIndex(1);
    Settle();
    Check(board->count() == before + 1 && !text->isVisible(), "and is there once back");

    auto *const color = f.find("whiteboardCustomColor");
    if (Check(color != nullptr, "the whiteboard's colour field is there")) {
        const QColor kept = board->color();
        color->setProperty("text", QStringLiteral("#ff0000"));
        QMetaObject::invokeMethod(color, "accepted");
        Settle();
        Check(board->color() == QColor(255, 0, 0), "a typed colour is taken");
        board->setColor(QColor(0, 0, 255));
        Settle();
        Check(color->property("text").toString() == QStringLiteral("#0000ff"), "and the field follows the colour picked next");
        board->setColor(kept);
    }
    board->setActive(false);
    f.tabs.setCurrentIndex(0);
    Settle();
}

void TestFollowing(const Fixture &f) {
    f.tabs.setCurrentIndex(1);
    Settle();
    QQmlComponent component(&f.engine);
    component.setData("import QtQml\nQtObject { property string mapKey: ''; property string following: '';"
                      "property string followingName: ''; property var session: ({ name: '' }); property bool mapReady: false }", QUrl());
    std::unique_ptr<QObject> together(component.create());
    auto *const viewer = f.tabs.current()->viewer();
    f.window->setProperty("together", QVariant::fromValue(together.get()));
    const auto go = [&](int time) { return Run(f.window, QStringLiteral("goToPosition({tas: 'x', time: %1, camera: {}})").arg(time)).toBool(); };
    together->setProperty("mapKey", f.tabs.current()->tas()->mapKey());
    Check(go(500) && viewer->timeMs() == 500, "a position on the shown map is gone to");
    together->setProperty("mapKey", QStringLiteral("another map"));
    Check(!go(700) && viewer->timeMs() == 500, "one on another map is not, and the shown tab's time stays");
    f.window->setProperty("together", QVariant::fromValue(static_cast<QObject *>(nullptr)));
    f.tabs.setCurrentIndex(0);
    Settle();
}

void TestHistoryMenu(const Fixture &f) {
    using namespace forevertas;
    app::TasLibrary::NewTas values;
    values.mapKey = QStringLiteral("window-edits-map");
    values.mapName = QStringLiteral("Map");
    values.name = QStringLiteral("Run");
    values.baseScript = QStringLiteral("0.00 press up\n");
    app::Tas *const tas = f.tabs.library().create(values);
    f.tabs.openTas(tas->id(), true);
    tests::FixtureSession session;
    session.mapKey = values.mapKey;
    session.tasId = tas->id();
    session.tasName = values.name;
    session.restarts = {{0, 100.0, 90.0, 1, 1000, 10000, QStringLiteral("0.00 press up\n"), 3000},
                        {1, 300.0, 90.0, 1, 1000, 10000, QStringLiteral("0.00 press left\n"), 2000},
                        {2, 200.0, 90.0, 1, 1000, 10000, QStringLiteral("0.00 press right\n"), 1000}};
    tests::WriteSession(session);
    f.openPanel("history");
    auto *const history = f.tabs.history();
    history->reload();
    if (!Check(WaitFor([&] { return history->property("searches").value<QObject *>() &&
                                    Run(f.window, QStringLiteral("tabs.history.searches.count")).toInt() > 0; }, 8000),
               "the search's rows are read")) return;
    history->setProperty("search", Run(f.window, QStringLiteral("tabs.history.searches.get(0).key")));
    if (!Check(WaitFor([&] { return Run(f.window, QStringLiteral("tabs.history.count")).toInt() == 3; }, 8000), "three restarts show")) return;
    QObject *menu = nullptr;
    WaitFor([&] { return (menu = f.window->findChild<QObject *>(QStringLiteral("historyRowMenu"))) != nullptr; }, 5000);
    if (!Check(menu != nullptr, "the row menu is ready")) return;
    QMetaObject::invokeMethod(menu, "popupFor", Q_ARG(QVariant, 0));
    Settle();
    const QString key = history->get(0).value(QStringLiteral("key")).toString();
    // the rows in the other order, as a restart saved meanwhile moves them
    const bool ascending = Run(f.window, QStringLiteral("tabs.history.sortAscending")).toBool();
    history->setSortOrder(Run(f.window, QStringLiteral("tabs.history.sortKey")).toString(), !ascending);
    Settle(200);
    const int now = history->indexOfKey(key);
    QVariant row;
    QMetaObject::invokeMethod(menu, "rowIndex", Q_RETURN_ARG(QVariant, row));
    Check(now > 0 && row.toInt() == now, "the menu's row is found where it moved to");
    QMetaObject::invokeMethod(menu, "close");
    f.tabs.closeTab(f.tabs.currentIndex());
    f.tabs.setCurrentIndex(0);
    Settle();
}

std::unique_ptr<QObject> Small(QQmlApplicationEngine &engine, const char *source) {
    QQmlComponent component(&engine);
    component.setData(source, QUrl());
    std::unique_ptr<QObject> object(component.create());
    if (!object) {
        std::cerr << component.errorString().toStdString() << '\n';
        ++failures;
        return object;
    }
    if (auto *const window = qobject_cast<QQuickWindow *>(object.get())) window->requestActivate();
    Settle(100);
    return object;
}

void TestDropdowns(QQmlApplicationEngine &engine) {
    const auto object = Small(engine, R"QML(
import QtQuick
import QtQuick.Window
import ForeverTAS
Window {
    id: view
    width: 400; height: 400; visible: true
    property string stored: "a"
    property var entries: [{ name: "First", id: 1 }, { name: "Second", id: 2 }]
    property int entry: 0
    function pick(combo, index) { combo.popup.contentItem.itemAtIndex(index).clicked() }
    function openChoice() { choice.voiceControl.popup.open() }
    function openEntry() { list.popup.open() }
    function pickChoice(index) { pick(choice.voiceControl, index) }
    function pickEntry(index) { pick(list, index) }
    readonly property bool anyOpen: choice.voiceControl.popup.visible || list.popup.visible
    readonly property int choiceIndex: choice.voiceControl.currentIndex
    readonly property int listIndex: list.currentIndex
    SettingCombo {
        id: choice
        width: 300
        options: [{ label: "A", value: "a" }, { label: "B", value: "b" }, { label: "C", value: "c" }]
        value: view.stored
        // "c" is refused
        onSelected: value => { if (value !== "c") view.stored = value }
    }
    StyledComboBox {
        id: list
        y: 60; width: 300
        model: view.entries
        textRole: "name"
        valueRole: "id"
        selectedIndex: view.entry
        onActivated: index => {
            // as PoseTargetModel::selectTarget: the list first, then the choice
            view.entries = [{ name: "First", id: 1, selected: index === 0 }, { name: "Second", id: 2, selected: index === 1 }]
            view.entry = index
        }
    }
})QML");
    if (!object) return;
    const auto pick = [&](const char *what, int index) {
        Run(object.get(), QStringLiteral("open%1()").arg(QLatin1String(what)));
        Settle(200);
        Run(object.get(), QStringLiteral("pick%1(%2)").arg(QLatin1String(what)).arg(index));
        Settle(200);
        Check(!object->property("anyOpen").toBool(), "the list closes on a pick");
    };
    pick("Choice", 1);
    Check(object->property("stored").toString() == QStringLiteral("b") && object->property("choiceIndex").toInt() == 1, "a dropdown stores and shows the pick");
    object->setProperty("stored", QStringLiteral("a"));
    Settle();
    Check(object->property("choiceIndex").toInt() == 0, "and still follows its setting afterwards");
    pick("Choice", 2);
    Check(object->property("choiceIndex").toInt() == 0, "a refused pick is not shown");
    pick("Entry", 1);
    Check(object->property("listIndex").toInt() == 1, "a list replaced by the pick shows the picked one");
    object->setProperty("entries", QVariantList{QVariantMap{{"name", "First"}, {"id", 1}}, QVariantMap{{"name", "Renamed"}, {"id", 2}}});
    Settle();
    Check(object->property("listIndex").toInt() == 1, "and after a later change of the list");
}

void TestScriptInputs(QQmlApplicationEngine &engine) {
    const auto object = Small(engine, R"QML(
import QtQuick
import QtQuick.Window
import ForeverTAS
Window {
    id: view
    width: 400; height: 300; visible: true
    property string script: "let speed = 10\nlet limit = 20\nvalid = true\n"
    ScriptInputs {
        width: 380
        script: view.script
        inputs: [{ name: "speed", as: "slider", min: "0", max: "100", unit: "" },
                 { name: "limit", as: "field", min: "0", max: "100", unit: "" }]
        onScriptEdited: script => view.script = script
    }
})QML");
    if (!object) return;
    auto *const window = qobject_cast<QQuickWindow *>(object.get());
    const auto findItem = [](const auto &self, QQuickItem *root, const QString &name) -> QQuickItem * {
        if (root->objectName() == name) return root;
        for (QQuickItem *child : root->childItems())
            if (QQuickItem *const found = self(self, child, name)) return found;
        return nullptr;
    };
    const QPointer<QQuickItem> slider = findItem(findItem, window->contentItem(), QStringLiteral("scriptInputSlider_speed"));
    if (!Check(!slider.isNull(), "a saved script's slider shows")) return;
    const auto at = [&](double share) { return slider->mapToScene(QPointF(slider->width() * share, slider->height() / 2)).toPoint(); };
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(0.12));
    for (const double share : {0.3, 0.5, 0.7}) {
        QTest::mouseMove(window, slider ? at(share) : QPoint());
        Settle(30);
        if (!slider) break;
    }
    if (Check(!slider.isNull(), "the slider stays while it is dragged"))
        Check(slider->property("value").toDouble() > 55.0, "and follows the pointer to the end of the drag");
    QTest::mouseRelease(window, Qt::LeftButton);
    Settle();
}

void TestSaveScript(QQmlApplicationEngine &engine) {
    auto &bank = forevertas::app::ScriptBank::Instance();
    const QString target = QStringLiteral("target");
    bank.save(target, QStringLiteral("Into the gap"), QStringLiteral("score = 1\n"), {});
    const auto object = Small(engine, R"QML(
import QtQuick
import QtQuick.Controls
import ForeverTAS
ApplicationWindow {
    width: 700; height: 600; visible: true
    SaveScriptDialog { id: dialog }
    function openFor(name) { dialog.close(); dialog.openFor("target", "score = 2\n", name) }
})QML");
    if (!object) return;
    const auto open = [&](const char *name) {
        Run(object.get(), QStringLiteral("openFor('%1')").arg(QLatin1String(name)));
        Settle(100);
    };
    const auto item = [&](const char *name) { return Run(object.get(), QStringLiteral("dialog.contentItem")).value<QQuickItem *>()
                                                      ->findChild<QQuickItem *>(QString::fromLatin1(name)); };
    open("");
    auto *const name = item("saveScriptName");
    auto *const save = item("saveScriptButton");
    auto *const taken = item("saveScriptNameTaken");
    if (!Check(name != nullptr && save != nullptr && taken != nullptr, "the save dialog shows")) return;
    name->setProperty("text", QStringLiteral("into the GAP"));
    Settle();
    Check(save->property("text").toString() == QStringLiteral("Replace") && taken->isVisible(), "a name in use says it replaces that script");
    name->setProperty("text", QStringLiteral("Another"));
    Settle();
    Check(save->property("text").toString() == QStringLiteral("Save") && !taken->isVisible(), "a free name just saves");
    open("Into the gap");
    Check(save->property("text").toString() == QStringLiteral("Save"), "saving an entry's own changes asks nothing");
    Run(object.get(), QStringLiteral("dialog.close()"));
    bank.remove(target, QStringLiteral("Into the gap"));
    Settle(200);
}

void TestManualKeys(const Fixture &f) {
    auto &manual = forevertas::app::ManualCatalog::Instance();
    manual.setProperty("shown", true);
    Settle(200);
    auto *const window = f.window->findChild<QQuickWindow *>(QStringLiteral("manualWindow"));
    if (!Check(window != nullptr && window->isVisible(), "the manual shows")) return;
    window->requestActivate();
    if (!Check(WaitFor([&] { return QGuiApplication::focusWindow() == window; }, 3000), "the manual has the keys")) return;
    const int count = f.tabs.count(), current = f.tabs.currentIndex();
    QTest::keyClick(window, Qt::Key_T, Qt::ControlModifier);
    QTest::keyClick(window, Qt::Key_Tab, Qt::ControlModifier);
    Settle();
    Check(f.tabs.count() == count && f.tabs.currentIndex() == current, "the tabs' keys do nothing in the manual");
    QTest::keyClick(window, Qt::Key_W, Qt::ControlModifier);
    Settle();
    Check(f.tabs.count() == count && !manual.property("shown").toBool(), "Ctrl+W there closes the manual");
    const auto mainKeys = [&](const char *open, const char *close) {
        f.window->requestActivate();
        Check(WaitFor([&] { return QGuiApplication::focusWindow() == f.window; }, 3000), "the main window has the keys");
        QTest::keyClick(f.window, Qt::Key_T, Qt::ControlModifier);
        Settle();
        Check(f.tabs.count() == count + 1, open);
        QTest::keyClick(f.window, Qt::Key_W, Qt::ControlModifier);
        Settle();
        Check(f.tabs.count() == count, close);
    };
    mainKeys("Ctrl+T in the main window opens a tab", "Ctrl+W in the main window closes it");
    // the manual open beside it
    manual.setProperty("shown", true);
    Settle(200);
    mainKeys("Ctrl+T opens a tab with the manual open too", "and Ctrl+W closes it");
    manual.setProperty("shown", false);
    Settle(100);
}

// The first tab typed in, the second searching.
void TestSearchingTab(const Fixture &f, const QString &packs, const QString &replay) {
    using forevertas::app::AppPreferences;
    AppPreferences::Instance().setPacksDirectory(packs);
    AppPreferences::Instance().setCpuWorkerCount(QStringLiteral("1"));
    f.tabs.setCurrentIndex(1);
    SearchController *const search = f.search(1);
    search->setReplayPath(replay);
    search->setSimulationBackendId(QStringLiteral("optimized-cpu"));
    search->setSimulationHorizonMs(QStringLiteral("1700"));
    search->setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("20"));
    search->setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("990"));
    search->setBaseInputScript(QStringLiteral("0.15 press up"));
    search->setEvaluationTargetId(QStringLiteral("velocity"));
    search->setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("1000"));
    search->setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("1000"));
    if (!Check(WaitFor([&] { return search->canStart(); }, 15000), "the second tab can search")) return;
    search->startSearch();
    if (!Check(WaitFor([&] { return search->running(); }, 5000), "it searches")) return;
    f.tabs.setCurrentIndex(0);
    Settle();
    f.openPanel("base");
    auto *const editor = f.find("baseInputScriptTextArea");
    f.search(0)->setBaseInputScript(QStringLiteral("0.00 press up\n"));
    Settle();
    editor->forceActiveFocus();
    Press(editor, Qt::Key_Home, Qt::ControlModifier);
    Type(editor, QStringLiteral("7"));
    f.tabs.setCurrentIndex(1);
    Settle();
    Check(search->running() && Base(search) == QStringLiteral("0.15 press up"), "a searching tab keeps its base when it is shown");
    Check(Base(f.search(0)) == QStringLiteral("70.00 press up\n"), "and the typed one is stored where it was typed");
    // the running search in History: its best is copied (reported: Copy was greyed out)
    f.openPanel("history");
    Settle(300);
    auto *const history = f.tabs.history();
    int row = -1;
    WaitFor([&] {
        if (search->searchSessionDirectory().isEmpty() || search->bestInputsText().isEmpty()) return false;
        history->setProperty("search", search->searchSessionDirectory());
        for (row = Run(f.window, QStringLiteral("tabs.history.count")).toInt() - 1; row >= 0; --row)
            if (history->get(row).value(QStringLiteral("running")).toBool()) return true;
        return false;
    }, 8000);
    if (Check(row >= 0 && search->running(), "History shows the running search")) {
        Run(f.window, QStringLiteral("historyPanel.choose(%1)").arg(row));
        Settle(200);
        auto *const copy = f.find("historyCopyButton");
        if (!Check(copy != nullptr && copy->isVisible() && copy->isEnabled(), "Copy can be pressed on it"))
            std::cout << "        " << Run(f.window, QStringLiteral("JSON.stringify([historyPanel.selectedKey, historyPanel.selected, historyPanel.runningTab, historyPanel.runningBest])")).toString().toStdString()
                      << (copy != nullptr && copy->isVisible() ? "" : " (not shown)") << std::endl;
        QGuiApplication::clipboard()->clear();
        if (copy != nullptr) QMetaObject::invokeMethod(copy, "click");
        Settle(50);
        Check(QGuiApplication::clipboard()->text().contains(QStringLiteral("press up")), "and copies its best inputs");
    }
    search->stopSearch();
    WaitFor([&] { return !search->running(); }, 10000);
    f.tabs.setCurrentIndex(0);
    Settle();
}

// Last: the window closes.
void TestClosing(const Fixture &f) {
    f.tabs.setCurrentIndex(0);
    f.openPanel("base");
    auto *const editor = f.find("baseInputScriptTextArea");
    f.search(0)->setProperty("baseInputScript", QStringLiteral("0.00 press up\n"));
    Settle();
    f.window->requestActivate();
    WaitFor([&] { return QGuiApplication::focusWindow() == f.window; }, 3000);
    editor->forceActiveFocus();
    Press(editor, Qt::Key_Home, Qt::ControlModifier);
    Type(editor, QStringLiteral("5"));
    QString atClosing;
    QObject::connect(f.window, &QQuickWindow::visibleChanged, f.window, [&](bool visible) {
        if (!visible && atClosing.isEmpty()) atClosing = Base(f.search(0));
    });
    QTest::keyClick(f.window, Qt::Key_Q, Qt::ControlModifier);
    Settle();
    Check(!f.window->isVisible(), "Ctrl+Q closes the window");
    Check(atClosing == QStringLiteral("50.00 press up\n"), "with the typed base stored first");
}

}  // namespace

// Scrolling the timeline over a long run full of inputs keeps the window answering (reported: 2 s without an answer on a
// run of 130 s, in Qt's memory clean-up).
void TestTimelineScroll(const Fixture &f) {
    f.tabs.setCurrentIndex(1);
    f.openPanel("inputs");
    QString script;
    for (int i = 0; i < 1300; ++i)
        script += QStringLiteral("%1 %2 %3\n").arg(QString::number(i * 0.1, 'f', 2), i % 4 < 2 ? QStringLiteral("press") : QStringLiteral("rel"),
                                                  i % 2 == 0 ? QStringLiteral("left") : QStringLiteral("up"));
    f.search(1)->setBaseInputScript(script);
    Settle(300);
    auto *const timeline = f.find("raceTimeline");
    if (!Check(timeline != nullptr && timeline->isVisible() && timeline->width() > 20, "the input timeline shows")) return;
    const QPointF at = timeline->mapToScene({timeline->width() / 2, timeline->height() / 2});
    auto *const viewer = f.tabs.tabAt(1)->viewer();
    viewer->setCurrentTick(0);
    qint64 worst = 0, furthest = 0;
    QElapsedTimer all;
    all.start();
    for (int i = 0; i < 200; ++i) {
        QElapsedTimer one;
        one.start();
        QWheelEvent wheel(at, f.window->mapToGlobal(at.toPoint()), QPoint(), QPoint(0, i % 100 < 50 ? -120 : 120), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(f.window, &wheel);
        QCoreApplication::processEvents();
        worst = std::max(worst, one.elapsed());
        furthest = std::max<qint64>(furthest, viewer->currentTick());
    }
    Check(furthest >= 400, "the wheel scrolls the timeline");
    std::cout << "        to tick " << furthest << " of " << viewer->runCount() << " runs, 200 wheel steps in " << all.elapsed() << " ms, the longest " << worst << " ms" << std::endl;
    Check(worst < 500, "the window keeps answering while the timeline scrolls");
}

int main(int argc, char **argv) {
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    forevertas::app::UseCodeFont();
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("WindowEditsTests"));
    QStandardPaths::setTestModeEnabled(true);
    forevertas::tests::TestTabs tabs;
    tabs.tabs().newTab();
    tabs.tabs().setCurrentIndex(0);
    forevertas::viewer::RegisterRaceViewerQmlTypes();
    QQmlApplicationEngine engine;
    engine.addImportPath(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR));
    engine.setInitialProperties({{QStringLiteral("tabs"), QVariant::fromValue(tabs.object())}});
    engine.loadFromModule(QStringLiteral("ForeverTAS"), QStringLiteral("Main"));
    auto *const window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
    if (!window) {
        std::cerr << "the ForeverTAS module's Main did not load\n";
        return 1;
    }
    window->setVisibility(QWindow::Windowed);
    window->resize(1280, 800);
    window->show();
    window->requestActivate();
    Settle(500);
    const Fixture fixture{engine, window, tabs.tabs()};
    if (argc == 2 && qstrcmp(argv[1], "fields") == 0) {
        TestEveryNumberField(fixture);
        std::cout << (failures == 0 ? "every typed number stays" : "some typed numbers do not stay") << std::endl;
        return failures == 0 ? 0 : 1;
    }
    TestBaseDrafts(fixture);
    TestUndoAcrossTabs(fixture);
    TestNumberDrafts(fixture);
    TestPassesAcrossTabs(fixture);
    TestConditionsCursor(fixture);
    TestMenuFollowsMouse(fixture);
    TestOneTargetChosen(fixture);
    TestTabMenus(fixture);
    TestTriggers(fixture);
    TestWindowDrag(fixture);
    if (fixture.tabs.count() < 2) fixture.tabs.newTab();
    TestHistoryMenu(fixture);
    TestHistoryKeepsItsPlace(fixture);
    TestDropdowns(engine);
    TestScriptInputs(engine);
    TestSaveScript(engine);
    TestManualKeys(fixture);
    if (argc >= 3) {
        TestSearchingTab(fixture, QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
        if (Check(WaitFor([&] { return fixture.tabs.tabAt(1)->viewer()->loaded(); }, 20000), "the second tab's race view is loaded")) {
            TestWhiteboard(fixture);
            TestFollowing(fixture);
            TestPassClock(fixture);
            TestTelemetryEditorStays(fixture);
            TestTimelineScroll(fixture);
        }
    }
    TestClosing(fixture);
    std::cout << (failures == 0 ? "all window edits went where they were meant" : "some window edits went wrong") << std::endl;
    return failures == 0 ? 0 : 1;
}
