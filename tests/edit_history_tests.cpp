// Undo and redo of a tab's passes and devices: what an edit did not touch
// (window chains, a type's remembered settings, devices never chosen) stays.

#include "app/app_settings.h"
#include "app/edit_history.h"
#include "app/search_controller.h"
#include "app/setup_store.h"
#include "app/tab_manager.h"
#include "app/tas_library.h"
#include "viewer/race_viewer_controller.h"

#include <QGuiApplication>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <cstdio>

namespace {

using namespace forevertas::app;

int failures = 0;

void Check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

QString Setting(const SearchController &search, int pass, const char *key) {
    return search.modifierPasses().value(pass).toMap().value(QStringLiteral("settings")).toMap()
            .value(QString::fromLatin1(key)).toString();
}

bool Linked(const SearchController &search, const QString &key, const char *color) {
    const QVariantMap chain = search.windowChain(key);
    return chain.value(QStringLiteral("linked")).toBool() && chain.value(QStringLiteral("color")) == QLatin1String(color);
}

const QString kFirst = QStringLiteral("pass:0");
const QString kSecond = QStringLiteral("pass:1");
const QString kThird = QStringLiteral("pass:2");

struct Tab {
    TasLibrary library;
    TabManager tabs{library};
    EditHistory edits;
    Tab() {
        tabs.restore();
        edits.setTabSources(tabs.current());
    }
    SearchController &search() { return *tabs.current()->controller(); }
    // three passes with windows of their own
    void threePasses() {
        SearchController &tab = search();
        while (tab.modifierPasses().size() < 3)
            tab.addModifierPass(tab.modifierPasses().first().toMap().value(QStringLiteral("id")).toString());
        for (int pass = 0; pass < 3; ++pass) {
            tab.setModifierPassSetting(pass, QStringLiteral("minTimeMs"), QString::number(1000 * (pass + 1)));
            tab.setModifierPassSetting(pass, QStringLiteral("maxTimeMs"), QString::number(1000 * (pass + 1) + 500));
        }
    }
};

void TestLinkedWindows() {
    Tab tab;
    SearchController &search = tab.search();
    tab.threePasses();
    search.setWindowChain(kFirst, QStringLiteral("red"), true);
    search.setWindowChain(kSecond, QStringLiteral("red"), true);   // takes the first's window
    tab.edits.reset();
    // the linked windows move together, in one step
    search.setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("1200"));
    Check(Setting(search, 1, "minTimeMs") == QStringLiteral("1200"), "a linked window follows");
    Check(tab.edits.undo() && Setting(search, 0, "minTimeMs") == QStringLiteral("1000") &&
                  Setting(search, 1, "minTimeMs") == QStringLiteral("1000") &&
                  Setting(search, 2, "minTimeMs") == QStringLiteral("3000"),
          "undo: both windows as they were");
    Check(Linked(search, kFirst, "red") && Linked(search, kSecond, "red"), "undo keeps the passes linked");
    search.setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("1400"));
    Check(Setting(search, 1, "maxTimeMs") == QStringLiteral("1400"), "and they still move together");
    Check(tab.edits.undo() && tab.edits.redo() && Setting(search, 1, "maxTimeMs") == QStringLiteral("1400") &&
                  Linked(search, kSecond, "red"),
          "redo keeps them too");
}

