// The app's check of voice module answers (voice-interface 5): what may run.
#include "app/action_surface.h"
#include "app/voice_answer_check.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>

#include <iostream>

using namespace forevertas::app;

namespace {
int failures = 0;
void Check(bool ok, const QString &what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what.toStdString() << "\n";
    }
}
QJsonObject J(const char *text) { return QJsonDocument::fromJson(QByteArray(text)).object(); }
const QJsonObject kRequest = J(R"({"interface":1,"id":"r-1","context_revision":7,"transcript":"x","final":true,
  "context":{"tabs":[{"id":"t1","name":"speed","index":1,"shown":true}],"viewer.loaded":true}})");
QJsonObject Program(const char *steps) {
    auto a = J(R"({"interface":1,"id":"r-1","context_revision":7,"kind":"program"})");
    a.insert("steps", QJsonDocument::fromJson(QByteArray(steps)).array());
    return a;
}
bool Ok(const QJsonObject &answer, qint64 revision = 7) { return CheckVoiceAnswer(answer, kRequest, revision, AppAnswerRules()).ok; }
}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const char *boxProgram = R"([{"capability":"setup.box_target","args":{}},
        {"capability":"setup.box_place","args":{"ahead_m":5,"up_m":0}},
        {"capability":"setup.box_size","args":{"length_m":5,"width_m":2}},
        {"capability":"setup.input_window","args":{"from_ms":6300,"to_ms":7000}},
        {"capability":"setup.condition","args":{"expr":"car.velocity.y > 0"}}])";
    Check(Ok(Program(boxProgram)), "the box program of voice-interface 5.2");
    Check(!Ok(Program(boxProgram), 8), "a changing program for an older app state is refused");
    Check(!Ok(Program(R"([])")), "no steps");
    Check(!Ok(Program(R"([{"capability":"app.format_disk","args":{}}])")), "an unknown capability");
    Check(!Ok(Program(R"([{"capability":"setup.box_place","args":{"up_m":1}}])")), "a missing required argument");
    Check(!Ok(Program(R"([{"capability":"setup.box_place","args":{"ahead_m":5,"shell":"rm"}}])")), "an unknown argument");
    Check(!Ok(Program(R"([{"capability":"setup.box_place","args":{"ahead_m":"5"}}])")), "a number given as text");
    // Where the box goes and how a window is formed are the program runner's rules (today's messages), not the check's.
    Check(Ok(Program(R"([{"capability":"setup.box_place","args":{"ahead_m":5,"left_m":2}}])")), "left/right placement is the runner's to refuse");
    Check(!Ok(Program(R"([{"capability":"setup.box_size","args":{"length_m":0,"width_m":2}}])")), "a zero size");
    Check(Ok(Program(R"([{"capability":"setup.input_window","args":{"from_ms":7000,"to_ms":6300}}])")), "a reversed window is the runner's to refuse");
    Check(Ok(Program(R"([{"capability":"setup.input_window","args":{"from_ms":6305,"to_ms":7000}}])")), "the 10 ms grid is the runner's to check");
    Check(!Ok(Program(R"([{"capability":"setup.input_window","args":{"from_ms":6.5,"to_ms":7000}}])")), "a fractional time");
    Check(!Ok(Program(R"([{"capability":"setup.condition","args":{"expr":""}}])")), "an empty condition");
    Check(!Ok(Program(R"([{"capability":"setup.box_target","args":[]}])")), "args not an object");
    {
        QJsonArray many;
        for (int i = 0; i < 17; ++i) many.append(QJsonObject{{"capability", "setup.box_target"}, {"args", QJsonObject{}}});
        auto a = Program("[]");
        a["steps"] = many;
        Check(!Ok(a), "17 steps");
    }
    // Today's actions: one codec object as args (interface 1), at most one change per request.
    Check(Ok(Program(R"([{"capability":"viewer.seek","args":{"action":"Seek"}}])")), "an action with codec args");
    Check(!Ok(Program(R"([{"capability":"viewer.seek","args":"seek"}])")), "codec args that are not an object");
    Check(!Ok(Program(R"([{"capability":"search.start","args":{}},{"capability":"search.stop","args":{}}])")),
          "two changing actions in one request");
    Check(Ok(Program(R"([{"capability":"setup.box_target","args":{}},{"capability":"search.start","args":{}}])")),
          "setup steps plus one change");
    // A registered decoder (the app registers cc-engine's codec) has the last word on codec args.
    SetVoiceArgsDecoder(QStringLiteral("local_voice_codec/1"), [](const QString &, const QJsonObject &args) {
        return args.contains(QStringLiteral("action")) ? QString() : QStringLiteral("does not decode");
    });
    Check(Ok(Program(R"([{"capability":"viewer.seek","args":{"action":"Seek"}}])")), "decodable codec args");
    Check(!Ok(Program(R"([{"capability":"viewer.seek","args":{"x":1}}])")), "codec args the decoder refuses");
    SetVoiceArgsDecoder(QStringLiteral("local_voice_codec/1"), nullptr);
    // Members: typed arguments from Qt's metadata.
    Check(Ok(Program(R"([{"capability":"app.viewer.set_playback_speed","args":{"value":0.5}}])")), "a member with its typed arg");
    Check(!Ok(Program(R"([{"capability":"app.viewer.set_playback_speed","args":{"value":"fast"}}])")), "a member with a wrong type");

    // Answers that are not programs.
    Check(Ok(J(R"({"interface":1,"id":"r-1","context_revision":7,"kind":"refuse","reason":"Hypothetical."})")), "refuse");
    Check(Ok(J(R"({"interface":1,"id":"r-1","context_revision":7,"kind":"none"})")), "none");
    Check(Ok(J(R"({"interface":1,"id":"r-1","context_revision":7,"kind":"refuse","reason":"x"})"), 9), "a stale refuse is harmless");
    Check(!Ok(J(R"({"interface":1,"id":"r-2","context_revision":7,"kind":"none"})")), "another request's answer");
    Check(!Ok(J(R"({"interface":2,"id":"r-1","context_revision":7,"kind":"none"})")), "another interface");
    Check(!Ok(J(R"({"interface":1,"id":"r-1","context_revision":7,"kind":"run_shell"})")), "an unknown kind");
    Check(Ok(J(R"({"interface":1,"id":"r-1","context_revision":7,"kind":"bind","intents":[{"action":"Seek"}]})")), "bind");
    Check(!Ok(J(R"({"interface":1,"id":"r-1","context_revision":7,"kind":"bind","intents":[]})")), "a bind with no intents");
    Check(!Ok(J(R"({"interface":1,"id":"r-1","context_revision":7,"kind":"bind","intents":["seek"]})")), "a bind intent that is not an object");
    Check(Ok(J(R"({"interface":1,"id":"r-1","context_revision":7,"kind":"clarify","question_id":"q1","question":"Which box?",
        "options":[{"label":"5 m ahead","steps":[{"capability":"setup.box_place","args":{"ahead_m":5}}]}]})")), "clarify");
    Check(!Ok(J(R"({"interface":1,"id":"r-1","context_revision":7,"kind":"clarify","question_id":"q1","question":"?",
        "options":[{"label":"x","steps":[{"capability":"nope","args":{}}]}]})")), "a clarify option that would not pass");
    Check(!Ok(J(R"({"interface":1,"id":"r-1","context_revision":7,"kind":"clarify","options":[]})")), "a clarify without question");

    std::cout << "voice answer check " << (failures ? "FAILED" : "passed") << "\n";
    return failures ? 1 : 0;
}
