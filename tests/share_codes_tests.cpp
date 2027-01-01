// Run codes and settings codes in the window's API (app::ShareCodes): a
// settings code copied from one tab and applied to another, its differences
// listed first and nothing changed before it is confirmed; the built-in
// setups; refused pastes (no code, a damaged one, a file that is not text);
// a code read from a dropped message.txt. With a Packs folder and a replay
// whose run needs its validation seed: the TAS's run code copied, pasted,
// checked in memory (nothing written), refused as the base of a TAS of
// another start, opened as a new TAS on the rebuilt map; its seed reaching
// the tab's search and viewer: both finish as the code says, and otherwise
// without the seed.
//
// With --variant, a map and its lap race variant (another map) only.
//
//   forevertas-share-codes-tests [PACKS REPLAY...]   (the first replay with a seed)
//   forevertas-share-codes-tests --variant PACKS REPLAY
#include "app/app_preferences.h"
#include "app/app_settings.h"
#include "app/search_controller.h"
#include "app/setup_library.h"
#include "app/share_codes.h"
#include "app/tab_manager.h"
#include "app/tas.h"
#include "app/tas_library.h"
#include "replay_file_io.h"
#include "share/share_code.h"
#include "share/share_coder.h"
#include "share/share_run.h"
#include "viewer/race_viewer_controller.h"
#include "thread_latch.h"

#include <forevervalidator/experimental/challenge_content.h>

#include <QClipboard>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>

using namespace forevertas;
using namespace forevertas::app;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    std::fflush(stdout);
    if (!ok) ++failures;
}

bool WaitFor(const std::function<bool()> &done, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeoutMs) return false;
        QEventLoop loop;
        QTimer::singleShot(5, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return true;
}

ShareCodes &Codes(TabManager &tabs) { return *qobject_cast<ShareCodes *>(tabs.shareCodes()); }

// A paste is read off the UI thread: waits until pasted or pasteRefused came.
bool Read(ShareCodes &codes, bool started) {
    WaitFor([&codes] { return !codes.reading(); }, 10000);
    return started;
}

// The map a setup's place belongs to stays with it, whatever tab it is edited beside.
void TestSetupPlaceMap() {
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    auto *const setups = qobject_cast<SetupLibrary *>(tabs.setups());
    share::ShareSettings settings;
    settings.target = OptionConfiguration{"point-target", {{"x", "120"}, {"y", "20"}, {"z", "300"}, {"maxTimeMs", "9000"}}};
    settings.simulationHorizonMs = 9000u;
    settings.mapKey = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    settings.mapName = "First Map";
    const auto pasted = [setups](const share::ShareSettings &from) {
        return setups->paste(QString::fromStdString(share::EncodeSettingsCode(from).text));
    };
    const QString id = pasted(settings);
    settings.mapKey.clear();
    settings.mapName.clear();
    const QString anywhere = pasted(settings);
    const auto rowOf = [setups](const QString &setup) {
        for (const QVariant &row : setups->own())
            if (row.toMap().value(QStringLiteral("id")).toString() == setup) return row.toMap();
        return QVariantMap{};
    };
    const auto end = [&](const QString &setup) {
        return rowOf(setup).value(QStringLiteral("summaries")).toMap().value(QStringLiteral("end")).toString();
    };
    tabs.tabAt(0)->tas()->setMap(QStringLiteral("/nowhere/second.Challenge.Gbx"),
                                 QStringLiteral("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"), QStringLiteral("Second Map"));
    Check(rowOf(id).value(QStringLiteral("mapName")) == QStringLiteral("First Map") &&
                  rowOf(anywhere).value(QStringLiteral("mapName")).toString().isEmpty(),
          "a setup says the map its place was made on");
    for (const QString &setup : {id, anywhere}) {
        const QString map = rowOf(setup).value(QStringLiteral("mapName")).toString();
        setups->edit(setup, 0);
        auto *const editor = qobject_cast<SearchController *>(setups->editor());
        editor->setSimulationHorizonMs(QStringLiteral("8000"));
        editor->setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("8000"));
        setups->stopEditing();
        Check(end(setup) == QStringLiteral("8.00 s") && rowOf(setup).value(QStringLiteral("mapName")) == map,
              "its times edited on another map, its place stays on its own (or on any)");
        setups->edit(setup, 0);
        qobject_cast<SearchController *>(setups->editor())
                ->setEvaluationTargetSetting(QStringLiteral("x"), QStringLiteral("50"));
        setups->stopEditing();
        Check(rowOf(setup).value(QStringLiteral("mapName")) == QStringLiteral("Second Map"),
              "a place set beside another map is on that map");
        setups->remove(setup);
    }
}

// Setups this version cannot read, or whose settings cannot be saved, are never written over.
void TestSetupsNeverLost() {
    const QString key = QStringLiteral("setups/own");
    const auto savedSetups = [&key] {
        return QJsonDocument::fromJson(AppSettings::Instance().value(key).toString().toUtf8()).array();
    };
    share::ShareSettings settings;
    settings.conditionScript = "car.cps >= 1";
    const QString code = QString::fromStdString(share::EncodeSettingsCode(settings).text);
    const auto saved = [](const char *id, const QString &with) {
        return QJsonObject{{QStringLiteral("id"), QLatin1String(id)}, {QStringLiteral("name"), QLatin1String(id)},
                           {QStringLiteral("code"), with}};
    };
    QJsonObject newer = saved("newer", QStringLiteral("FT-a-later-version"));
    newer.insert(QStringLiteral("later"), QStringLiteral("something new"));
    AppSettings::Instance().setValue(key, QString::fromUtf8(QJsonDocument(QJsonArray{
            saved("one", code), newer, saved("two", code)}).toJson()));
    {
        TasLibrary library;
        TabManager tabs(library);
        tabs.restore();
        auto *const setups = qobject_cast<SetupLibrary *>(tabs.setups());
        QSignalSpy refused(setups, &SetupLibrary::refused);
        Check(setups->own().size() == 2, "a setup of a later version is not shown");
        setups->setName(QStringLiteral("one"), QStringLiteral("One"));
        Check(savedSetups().size() == 3 && savedSetups().at(1).toObject() == newer,
              "and is saved again as it was, in its place");
        setups->remove(QStringLiteral("one"));
        Check(savedSetups().size() == 2 && savedSetups().contains(newer), "also when others go");
        // settings no code can hold
        const QString tooLong(300 * 1024, QLatin1Char(' '));
        tabs.tabAt(0)->controller()->setConditionScript(tooLong);
        Check(setups->createFromTab(0, QStringLiteral("Too long")).isEmpty() && refused.size() == 1 && savedSetups().size() == 2,
              "a setup that can't be saved is refused, not made");
        tabs.tabAt(0)->controller()->setConditionScript({});
        setups->edit(QStringLiteral("two"), 0);
        qobject_cast<SearchController *>(setups->editor())->setConditionScript(tooLong);
        setups->stopEditing();
        Check(refused.size() == 2 && savedSetups().last().toObject().value(QStringLiteral("code")).toString().startsWith(QStringLiteral("FT")),
              "an edit that can't be saved is said, what was saved stays");
    }
    {
        TasLibrary library;
        TabManager tabs(library);
        auto *const setups = qobject_cast<SetupLibrary *>(tabs.setups());
        Check(setups->own().size() == 1, "the setup is there at the next start");
        setups->remove(QStringLiteral("two"));
    }
    AppSettings::Instance().remove(key);
}