void TestOtherEditsKeepChains() {
    Tab tab;
    SearchController &search = tab.search();
    tab.threePasses();
    search.setWindowChain(kFirst, QStringLiteral("red"), true);
    search.setWindowChain(kThird, QStringLiteral("blue"), true);
    tab.edits.reset();
    // removed, then back with its chain
    search.removeModifierPass(2);
    Check(tab.edits.undo() && search.modifierPasses().size() == 3 && Linked(search, kThird, "blue") &&
                  Setting(search, 2, "minTimeMs") == QStringLiteral("3000") && Linked(search, kFirst, "red"),
          "a pass removed comes back with its chain, the others keep theirs");
    // moved: each chain goes with its pass
    search.moveModifierPass(0, 2);
    Check(Linked(search, kThird, "red") && Linked(search, kSecond, "blue"), "a moved pass takes its chain");
    Check(tab.edits.undo() && Linked(search, kFirst, "red") && Linked(search, kThird, "blue") &&
                  !search.windowChain(kSecond).value(QStringLiteral("linked")).toBool() &&
                  Setting(search, 0, "minTimeMs") == QStringLiteral("1000"),
          "undone, each chain is back with its pass");
    Check(tab.edits.redo() && Linked(search, kThird, "red") && Linked(search, kSecond, "blue") && tab.edits.undo(),
          "and again");
    // linking is no step: what was linked since stays linked through undo
    search.setModifierPassSetting(1, QStringLiteral("minTimeMs"), QStringLiteral("2100"));
    tab.edits.flush();
    search.setWindowChain(kSecond, QStringLiteral("green"), true);
    Check(tab.edits.undo() && Setting(search, 1, "minTimeMs") == QStringLiteral("2000") && Linked(search, kSecond, "green"),
          "a chain linked after the edit survives its undo");
    // another type and back: the first type's settings, still remembered
    QString other;
    for (const QVariant &option : search.modifierOptions()) {
        const QString id = option.toMap().value(QStringLiteral("id")).toString();
        if (!id.isEmpty() && id != search.modifierPasses().first().toMap().value(QStringLiteral("id")).toString()) other = id;
    }
    const QVariant before = search.modifierPasses().first();
    search.setModifierPassId(0, other);
    Check(!other.isEmpty() && tab.edits.undo() && search.modifierPasses().first() == before,
          "a pass's type undone is the pass as it was");
    Check(tab.edits.redo() && search.modifierPasses().first().toMap().contains(QStringLiteral("remembered")) &&
                  Linked(search, kFirst, "red"),
          "done again, it still remembers its first type's settings");
}

void TestDevicesNeverChosen() {
    Tab tab;
    SearchController &search = tab.search();
    const auto chosen = [&search] { return search.setup()->contains(QStringLiteral("physics/devices")); };
    Check(!chosen(), "a new tab has no devices chosen");
    search.setConditionScript(QStringLiteral("speed > 5"));
    Check(tab.edits.undo() && search.conditionScript().isEmpty() && !chosen() && !search.searchDeviceChoice().isValid(),
          "undoing another edit chooses no devices");
    Check(tab.edits.redo() && !chosen(), "nor does redo");
    search.setSearchDeviceIds(QStringLiteral("cpu"));
    Check(chosen() && tab.edits.undo() && !chosen(), "devices chosen, undone: not chosen again");
    Check(tab.edits.redo() && search.searchDeviceIds() == QStringLiteral("cpu") && chosen(), "redone: chosen");
}

