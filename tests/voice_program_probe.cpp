// program_probe: stdin JSONL {"transcript": ...} -> {"program":[steps]} or {"error": ...}.
// Command steps carry the intent probe's fields (route, arg, integer, ...).
#include "app/local_intent.h"
#include "app/local_program.h"
#include "app/local_pass_window.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextStream>
using namespace forevertas::app;
static QJsonObject Event(const ReplayEventReference &e) {
    return QJsonObject{{"kind", int(e.kind)}, {"number", e.number}, {"offset", e.offsetMs}};
}
static QJsonObject Intent(const LocalIntent &v) {
    QJsonObject r;
    r["step"] = "command";
    r["route"] = LocalActionId(v.action);
    r["effect"] = int(LocalActionEffect(v.action));
    r["arg"] = v.argument;
    r["followup"] = int(v.replayFollowup);
    r["compare_ref"] = int(v.pickupReference);
    r["integer"] = v.integer;
    r["rate"] = v.rate; r["option_value"] = v.optionValue;
    r["predicate"] = QJsonArray{int(v.predicate.channel), int(v.predicate.access)};
    if (v.replayEvent) { r["event"] = Event(*v.replayEvent); r.remove("arg"); }
    if (v.replayChoice) r["choice"] = *v.replayChoice;
    if (v.openedReplaySeek) r["dependent_open_seek"] = Event(*v.openedReplaySeek);
    return r;
}
int main() {
    QTextStream in(stdin), out(stdout);
    while (!in.atEnd()) {
        const auto text = QJsonDocument::fromJson(in.readLine().toUtf8()).object()["transcript"].toString();
        QString problem;
        QJsonObject r;
        if (const auto program = ParseLocalProgram(text, problem)) {
            QJsonArray steps;
            for (const auto &s : program->steps) steps.append(s.kind == "command" && s.command ? Intent(*s.command) : ProgramStepJson(s));
            r["program"] = steps;
        } else if (QString why; const auto one = ParseLocalIntent(text, why)) {
            r["program"] = QJsonArray{Intent(*one)};
        } else {
            r["error"] = problem;
        }
        r["repaired"] = RepairSpoken(text);
        out << QJsonDocument(r).toJson(QJsonDocument::Compact) << Qt::endl;
    }
}
