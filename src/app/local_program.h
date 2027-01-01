#pragma once
// Compound spoken requests -> one program of typed steps, applied all or nothing.
//
// "set a box target 5m in front of the car, 5m by 2m, and set the timeframe to
// 6.3s to 7s, oh and the car must be travelling upwards" becomes
//   target box · box_place ahead 5 · box_size 5 x 2 · window 6.3..7 · condition car.velocity.y > 0
//
// Stages: (1) repair the transcript (fillers, restarts, repetitions, self-
// corrections "5 m, no, 6 m": the later wins), (2) split it into clauses,
// (3) understand each clause (box target, placement, size, window, condition,
// or one catalog command through ParseLocalIntent), (4) bind the clauses into
// one program. Any clause not understood: no program, and the problem says
// which part. The caller validates every step against the live app and
// applies them as one undo step.
#include "app/local_intent.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <optional>

namespace forevertas::app {

struct LocalProgramStep {
    QString kind;               // target, box_place, box_size, window, condition, command
    QJsonObject fields;         // the step's values (see ProgramStepJson)
    std::optional<LocalIntent> command;  // kind == command
};

struct LocalProgram {
    QList<LocalProgramStep> steps;
};

// A program of two or more steps, or one step that is not a single catalog
// command (a box placement, a size, a window, a condition). nullopt with a
// problem when any part is not understood or the request is retracted.
// `single`: when what was said is one command restated or wrapped in statements ("previous tab, uh,
// go back one tab", "i m done here, close this tab"), that command (the result is then empty).
std::optional<LocalProgram> ParseLocalProgram(const QString &spoken, QString &problem, std::optional<LocalIntent> *single = nullptr);

// ForeverTAS applies a program's setup steps first, then its one changing command, then its views. For steps in the
// order they were said: why that order would change what the request does (empty when it does not). "Go to 5 seconds,
// then put a box in front of the car" would place the box at the old position; "clear the conditions and require
// speed above 200" would clear the new condition too. Such a request is refused, never applied in another order.
QString LocalProgramOrderProblem(const QList<LocalProgramStep> &said);
// `problem` (from ParseLocalProgram) is one of those reasons: the parts were all understood, only their order is wrong.
bool IsLocalProgramOrderProblem(const QString &problem);

// The repaired transcript (stage 1), for tests and tools.
QString RepairSpoken(const QString &spoken);

// One step as JSON: {"step":kind, ...fields}; a command step carries its
// "route" and the intent's arguments (tools add the probe's fields).
QJsonObject ProgramStepJson(const LocalProgramStep &step);

}  // namespace forevertas::app