void TestAntiTriggers() {
    Tab tab;
    SearchController &search = tab.search();
    search.setSimulationHorizonMs(QStringLiteral("8000"));
    const int box = search.addTrigger(QStringLiteral("box"), QVector3D(0, 0, 0));
    const int other = search.addTrigger(QStringLiteral("box"), QVector3D(50, 0, 0));
    search.renameTrigger(QStringLiteral("box"), box, QStringLiteral("Pit"));
    search.renameTrigger(QStringLiteral("box"), other, QStringLiteral("Wall"));
    const QString rules = QStringLiteral("car.gear >= 1  # mine\n\ncar.cps < 9\n");
    search.setConditionRules(rules);
    Check(search.conditionScript() == rules && search.conditionRules() == rules && search.antiTriggers().isEmpty(),
          "rules without anti-triggers are the script itself");
    tab.edits.reset();

    const auto row = [&search](int index) { return search.antiTriggers().value(index).toMap(); };
    Check(search.addAntiTrigger(QStringLiteral("box"), box).isEmpty() && search.antiTriggers().size() == 1 &&
                  row(0).value(QStringLiteral("name")) == QStringLiteral("Pit") && row(0).value(QStringLiteral("enabled")).toBool() &&
                  row(0).value(QStringLiteral("minTimeMs")) == QStringLiteral("0") &&
                  row(0).value(QStringLiteral("maxTimeMs")) == QStringLiteral("8000") &&
                  row(0).value(QStringLiteral("maxTimeMode")) == QStringLiteral("horizon") && search.conditionRules() == rules,
          "one added covers the whole run and leaves the rules' text");
    Check(tab.edits.undo() && search.conditionScript() == rules && tab.edits.redo() && search.antiTriggers().size() == 1,
          "adding one is one undo step");
    const QString one = search.conditionScript();
    Check(!search.addAntiTrigger(QStringLiteral("box"), box).isEmpty() &&
                  !search.addAntiTrigger(QStringLiteral("pose"), 0).isEmpty() &&
                  !search.addAntiTrigger(QStringLiteral("box"), 99).isEmpty() &&
                  !search.setAntiTriggerWindow(0, QStringLiteral("3000"), QStringLiteral("500"), false).isEmpty() &&
                  !search.setAntiTriggerWindow(0, QStringLiteral("5"), QStringLiteral("500"), false).isEmpty() &&
                  !search.setAntiTriggerWindow(0, QStringLiteral("0"), QStringLiteral("8010"), false).isEmpty() &&
                  !search.setAntiTriggerWindow(7, QStringLiteral("0"), QStringLiteral("500"), false).isEmpty() &&
                  search.conditionScript() == one,
          "a repeated, impossible or unknown one is refused with a reason");
    search.setSimulationHorizonMs(QStringLiteral("9000"));
    Check(row(0).value(QStringLiteral("maxTimeMs")) == QStringLiteral("9000"), "one to the search's end follows it");
    Check(search.setAntiTriggerWindow(0, QStringLiteral("500"), QStringLiteral("3000"), false).isEmpty(), "a window is set");
    search.setSimulationHorizonMs(QStringLiteral("8000"));
    Check(row(0).value(QStringLiteral("maxTimeMs")) == QStringLiteral("3000") &&
                  search.conditionScript().contains(QStringLiteral("always 0.50-3.00: (race.time <= 0.50 and outside(\"Pit\"))")),
          "and stays as it was typed");

    // typing in the rules leaves the anti-triggers, and one pasted there joins them
    search.setConditionRules(QStringLiteral("car.gear >= 2"));
    Check(search.conditionRules() == QStringLiteral("car.gear >= 2") && search.antiTriggers().size() == 1,
          "the rules' text is edited on its own");
    const QString whole = search.conditionScript();
    search.setConditionRules(whole);
    Check(search.conditionScript() == whole, "a whole script pasted into the rules repeats nothing");

    const auto windows = [&search] {
        const auto compiled = forevertas::CompileConditionScript(search.conditionScript().toStdString(), {},
                                                                 search.conditionTriggers());
        return compiled.program ? static_cast<int>(compiled.program->cuda.windows.size()) : -1;
    };
    Check(windows() == 1 && search.setAntiTriggerEnabled(0, false) && windows() == 0 &&
                  !row(0).value(QStringLiteral("enabled")).toBool() &&
                  row(0).value(QStringLiteral("minTimeMs")) == QStringLiteral("500"),
          "one switched off judges nothing and keeps its window");
    Check(search.setAntiTriggerEnabled(0, true) && search.conditionScript() == whole, "switched on again, it is as before");

    // renamed: followed, in the same undo step
    tab.edits.reset();
    search.renameTrigger(QStringLiteral("box"), box, QStringLiteral("Pit lane"));
    Check(row(0).value(QStringLiteral("name")) == QStringLiteral("Pit lane") && windows() == 1 &&
                  row(0).value(QStringLiteral("problem")).toString().isEmpty(),
          "an anti-trigger follows its box's new name");
    Check(tab.edits.undo() && row(0).value(QStringLiteral("name")) == QStringLiteral("Pit") && windows() == 1 &&
                  row(0).value(QStringLiteral("problem")).toString().isEmpty(),
          "and its old one when that is undone");
    Check(search.setAntiTriggerTrigger(0, QStringLiteral("box"), other).isEmpty() &&
                  row(0).value(QStringLiteral("name")) == QStringLiteral("Wall") &&
                  row(0).value(QStringLiteral("maxTimeMs")) == QStringLiteral("3000"),
          "another box takes its place and window");
    // its box gone: said so, and it can still be switched off or removed
    search.removeTrigger(QStringLiteral("box"), other);
    Check(row(0).value(QStringLiteral("problem")).toString().contains(QStringLiteral("Wall")) && windows() == -1 &&
                  search.setAntiTriggerEnabled(0, false) && windows() == 0 && search.removeAntiTrigger(0) &&
                  search.antiTriggers().isEmpty() && search.conditionScript() == QStringLiteral("car.gear >= 2"),
          "one whose box was removed says so, can be switched off, and leaves the rules when removed");
}

}  // namespace

int main(int argc, char **argv) {
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("EditHistoryTests"));
    QStandardPaths::setTestModeEnabled(true);
    AppSettings::Instance().clear();
    for (const auto test : {TestLinkedWindows, TestOtherEditsKeepChains, TestDevicesNeverChosen, TestAntiTriggers}) {
        QTemporaryDir root;
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
        test();
    }
    std::printf("%s\n", failures == 0 ? "PASS" : "FAILED");
    return failures == 0 ? 0 : 1;
}