void TestSettingsCodes(const QString &root) {
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    ShareCodes &codes = Codes(tabs);
    SearchController *const first = tabs.tabAt(0)->controller();
    first->setSearchAlgorithmId(QStringLiteral("tree-search"));
    first->addModifierPass(QStringLiteral("input-insertion"));
    first->setModifierPassSetting(1, QStringLiteral("maxTimeMs"), QStringLiteral("4200"));
    first->setModifierPassEnabled(1, false);
    first->setEvaluationTargetId(QStringLiteral("velocity"));
    first->setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("2500"));
    first->setConditionScript(QStringLiteral("car.cps >= 1\n"));
    first->setSimulationHorizonMs(QStringLiteral("7000"));
    const QString code = codes.settingsCodeOfTab(0);
    Check(code.startsWith(QStringLiteral("FT")), "a tab's setup gives a settings code");

    QSignalSpy copied(&codes, &ShareCodes::copied);
    Check(codes.copySettingsCodeOfTab(0) && copied.size() == 1 && QGuiApplication::clipboard()->text() == code,
          "Copy settings code puts it on the clipboard");
    const QVariantMap notice = copied.isEmpty() ? QVariantMap{} : copied.first().first().toMap();
    Check(notice.value(QStringLiteral("characters")).toInt() > 0 && !notice.value(QStringLiteral("overLimit")).toBool() &&
                  notice.value(QStringLiteral("message")).toString().contains(QStringLiteral("characters")),
          "the notice says what was copied and its length");
    Check(ShareCodes::CopiedMessage(QStringLiteral("Run code"), 2400).contains(QStringLiteral("message.txt")),
          "a code over 2,000 characters says Discord sends it as message.txt");

    const int second = tabs.newTab();
    SearchController *const other = tabs.tabAt(second)->controller();
    // a new tab starts from the shown tab's setup: make it another
    other->setSearchAlgorithmId(QStringLiteral("basic-brute-force"));
    other->setConditionScript(QString());
    const QVariantMap before = tabs.tabAt(second)->setup()->values();
    QSignalSpy pasted(&codes, &ShareCodes::pasted);
    Check(Read(codes, codes.pasteClipboard()) && pasted.size() == 1 &&
                  codes.pending().value(QStringLiteral("kind")) == QStringLiteral("settings"),
          "pasting it reads a settings code");
    const QVariantList differences = codes.settingsDifferences(second);
    bool listsSearch = false, listsConditions = false;
    for (const QVariant &row : differences) {
        const QVariantMap entry = row.toMap();
        listsSearch |= entry.value(QStringLiteral("part")) == QStringLiteral("Search") &&
                entry.value(QStringLiteral("to")) == QStringLiteral("Tree search");
        listsConditions |= entry.value(QStringLiteral("part")) == QStringLiteral("Conditions");
    }
    Check(listsSearch && listsConditions, "the differences with the shown tab are listed");
    Check(tabs.tabAt(second)->setup()->values() == before, "nothing changes before the paste is confirmed");
    Check(codes.applySettings(second, false), "applying it");
    share::ShareSettings applied = other->shareSettings();
    share::ShareSettings source = first->shareSettings();
    Check(applied == source, "the other tab has the same setup");
    Check(codes.pending().isEmpty() && codes.settingsDifferences(second).isEmpty(), "the paste is done");

    // a target with a shape: the shape comes by its name, with its place
    first->setEvaluationTargetId(QStringLiteral("volume-entry-time"));
    first->cuboidTargets()->selectTarget(first->cuboidTargets()->addTarget(12.5, 40.0, -7.25));  // (picked)
    first->cuboidTargets()->setName(first->cuboidTargets()->selectedIndex(), QStringLiteral("Big jump"));
    first->setEvaluationTargetSetting(QStringLiteral("sizeY"), QStringLiteral("33"));
    Read(codes, codes.readText(codes.settingsCodeOfTab(0), QStringLiteral("clipboard")));
    codes.applySettings(second, false);
    const QVariantMap shape = other->cuboidTargets()->selectedTarget();
    Check(other->evaluationTargetId() == QStringLiteral("volume-entry-time") &&
                  shape.value(QStringLiteral("name")) == QStringLiteral("Big jump") &&
                  other->evaluationTargetSettings().value(QStringLiteral("centerX")).toDouble() == 12.5 &&
                  other->evaluationTargetSettings().value(QStringLiteral("sizeY")).toDouble() == 33.0,
          "a box target comes with its box, by its name");

    // built-in setups
    const QVariantList builtIns = codes.builtInSetups();
    Check(builtIns.size() >= 5, "built-in setups are there");
    bool allRead = true;
    for (const QVariant &entry : builtIns) {
        const QVariantMap setup = entry.toMap();
        allRead &= Read(codes, codes.useBuiltInSetup(setup.value(QStringLiteral("id")).toString())) &&
                codes.pending().value(QStringLiteral("kind")) == QStringLiteral("settings") &&
                !setup.value(QStringLiteral("description")).toString().isEmpty();
        allRead &= codes.applySettings(second, false);
    }
    Check(allRead, "each built-in setup reads and applies like a pasted code");
    Read(codes, codes.useBuiltInSetup(QStringLiteral("start-trick")));
    codes.applySettings(second, false);
    Check(other->evaluationTargetId() == QStringLiteral("velocity") && other->modifierPasses().size() == 3 &&
                  other->simulationHorizonMs() == QStringLiteral("2100"),
          "the start trick sets its passes, target and search end");
    const QString passesBefore = QString::number(other->modifierPasses().size());
    Read(codes, codes.useBuiltInSetup(QStringLiteral("uberbug")));
    codes.applySettings(second, false);
    Check(other->evaluationTargetId() == QStringLiteral("point-target") &&
                  other->searchAlgorithmSettings().value(QStringLiteral("autoPromoteBest")).toString() == "false" &&
                  QString::number(other->modifierPasses().size()) == passesBefore,
          "the Uberbug setup keeps the tab's passes, base improvement off");

    // setups: yours from a tab (every part ticked), parts ticked or not,
    // edited, built-in ones copied and hidden, codes in and out
    auto *const setups = qobject_cast<SetupLibrary *>(tabs.setups());
    const auto rowOf = [setups](const QString &id) {
        for (const QVariant &row : setups->setups())
            if (row.toMap().value(QStringLiteral("id")).toString() == id) return row.toMap();
        return QVariantMap{};
    };
    for (const QVariant &row : setups->setups())
        if (!row.toMap().value(QStringLiteral("builtIn")).toBool()) setups->remove(row.toMap().value(QStringLiteral("id")).toString());
    first->setConditionScript(QStringLiteral("car.cps >= 1"));
    first->setAutoRestartAttemptsEnabled(true);
    first->setAutoRestartAttempts(QStringLiteral("77"));
    const QString mine = setups->createFromTab(0, QStringLiteral("  My   corner "));
    Check(!mine.isEmpty() && rowOf(mine).value(QStringLiteral("name")) == QStringLiteral("My corner") &&
                  rowOf(mine).value(QStringLiteral("parts")).toStringList() == SetupLibrary::Parts() &&
                  setups->setups().first().toMap().value(QStringLiteral("id")) == mine,
          "a tab's setup is yours, every part ticked, before the built-in ones");
    const QString second2 = setups->createFromTab(0, QStringLiteral("my corner"));
    Check(rowOf(second2).value(QStringLiteral("name")) == QStringLiteral("my corner 2"), "a name taken gets a number");
    setups->remove(second2);
    other->setConditionScript(QStringLiteral("car.cps >= 3"));
    other->setAutoRestartAttemptsEnabled(false);
    setups->setPart(mine, QStringLiteral("conditions"), false);
    Check(!rowOf(mine).value(QStringLiteral("included")).toMap().value(QStringLiteral("conditions")).toBool() &&
                  rowOf(mine).value(QStringLiteral("included")).toMap().value(QStringLiteral("passes")).toBool(),
          "a part unticked is left out of the setup's pages");
    Check(setups->use(mine, second) && other->conditionScript() == QStringLiteral("car.cps >= 3") &&
                  other->autoRestartAttemptsEnabled() && other->autoRestartAttempts() == QStringLiteral("77"),
          "a setup sets its ticked parts (autorestart too) and leaves the others as the tab has them");
    // edited through its editor, saved a moment later, reverted
    const QString endBefore = rowOf(mine).value(QStringLiteral("summaries")).toMap().value(QStringLiteral("end")).toString();
    Check(setups->edit(mine, 0) && setups->editable() && setups->editor() != nullptr, "your setup opens in its editor");
    auto *const editor = qobject_cast<SearchController *>(setups->editor());
    editor->setSimulationHorizonMs(QStringLiteral("4200"));
    Check(WaitFor([&] { return rowOf(mine).value(QStringLiteral("summaries")).toMap().value(QStringLiteral("end")) ==
                               QStringLiteral("4.20 s"); }, 3000) &&
                  first->simulationHorizonMs() != QStringLiteral("4200"),
          "an edit is saved to the setup, not to the tab");
    setups->revert();
    Check(rowOf(mine).value(QStringLiteral("summaries")).toMap().value(QStringLiteral("end")).toString() == endBefore &&
                  setups->editingId() == mine && setups->editor() != nullptr,
          "Revert brings the setup back as it was when shown");
    setups->stopEditing();
    // the built-in ones: shown, not changed; copied as yours; hidden
    Check(setups->edit(QStringLiteral("start-trick"), 0) && !setups->editable(), "a built-in setup is not editable");
    setups->stopEditing();
    const QString copy = setups->duplicate(QStringLiteral("start-trick"));
    Check(!rowOf(copy).value(QStringLiteral("builtIn")).toBool() &&
                  rowOf(copy).value(QStringLiteral("parts")) == rowOf(QStringLiteral("start-trick")).value(QStringLiteral("parts")),
          "a built-in setup copied is yours, with its parts");
    const auto inMenu = [&](const QString &id) {
        for (const QVariant &row : setups->menuSetups())
            if (row.toMap().value(QStringLiteral("id")) == id) return true;
        return false;
    };
    setups->setHidden(QStringLiteral("start-trick"), true);
    Check(!inMenu(QStringLiteral("start-trick")) && rowOf(QStringLiteral("start-trick")).value(QStringLiteral("hidden")).toBool(),
          "a hidden built-in setup leaves the Setups menu and stays in the window's list");
    setups->setHidden(QStringLiteral("start-trick"), false);
    Check(inMenu(QStringLiteral("start-trick")), "shown again, it is back in the Setups menu");
    // a code out (its ticked parts) and back in
    Check(setups->copyCode(mine), "a setup's code is copied");
    const QString pastedSetup = setups->paste(QGuiApplication::clipboard()->text());
    const QStringList pastedParts = rowOf(pastedSetup).value(QStringLiteral("parts")).toStringList();
    Check(!pastedSetup.isEmpty() && !pastedParts.contains(QStringLiteral("conditions")) &&
                  !pastedParts.contains(QStringLiteral("autorestart")) && pastedParts.contains(QStringLiteral("passes")),
          "a pasted code is a setup of its parts (codes leave out autorestart and physics)");
    Check(setups->paste(QStringLiteral("hello")).isEmpty(), "text that is no settings code is refused");
    // yours move one place at a time; deleting the one shown shows the next
    const QString last = setups->createFromTab(0, QStringLiteral("Last"));
    Check(setups->edit(last, 0) && setups->shown().value(QStringLiteral("canMoveUp")).toBool() &&
                  !setups->shown().value(QStringLiteral("canMoveDown")).toBool(),
          "the last of yours can move up, not down");
    setups->moveBy(last, -1);
    Check(setups->own().at(setups->own().size() - 2).toMap().value(QStringLiteral("id")) == last &&
                  setups->shown().value(QStringLiteral("canMoveDown")).toBool(),
          "a setup moved up one place");
    const QString after = setups->own().last().toMap().value(QStringLiteral("id")).toString();
    setups->remove(last);
    Check(setups->editingId() == after && setups->editor() != nullptr, "deleting the setup shown shows the next one");
    setups->stopEditing();
    for (const QString &id : {mine, copy, pastedSetup}) setups->remove(id);

    // refused
    QSignalSpy refused(&codes, &ShareCodes::pasteRefused);
    Read(codes, codes.readText(QStringLiteral("hello there"), QStringLiteral("clipboard")));
    Check(refused.size() == 1 && refused.last().first().toString().contains(QStringLiteral("no run code")),
          "text that is no code is refused, plainly");
    QString damaged = code;
    damaged[code.size() / 2] = damaged[code.size() / 2] == QChar(0x4e00) ? QChar(0x4e01) : QChar(0x4e00);
    Read(codes, codes.readText(damaged, QStringLiteral("clipboard")));
    Check(refused.size() == 2 && codes.pending().isEmpty(), "a damaged code is refused");
    std::printf("     damaged: %s\n", qPrintable(refused.last().first().toString()));
    const QString binary = root + QStringLiteral("/picture.png");
    QFile picture(binary);
    if (!picture.open(QIODevice::WriteOnly)) {
        Check(false, "create the image drop fixture");
        return;
    }
    picture.write(QByteArray("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16));
    picture.close();
    Read(codes, codes.readFile(QUrl::fromLocalFile(binary)));
    Check(refused.size() == 3 && refused.last().first().toString().contains(QStringLiteral("picture.png")),
          "a dropped file that is not text is refused");
    const QString message = root + QStringLiteral("/message.txt");
    QFile text(message);
    if (!text.open(QIODevice::WriteOnly)) {
        Check(false, "create the message drop fixture");
        return;
    }
    text.write(("```\n" + code + "\n```\n").toUtf8());
    text.close();
    Check(Read(codes, codes.readFile(QUrl::fromLocalFile(message))) &&
                  codes.pending().value(QStringLiteral("source")) == QStringLiteral("message.txt"),
          "a dropped message.txt holding a code is read");
    codes.cancelPaste();
    // a dropped input script is named as one, not refused as a broken code
    const QString inputs = root + QStringLiteral("/my inputs.txt");
    QFile script(inputs);
    if (!script.open(QIODevice::WriteOnly)) {
        Check(false, "create the input script drop fixture");
        return;
    }
    script.write("0.00 press up\n1.20 steer -65536\n2.00 rel up\n");
    script.close();
    const auto refusedBefore = refused.size();
    Check(!codes.readFile(QUrl::fromLocalFile(inputs)) && refused.size() == refusedBefore + 1 &&
                  refused.last().first().toString().contains(QStringLiteral("is an input script")) &&
                  refused.last().first().toString().contains(QStringLiteral("Base input script")),
          "a dropped input script is not said to be a broken code");

    // a paste is read off the UI thread; canceling it drops what it reads
    pasted.clear();
    Check(codes.readText(code, QStringLiteral("clipboard")) && codes.reading(), "a paste is read off the UI thread");
    codes.cancelPaste();
    WaitFor([] { return false; }, 300);
    Check(!codes.reading() && pasted.isEmpty() && codes.pending().isEmpty(), "a canceled read shows nothing");
    // text longer than any code is refused at once
    Check(!codes.readText(QString(5 << 20, QLatin1Char(' ')) + code, QStringLiteral("clipboard")) &&
                  refused.last().first().toString().contains(QStringLiteral("too long")),
          "text longer than any code is refused at once");
    // a large map is built to check its run only when asked
    {
        share::RunCode large;
        large.map.map.collection = "Stadium";
        large.map.map.id = "LargeMapLargeMapLargeMap123";
        large.map.name = "Large";
        large.map.blocks.resize(share::kLargeShareMapBlocks + 1u);
        for (std::size_t index = 0u; index < large.map.blocks.size(); ++index) {
            large.map.blocks[index].name = "StadiumRoadMain";
            large.map.blocks[index].x = static_cast<std::uint8_t>(index % 32u);
            large.map.blocks[index].z = static_cast<std::uint8_t>(index / 32u % 32u);
            large.map.blocks[index].y = static_cast<std::uint8_t>(index / 1024u);
        }
        const share::ShareEncodeResult encoded = share::EncodeRunCode(large);
        Read(codes, codes.readText(QString::fromStdString(encoded.text), QStringLiteral("clipboard")));
        WaitFor([] { return false; }, 200);
        Check(codes.pending().value(QStringLiteral("check")).toMap().value(QStringLiteral("state")) ==
                      QStringLiteral("large") &&
                      codes.pending().value(QStringLiteral("check")).toMap().value(QStringLiteral("message"))
                              .toString().contains(QStringLiteral("16,385 blocks")),
              "a map of over 16,384 blocks waits to be asked before it is built");
        Check(codes.checkRun() &&
                      codes.pending().value(QStringLiteral("check")).toMap().value(QStringLiteral("state")) !=
                              QStringLiteral("large"),
              "Check starts its check");
        codes.cancelPaste();
    }
    // a crafted code naming a search this version lacks is refused, with its name
    {
        share::detail::Encoder encoder;
        share::detail::Coder coder(&encoder);
        share::detail::StringModel text;
        share::detail::BitModel hasSearch, idHashed;
        bool tooLong = false;
        coder.Direct(static_cast<std::uint32_t>(share::ShareCodeKind::Settings), 2u);
        coder.Bit(hasSearch, 1);
        coder.Bit(idHashed, 0);
        text.Code(coder, "teleport-search", 64u, &tooLong);
        const QString crafted = QString::fromStdString(share::PayloadToShareText(encoder.Finish()));
        Read(codes, codes.readText(crafted, QStringLiteral("clipboard")));
        Check(codes.pending().isEmpty() && refused.last().first().toString().contains(QStringLiteral("teleport-search")),
              "a settings code with a search this version lacks is refused");
        std::printf("     %s\n", qPrintable(refused.last().first().toString()));
    }
}

QString BaseEvaluation(SearchController *controller) {
    controller->evaluateBase();
    WaitFor([&] { return !controller->evaluatingBase(); }, 30000);
    return controller->baseEvaluationText();
}

qint64 PreviewEnd(viewer::RaceViewerController &viewer, const QString &packs, const QString &path,
                  std::optional<std::uint32_t> seed, const QString &script, int limitMs, QVector3D *position) {
    viewer.setValidationSeed(seed);
    viewer.setPreviewAfterInputsMs(-1);
    viewer.setSimulationHorizonMs(limitMs);
    viewer.setPreviewInputScript(script);
    viewer.loadMap(packs, path);
    // Long inputs stream partial trajectories. The preview exists well
    // before its final frame, even when loading the map has completed.
    const bool complete = WaitFor([&] {
        if (!viewer.loaded() || viewer.loading() ||
            !viewer.hasTrajectoryForRun(QStringLiteral("preview"))) return false;
        viewer.setSelectedRunId(QStringLiteral("preview"));
        return viewer.durationMs() >= viewer.simulationHorizonMs() || viewer.selectedRunFinishTime() >= 0.0;
    }, 40000);
    Check(complete, "the viewer simulated the input preview to its finish or horizon");
    if (!complete) return -1;
    *position = viewer.selectedRunPositionAt(static_cast<double>(viewer.durationMs()));
    return viewer.durationMs();
}

// What a run code's run does on its map without its seed.
std::optional<share::RunResult> WithoutSeed(const QString &packs, const share::RunCode &run) {
    QTemporaryDir maps;
    const share::RebuiltMap map = share::RebuildRunMap(run, maps.path().toStdString());
    const share::RunSimulation simulation =
            share::SimulateRun({packs.toStdString(), map.path, 0u}, run.inputs, run.result.timeMs + 2000u);
    if (!map.error.empty() || !simulation.error.empty()) return std::nullopt;
    return simulation.result;
}

QString State(ShareCodes &codes) {
    return codes.pending().value(QStringLiteral("check")).toMap().value(QStringLiteral("state")).toString();
}

// What a run code does until its run is open in a tab, and what the searches and
// the viewer of that tab make of it.
enum class RunCodeChecks { All, UntilOpened, Opened };

void TestRunCodes(const QString &packs, const QString &replay, RunCodeChecks checks) {
    AppPreferences::Instance().setPacksDirectory(packs);
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    ShareCodes &codes = Codes(tabs);
    QVariantMap plan;
    QObject::connect(&tabs, &TabManager::openReady, [&plan](const QVariantMap &value) { plan = value; });
    tabs.prepareOpen(replay);
    WaitFor([&] { return !plan.isEmpty(); }, 30000);
    tabs.openPrepared(plan, QStringLiteral("new"), false);
    TabSession *const replayTab = tabs.tabAt(0);
    Tas *const replayTas = replayTab->tas();

    QSignalSpy copied(&codes, &ShareCodes::copied);
    QSignalSpy failed(&codes, &ShareCodes::copyFailed);
    QElapsedTimer timer;
    timer.start();
    Check(codes.copyRunCodeOfTas(replayTas->id()) > 0 && codes.making() == 1, "Copy run code starts making it");
    WaitFor([&] { return !copied.isEmpty() || !failed.isEmpty(); }, 30000);
    const QString code = QGuiApplication::clipboard()->text();
    Check(copied.size() == 1 && code.startsWith(QStringLiteral("FT")) && codes.making() == 0,
          "the TAS's run code is on the clipboard");
    if (copied.isEmpty()) {
        if (!failed.isEmpty()) std::printf("     %s\n", qPrintable(failed.first().first().toString()));
        return;
    }
    std::printf("     %s (%.1f s)\n", qPrintable(copied.first().first().toMap().value("message").toString()),
                timer.elapsed() / 1000.0);
    const share::ParsedShareText own = share::ParseShareText(code.toStdString());
    Check(own.code.run && own.code.run->result.finished, "the code holds the run to its finish");

    const std::uint32_t seed = own.code.run ? own.code.run->validationSeed : 0u;
    const share::RunResult seeded = own.code.run ? own.code.run->result : share::RunResult{};
    const std::optional<share::RunResult> unseeded =
            own.code.run ? WithoutSeed(packs, *own.code.run) : std::nullopt;
    Check(seed != 0u && unseeded && *unseeded != seeded, "the run needs its seed: without it, it ends otherwise");
    if (!unseeded) return;
    std::printf("     seed %u: finish %u ms; without it: %s %u ms\n", seed, seeded.timeMs,
                unseeded->finished ? "finish" : "no finish by", unseeded->timeMs);

    const int tabsBefore = tabs.count();
    const QString maps = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/maps";
    QDir(maps).removeRecursively();
    Check(Read(codes, codes.pasteClipboard()) && codes.pending().value(QStringLiteral("kind")) == QStringLiteral("run"),
          "pasting it reads a run code");
    timer.restart();
    Check(WaitFor([&] { return State(codes) != QStringLiteral("checking"); }, 30000) &&
                  State(codes) == QStringLiteral("ready"),
          "the run is replayed on its map, built in memory, and reaches its result");
    std::printf("     checked in %.1f s: %s\n", timer.elapsed() / 1000.0,
                qPrintable(codes.pending().value("check").toMap().value("message").toString()));
    Check(!QDir(maps).exists() && tabs.count() == tabsBefore, "nothing is written or opened before the choice");
    const QVariantList offered = codes.pending().value(QStringLiteral("tases")).toList();
    Check(offered.size() == 1 && offered.first().toMap().value(QStringLiteral("sameStart")).toBool(),
          "the replay's TAS is offered: it starts from the same seed");
    // a TAS of the map that starts from another seed is no base to replace
    if (checks != RunCodeChecks::Opened) {
        Tas *const otherStart = tabs.findTas(tabs.newTasFromStart(replayTas->id(), QStringLiteral("Other start"), false));
        otherStart->setValidationSeed(seed + 1u);
        Read(codes, codes.pasteClipboard());
        WaitFor([&] { return State(codes) != QStringLiteral("checking"); }, 30000);
        QSignalSpy refused(&codes, &ShareCodes::pasteRefused);
        Check(codes.openRun(otherStart->id(), false) < 0 && refused.size() == 1 && otherStart->lineage().size() == 1,
              "a TAS of another seed is refused as the base to replace");

        // canceling a check
        Read(codes, codes.pasteClipboard());
        codes.cancelPaste();
        Check(codes.pending().isEmpty(), "a check is canceled");
        WaitFor([] { return false; }, 300);
    }

    Read(codes, codes.pasteClipboard());
    WaitFor([&] { return State(codes) != QStringLiteral("checking"); }, 30000);
    const int opened = codes.openRun(QStringLiteral("new"), true);
    TabSession *const codeTab = tabs.tabAt(opened);
    Check(codeTab != nullptr && codeTab->tas() != replayTas && codeTab->tas()->validationSeed() == seed &&
                  codeTab->tas()->mapKey() == replayTas->mapKey() &&
                  codeTab->tas()->lineage().first().toMap().value(QStringLiteral("kind")) == QStringLiteral("code") &&
                  QDir(maps).exists(),
          "opened as a new TAS on the rebuilt map, with the run's seed");
    if (codeTab == nullptr) return;
    Check(codeTab->controller()->validationSeed() == seed, "the tab's searches get the seed");

    // pasting the same code again offers that TAS, now of the same start
    if (checks != RunCodeChecks::Opened) {
        Read(codes, codes.pasteClipboard());
        WaitFor([&] { return State(codes) != QStringLiteral("checking"); }, 30000);
        bool sameOffered = false;
        for (const QVariant &tas : codes.pending().value(QStringLiteral("tases")).toList())
            sameOffered |= tas.toMap().value(QStringLiteral("id")) == codeTab->tas()->id() &&
                    tas.toMap().value(QStringLiteral("sameStart")).toBool();
        Check(sameOffered, "the code's own TAS is offered as a base to replace");
        codes.cancelPaste();
    }
    if (checks == RunCodeChecks::UntilOpened) return;

    // a search's judgment of the base
    const QString horizon = QString::number((seeded.timeMs / 10u + 100u) * 10u);
    SearchController *const search = codeTab->controller();
    search->setSimulationBackendId(QStringLiteral("optimized-cpu"));
    search->setEvaluationTargetId(QStringLiteral("precise-finish-time"));
    search->setSimulationHorizonMs(horizon);
    const QString withSeed = BaseEvaluation(search);
    codeTab->tas()->setValidationSeed(std::nullopt);
    const QString withoutSeed = BaseEvaluation(search);
    codeTab->tas()->setValidationSeed(seed);
    std::printf("     search with the seed: %s\n     without: %s\n",
                qPrintable(withSeed.section('\n', 1, 1)), qPrintable(withoutSeed.section('\n', 1, 1)));
    // the score: the precise finish time in ns
    const auto finishMs = [](const QString &text) {
        const QRegularExpressionMatch match = QRegularExpression(QStringLiteral("Score: ([0-9.e+]+)")).match(text);
        return match.hasMatch() ? static_cast<qint64>(match.captured(1).toDouble() / 1e6) : -1;
    };
    Check(finishMs(withSeed) == seeded.timeMs, "the search finishes the run as the code says");
    Check(withoutSeed != withSeed, "without its seed the search's run ends otherwise");

    // the viewer: the tab's (the code's run with its seed), and one without the seed
    Check(WaitFor([&] { return codeTab->viewer()->loaded() && !codeTab->viewer()->loading(); }, 30000) &&
                  codeTab->viewer()->loadedValidationSeed() == seed,
          "the tab's viewer loaded its map with the seed");
    const QString inputs = codeTab->tas()->baseScript();
    const int limit = static_cast<int>(seeded.timeMs + 5000u);
    QVector3D seededEnd, unseededEnd;
    const qint64 seededMs = PreviewEnd(*codeTab->viewer(), packs, codeTab->tas()->scenarioPath(), seed, inputs,
                                       limit, &seededEnd);
    viewer::RaceViewerController withoutSeedViewer;
    const qint64 unseededMs = PreviewEnd(withoutSeedViewer, packs, codeTab->tas()->scenarioPath(), std::nullopt,
                                         inputs, limit, &unseededEnd);
    std::printf("     viewer: %lld ms with the seed, %lld ms without\n", static_cast<long long>(seededMs),
                static_cast<long long>(unseededMs));
    Check(seededMs == seeded.timeMs, "the tab's viewer plays the run to the code's finish");
    Check(unseededMs != seededMs, "without the seed the viewer plays another run");

    // FT_SEARCH_BACKEND=cuda (or hip, multi-threaded-cpu): a search on that
    // backend for the most speed at 3 s from steering before 2.5 s; its best,
    // judged again on the CPU from the TAS's seed, scores what the search
    // said. A search without the seed does not.
    if (const QString backend = qEnvironmentVariable("FT_SEARCH_BACKEND"); !backend.isEmpty()) {
        const auto searchBest = [&](std::optional<std::uint32_t> withSeed, QString *inputs) {
            codeTab->tas()->setValidationSeed(withSeed);
            search->setSimulationBackendId(backend);
            search->setEvaluationTargetId(QStringLiteral("velocity"));
            search->setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("3000"));
            search->setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("3000"));
            search->setSimulationHorizonMs(QStringLiteral("3000"));
            while (search->modifierPasses().size() > 1) search->removeModifierPass(search->modifierPasses().size() - 1);
            search->setModifierPassId(0, QStringLiteral("random-steering"));
            search->setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("0"));
            search->setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("2500"));
            search->setModifierPassEnabled(0, true);
            if (!search->canStart()) {
                std::printf("     %s can't start: %s\n", qPrintable(backend), qPrintable(search->validationMessage()));
                return -1.0;
            }
            search->startSearch();
            WaitFor([&] { return search->liveRow().value(QStringLiteral("improvements")).toULongLong() > 0u; }, 20000);
            const QVariantMap row = search->liveRow();
            *inputs = search->bestInputsText();
            search->stopSearch();
            WaitFor([&] { return !search->running(); }, 20000);
            if (inputs->isEmpty()) *inputs = search->bestInputsText();
            std::printf("     %s search %s the seed: %llu improvements, best %.9f m/s, %.0f attempts (%s)\n",
                        qPrintable(backend), withSeed ? "with" : "without",
                        row.value(QStringLiteral("improvements")).toULongLong(), row.value(QStringLiteral("score")).toDouble(),
                        search->attemptCount(), qPrintable(search->statusText()));
            return row.value(QStringLiteral("improvements")).toULongLong() > 0u ? row.value(QStringLiteral("score")).toDouble()
                                                                               : -1.0;
        };
        // the inputs judged on the CPU from the code's seed
        const auto cpuScore = [&](const QString &inputs) {
            codeTab->tas()->setValidationSeed(seed);
            search->keepInputs(inputs, {{QStringLiteral("search"), QStringLiteral("best")}});
            const QString text = BaseEvaluation(search);
            const QRegularExpressionMatch match = QRegularExpression(QStringLiteral("Score: ([0-9.e+-]+)")).match(text);
            return match.hasMatch() ? match.captured(1).toDouble() : -2.0;
        };
        QString seededBest, unseededBest;
        const double seededScore = searchBest(seed, &seededBest);
        const double seededCpu = seededBest.isEmpty() ? -3.0 : cpuScore(seededBest);
        const double unseededScore = searchBest(std::nullopt, &unseededBest);
        const double unseededCpu = unseededBest.isEmpty() ? -3.0 : cpuScore(unseededBest);
        std::printf("     on the CPU from the seed: %.9f and %.9f m/s\n", seededCpu, unseededCpu);
        Check(seededScore > 0.0 && std::abs(seededCpu - seededScore) < 1e-9 * seededScore,
              "a search on that backend runs from the code's seed: the CPU agrees with its best");
        Check(unseededScore > 0.0 && std::abs(unseededCpu - unseededScore) > 1e-9 * unseededScore,
              "a search there without the seed finds runs that end otherwise from it");
    }
}

