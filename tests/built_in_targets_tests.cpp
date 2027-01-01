// The custom targets that come with the app: each kind's script compiles for
// every engine, and the app keeps their names and inputs. (A target's own
// scores are tested beside its entry: tests/entry_target_tests.cpp for Entry
// time + speed.)
#include "app/script_bank.h"
#include "conditions/condition_program.h"
#include "evaluators/built_in_targets.h"
#include "evaluators/scripted_target_evaluator.h"

#include <QCoreApplication>
#include <QStandardPaths>

#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace forevertas;

void Check(bool okay, const std::string &why) {
    if (!okay) throw std::runtime_error(why);
}

void TestScripts() {
    Check(FindBuiltInTarget("") == nullptr && FindBuiltInTarget("Not a built-in target") == nullptr, "another name is not one");
    for (const BuiltInTarget &target : BuiltInTargets()) {
        Check(!target.kinds.empty() && !target.description.empty(), target.name + " has no script or description");
        for (std::size_t index = 0u; index < target.kinds.size(); ++index) {
            const auto &each = target.kinds[index];
            std::size_t kind = target.kinds.size();
            Check(FindBuiltInTarget(QString::fromStdString(each.name).toUpper().toStdString(), &kind) == &target && kind == index,
                  each.name + " is not found by name");
            auto settings = DefaultScriptedTargetOptionSettings();
            settings["script"] = each.script;
            // (a map with the box a trigger input names by default)
            ConditionTrigger box;
            box.name = "Box 1";
            box.sizeX = box.sizeY = box.sizeZ = 4.0;
            settings["triggers"] = EncodeConditionTriggers({box});
            const auto error = ValidateScriptedTargetOptionSettings(settings, 10u);
            Check(!error, each.name + ": " + error.value_or(""));
            // (it throws for a script too long for the GPU engines)
            Check(!BuildCudaScriptedTargetEvaluator(settings, 10u).objectives.empty(), each.name + " does not run on a GPU");
        }
    }
}

void TestBank() {
    auto &bank = app::ScriptBank::Instance();
    const QString target = QStringLiteral("target");
    const auto listed = bank.builtInTargets();
    Check(listed.size() == static_cast<qsizetype>(BuiltInTargets().size()), "the built-in targets are listed");
    for (qsizetype row = 0; row < listed.size(); ++row) {
        const BuiltInTarget &expected = BuiltInTargets()[static_cast<std::size_t>(row)];
        const QString name = QString::fromStdString(expected.kinds.front().name);
        const QVariantMap item = bank.item(target, name.toLower());
        const QString script = item.value(QStringLiteral("script")).toString();
        Check(item.value(QStringLiteral("builtIn")).toString() == QString::fromStdString(expected.name) &&
              bank.headerName(script) == name && listed.at(row).toMap().value(QStringLiteral("script")).toString() == script,
              "a script names its built-in target");
        const auto values = bank.inputValues(script, item.value(QStringLiteral("inputs")).toList());
        Check(values.size() == static_cast<qsizetype>(expected.inputs.size()), "its inputs are listed");
        for (const auto &value : values)
            Check(!value.toMap().value(QStringLiteral("value")).toString().isEmpty() &&
                  !value.toMap().value(QStringLiteral("label")).toString().isEmpty(), "its inputs show their values and labels");
        if (!expected.inputs.empty() && expected.kinds.size() > 1u) {
            const QString changed = bank.setLet(script, QString::fromStdString(expected.inputs.front().let), QStringLiteral("1.5"));
            const QString other = bank.withBuiltInKind(changed, QString::fromStdString(expected.kinds[1].name));
            Check(bank.headerName(other) == QString::fromStdString(expected.kinds[1].name) &&
                  other.contains(QStringLiteral("= 1.5")) && bank.withBuiltInKind(other, name) == changed,
                  "another kind keeps the inputs");
        }
        Check(bank.withBuiltInKind(script, QStringLiteral("Mine")) == script, "an unknown kind changes nothing");
        bank.save(target, name, QStringLiteral("max car.y"), {});
        Check(bank.targets().isEmpty() && bank.item(target, name).value(QStringLiteral("script")).toString() == script,
              "nothing is saved under a built-in target's name");
        bank.save(target, QStringLiteral("My target"), script, {});
        Check(bank.targets().size() == 1 && !bank.item(target, QStringLiteral("My target")).contains(QStringLiteral("builtIn")),
              "a copy is saved under its own name");
        bank.remove(target, QStringLiteral("My target"));
        Check(bank.item(QStringLiteral("condition"), name).isEmpty(), "it is no condition");
    }
    const QString own = QStringLiteral("max car.speed");
    Check(bank.withBuiltInKind(own, QStringLiteral("Mine")) == own && bank.builtInKindId(own, QStringLiteral("Mine")).isEmpty(),
          "a script of one's own is no built-in target");
    // Entry time + speed: a list of boxes and shapes and a slider, also in a copy.
    const QString name = QStringLiteral("Entry time + speed");
    const QVariantMap entry = bank.item(target, name);
    const QString entryScript = entry.value(QStringLiteral("script")).toString();
    const auto inputs = bank.inputValues(entryScript, entry.value(QStringLiteral("inputs")).toList());
    Check(bank.builtInKindId(entryScript, name) == QStringLiteral("entry_time_speed") && inputs.size() == 2 &&
          inputs[0].toMap().value(QStringLiteral("as")).toString() == QStringLiteral("trigger") &&
          inputs[0].toMap().value(QStringLiteral("value")).toString() == QStringLiteral("box1") &&
          inputs[1].toMap().value(QStringLiteral("as")).toString() == QStringLiteral("slider") &&
          inputs[1].toMap().value(QStringLiteral("max")).toString() == QStringLiteral("1"), "the entry target's inputs");
    const auto draft = bank.draftInputs(entryScript, entry.value(QStringLiteral("inputs")).toList());
    Check(draft.front().toMap().value(QStringLiteral("named")).toBool() && bank.inputsOf(draft).size() == 2,
          "a copy keeps the box or shape as an input");
    Check(!bank.draftInputs(QStringLiteral("let a = 5\nlet b = car.y\nlet c = (1, 2, 3)"), {}).at(0).toMap().value(QStringLiteral("named")).toBool(),
          "a number is not a name");
}
}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("ForeverTASTests"));
    app.setApplicationName(QStringLiteral("BuiltInTargets"));
    QStandardPaths::setTestModeEnabled(true);
    try {
        TestScripts();
        TestBank();
    } catch (const std::exception &error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