// The app closed while a run is simulated to make its code, and another to
// check a pasted one: both end, instead of being simulated to their end.
void TestCloseWhileSimulating(const QString &packs, const QString &replay) {
    AppPreferences::Instance().setPacksDirectory(packs);
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    ShareCodes &codes = Codes(tabs);
    QVariantMap plan;
    QObject::connect(&tabs, &TabManager::openReady, [&plan](const QVariantMap &value) { plan = value; });
    tabs.prepareOpen(replay);
    WaitFor([&] { return !plan.isEmpty(); }, 30000);
    const QString tas = tabs.tabAt(tabs.openPrepared(plan, QStringLiteral("new"), false))->tas()->id();
    QSignalSpy made(&codes, &ShareCodes::runCodeReady);
    codes.runCodeOfTas(tas);
    WaitFor([&] { return !made.isEmpty(); }, 30000);
    const QString code = made.isEmpty() ? QString() : made.first().at(1).toString();
    Check(!code.isEmpty(), "a run code to paste");
    if (code.isEmpty()) return;

    if (QThreadPool::globalInstance()->maxThreadCount() < 4) QThreadPool::globalInstance()->setMaxThreadCount(4);
    forevertas::tests::ThreadLatch latch({"making a run code", "checking a run code"}, 60000);
    QSignalSpy failed(&codes, &ShareCodes::copyFailed);
    Check(codes.copyRunCodeOfTas(tas) > 0 && Read(codes, codes.readText(code)), "a code being made, another read");
    if (State(codes) == QStringLiteral("large")) codes.checkRun();
    Check(WaitFor([&] { return latch.reached("making a run code") && latch.reached("checking a run code"); }, 30000),
          "both runs are about to be simulated");
    tabs.requestShutdown();
    latch.release();
    Check(WaitFor([&] {
              return latch.reached("a run code canceled") && latch.reached("a run code's check canceled");
          }, 30000) && !latch.reached("a run code made") && !latch.reached("a run code checked"),
          "closing the app ends both");
    Check(WaitFor([&] { return codes.making() == 0; }, 10000) && failed.isEmpty(), "without a message about it");
    Check(QThreadPool::globalInstance()->waitForDone(30000), "no background task is left to wait for");
}

// A map that differs from a TAS's only in a race rule (a lap race of two
// laps) is another map: the same inputs run otherwise on it, so a run code
// of it is neither filed under the TAS's map nor offered as the TAS's base.
void TestLapRaceVariant(const QString &packs, const QString &replay) {
    namespace fvx = forevervalidator::experimental;
    AppPreferences::Instance().setPacksDirectory(packs);
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    ShareCodes &codes = Codes(tabs);
    QVariantMap plan;
    QObject::connect(&tabs, &TabManager::openReady, [&plan](const QVariantMap &value) { plan = value; });
    tabs.prepareOpen(replay);
    WaitFor([&] { return !plan.isEmpty(); }, 30000);
    const int index = tabs.openPrepared(plan, QStringLiteral("new"), true);
    Tas *const original = index >= 0 ? tabs.tabAt(index)->tas() : nullptr;
    Check(original != nullptr, "the replay opens as a TAS");
    if (original == nullptr) return;

    const std::string replayPath = replay.toStdString();
    auto bytes = ReadReplayFileUtf8(replayPath, forevervalidator::ReplayIdentity{replayPath});
    Check(static_cast<bool>(bytes), "the replay reads");
    if (!bytes) return;
    auto content = fvx::ReadScenarioContent({bytes.Value().data(), bytes.Value().size()});
    Check(static_cast<bool>(content), "the replay's map content");
    if (!content) return;
    fvx::ChallengeContent variant = content.Value().challenge;
    variant.isLapRace = true;
    variant.lapCount = 2u;
    QTemporaryDir folder;
    const QString variantPath = folder.path() + QStringLiteral("/variant.Challenge.Gbx");
    const forevervalidator::AssetBytes written = fvx::WriteChallengeGbx(variant);
    QFile file(variantPath);
    if (!file.open(QIODevice::WriteOnly)) {
        Check(false, "write the lap race variant");
        return;
    }
    file.write(reinterpret_cast<const char *>(written.data()), static_cast<qint64>(written.size()));
    file.close();

    const std::string script = original->baseScript().toStdString();
    const std::uint32_t horizon = content.Value().raceTimeMs.value_or(60000u) + 2000u;
    const share::MadeRunCode same = share::MakeRunCode({packs.toStdString(), replayPath, std::nullopt}, script, horizon);
    const share::MadeRunCode lapped = share::MakeRunCode(
            {packs.toStdString(), variantPath.toStdString(), content.Value().validationSeed}, script, horizon);
    Check(same.error.empty() && lapped.error.empty() && same.run.result.finished && !lapped.run.result.finished,
          "the same inputs finish on the map and not on its lap race variant");
    std::printf("     on the map: %s %u ms; on the lap race: %s %u ms, %u checkpoints\n",
                same.run.result.finished ? "finish" : "no finish by", same.run.result.timeMs,
                lapped.run.result.finished ? "finish" : "no finish by", lapped.run.result.timeMs,
                lapped.run.result.checkpoints);
    if (!same.error.empty() || !lapped.error.empty()) return;

    const int lineage = original->lineage().size();
    Read(codes, codes.readText(QString::fromStdString(lapped.text), QStringLiteral("clipboard")));
    Check(WaitFor([&] { return State(codes) != QStringLiteral("checking"); }, 30000) &&
                  State(codes) == QStringLiteral("ready"),
          "the variant's run code checks");
    bool offered = false;
    for (const QVariant &tas : codes.pending().value(QStringLiteral("tases")).toList())
        offered |= tas.toMap().value(QStringLiteral("id")) == original->id();
    Check(codes.pending().value(QStringLiteral("mapKey")).toString() != original->mapKey() &&
                  !codes.pending().value(QStringLiteral("knownMap")).toBool() && !offered,
          "the lap race variant is another map: the TAS isn't offered");
    QSignalSpy refused(&codes, &ShareCodes::pasteRefused);
    Check(codes.openRun(original->id(), false) < 0 && refused.size() == 1 && original->lineage().size() == lineage,
          "the TAS's base can't be replaced by the variant's run");
    const int opened = codes.openRun(QStringLiteral("new"), true);
    Check(opened >= 0 && tabs.tabAt(opened)->tas()->mapKey() != original->mapKey(),
          "opened as a new TAS, filed under its own map");

    // the map's own run code is offered as the TAS's base
    Read(codes, codes.readText(QString::fromStdString(same.text), QStringLiteral("clipboard")));
    WaitFor([&] { return State(codes) != QStringLiteral("checking"); }, 30000);
    offered = false;
    for (const QVariant &tas : codes.pending().value(QStringLiteral("tases")).toList())
        offered |= tas.toMap().value(QStringLiteral("id")) == original->id() &&
                tas.toMap().value(QStringLiteral("sameStart")).toBool();
    Check(codes.pending().value(QStringLiteral("mapKey")).toString() == original->mapKey() && offered,
          "the map's own run code is offered as the TAS's base");
    codes.cancelPaste();
}

}  // namespace

int main(int argc, char **argv) {
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("ShareCodesTests"));
    QStandardPaths::setTestModeEnabled(true);
    AppSettings::Instance().clear();
    QTemporaryDir root;
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
    // --variant PACKS REPLAY: a map and its lap race variant only
    if (argc >= 4 && std::strcmp(argv[1], "--variant") == 0) {
        TestLapRaceVariant(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]));
        std::printf("%s\n", failures == 0 ? "PASS" : "FAILED");
        return failures == 0 ? 0 : 1;
    }
    // PACKS REPLAY... [until-opened|opened]: the run code of a map; a last word for half of its checks
    RunCodeChecks checks = RunCodeChecks::All;
    if (const std::string last = argv[argc - 1]; argc >= 4 && (last == "until-opened" || last == "opened")) {
        checks = last == "opened" ? RunCodeChecks::Opened : RunCodeChecks::UntilOpened;
        --argc;
    }
    // (folders of their own: the tabs one leaves would open in the next)
    if (checks != RunCodeChecks::Opened) {
        for (const auto test : {TestSetupsNeverLost, TestSetupPlaceMap}) {
            QTemporaryDir own;
            qputenv("FOREVERTAS_AUTORESTARTS_ROOT", own.path().toUtf8());
            test();
        }
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
        TestSettingsCodes(root.path());
    }
    if (argc >= 3) {
        // a replay whose race starts from a seed of its own
        QString replay;
        for (int index = 2; index < argc && replay.isEmpty(); ++index) {
            const std::string path = argv[index];
            auto bytes = ReadReplayFileUtf8(path, forevervalidator::ReplayIdentity{path});
            if (!bytes) continue;
            auto content = forevervalidator::experimental::ReadScenarioContent(
                    {bytes.Value().data(), bytes.Value().size()});
            if (content && content.Value().replay && content.Value().validationSeed != 0u)
                replay = QString::fromLocal8Bit(argv[index]);
        }
        if (replay.isEmpty()) replay = QString::fromLocal8Bit(argv[2]);
        QTemporaryDir mapRoot;
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", mapRoot.path().toUtf8());
        if (!replay.isEmpty()) TestRunCodes(QString::fromLocal8Bit(argv[1]), replay, checks);
        QTemporaryDir closeRoot;
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", closeRoot.path().toUtf8());
        if (!replay.isEmpty() && checks != RunCodeChecks::Opened)
            TestCloseWhileSimulating(QString::fromLocal8Bit(argv[1]), replay);
    }
    std::printf("%s\n", failures == 0 ? "PASS" : "FAILED");
    return failures == 0 ? 0 : 1;
}
