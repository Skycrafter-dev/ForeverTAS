#include "app/local_voice_decision.h"

#include "app/local_beam_choices.h"
#include "app/local_nbest.h"
#include "app/local_clarification.h"
#include "app/local_language.h"
#include "app/local_number_normalizer.h"
#include "app/local_voice_codec.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace forevertas::app {

namespace {

using A = LocalAction;

const QString kProposal = QStringLiteral("Not sure I heard that correctly. Check the text before pressing Enter.");
const QString kNoPlan = QStringLiteral("No clear complete plan. Nothing applied.");
const QString kApplyPlan = QStringLiteral("search.apply_plan");
const QString kApplyPlanIfBasic = QStringLiteral("search.apply_plan_if_basic_v1");

QJsonObject intentStep(const LocalIntent &intent)
{
    return QJsonObject{{"capability", VoiceCapabilityName(intent.action)}, {"args", EncodeLocalIntent(intent)}};
}

QJsonObject program(const QJsonArray &steps) { return QJsonObject{{"kind", "program"}, {"steps", steps}}; }
QJsonObject intentAnswer(const LocalIntent &intent) { return program(QJsonArray{intentStep(intent)}); }
QJsonObject planAnswer(const LocalSearchPlan &plan)
{
    return program(QJsonArray{QJsonObject{{"capability", kApplyPlan}, {"args", EncodeLocalSearchPlan(plan)}}});
}
QJsonObject programAnswer(const LocalProgram &p)
{
    QJsonArray steps;
    for (const LocalProgramStep &s : p.steps) steps.append(EncodeLocalProgramStep(s));
    return program(steps);
}
QJsonObject clarify(const QString &question)
{
    return QJsonObject{{"kind", "clarify"}, {"question", question}, {"options", QJsonArray{}}};
}
QJsonObject refuse(const QString &reason, const char *status)
{
    return QJsonObject{{"kind", "refuse"}, {"reason", reason}, {"status_hint", QLatin1String(status)}};
}
QJsonObject proposal() { return QJsonObject{{"kind", "none"}, {"reason", kProposal}, {"status_hint", "proposal"}}; }

// The catalog command that shares the most words with what was said (at least two that carry meaning), or "".
QString closestCommand(const QString &text)
{
    static const QSet<QString> stop{"the", "a", "an", "to", "of", "in", "on", "at", "for", "by", "and", "or", "my", "this", "that",
        "it", "is", "be", "me", "i", "you", "from", "with", "all", "please", "can", "could", "would", "go", "set", "make"};
    const auto words = [](const QString &t) {
        QSet<QString> out;
        static const QRegularExpression split(QStringLiteral("[^a-z0-9.]+"));
        for (QString w : t.toLower().split(split, Qt::SkipEmptyParts)) {
            if (w.endsWith(u's') && w.size() > 3) w.chop(1);
            if (!stop.contains(w)) out.insert(w);
        }
        return out;
    };
    const QSet<QString> said = words(text);
    QString best;
    int bestCommon = 1;
    double bestShare = 0;
    for (const QString &example : LocalExamples(QString(), 100000)) {
        const QSet<QString> e = words(example);
        if (e.isEmpty()) continue;
        int common = 0;
        for (const QString &w : e) common += said.contains(w);
        const double share = double(common) / double(e.size());
        if (common > bestCommon || (common == bestCommon && common > 1 && share > bestShare)) {
            best = example; bestCommon = common; bestShare = share;
        }
    }
    return best;
}
// Heard, but not a command this module knows: say so (the text stays in the box to edit).
QJsonObject notUnderstood(const QString &text)
{
    const QString closest = closestCommand(text);
    QString reason = QStringLiteral("I didn't understand that as a command. Nothing changed.");
    if (!closest.isEmpty()) reason += QStringLiteral(" Closest command: “%1”.").arg(closest);
    return QJsonObject{{"kind", "refuse"}, {"reason", reason}, {"status_hint", "invalid"}};
}

// A setup program said in words the phrase table rewrites ("put a box in front of the car", "change all input
// mutations to stop from 8 seconds"): the program of the rewritten text.
std::optional<LocalProgram> rewrittenProgram(const QString &text)
{
    const QString rewritten = language::CanonicalCommand(text);
    if (rewritten.isEmpty() || rewritten == language::NormalizeSpoken(text)) return std::nullopt;
    QString problem;
    return ParseLocalProgram(rewritten, problem);
}

// One command, also when it was restated or wrapped in statements ("previous tab, uh, go back
// one tab", "i m done here, close this tab").
std::optional<LocalIntent> parseCommand(const QString &text, QString &problem)
{
    auto intent = ParseLocalIntent(text, problem);
    if (!intent) {
        QString programProblem;
        std::optional<LocalIntent> single;
        if (!ParseLocalProgram(text, programProblem, &single) && single) intent = single;
    }
    return intent;
}

// The command field (LocalControl::submit, unchanged order).
QJsonObject decideTyped(const QString &text)
{
    QString problem;
    const auto intent = parseCommand(text, problem);
    if (!intent || (intent->action != A::PassWindow && !intent->openedReplaySeek)) {
        const auto plan = ParseLocalSearchPlan(text);
        if (plan.plan) return planAnswer(*plan.plan);
        if (plan.state != PlanParseState::Other) return refuse(plan.problem, "blocked");
    }
    if (!intent) {
        // A compound request: one program, applied all or nothing.
        QString programProblem;
        if (const auto p = ParseLocalProgram(text, programProblem)) return programAnswer(*p);
        if (IsLocalProgramOrderProblem(programProblem)) return refuse(programProblem, "blocked");
        if (const auto p = rewrittenProgram(text)) return programAnswer(*p);
        if (const auto question = language::ClarifyCommand(text); !question.isEmpty()) return clarify(question);
        if (problem == QStringLiteral("Give each setting change separately.")) return refuse(problem, "blocked");
        return refuse(programProblem.isEmpty() || programProblem == QStringLiteral("A single command.") ? problem : programProblem,
                      "invalid");
    }
    return intentAnswer(*intent);
}

// A spoken final (LocalControl::speech, unchanged order). Whether the text is applied, offered or
// only proposed follows the engine's evidence and the action's safety class, as before.
QJsonObject decideSpeech(const LocalVoiceInput &in)
{
    const QString &text = in.text;
    QString problem;
    const auto intent = parseCommand(text, problem);
    const double confidence = in.confidence;
    const bool calibrated = std::isfinite(confidence) && confidence >= .92 && confidence <= 1.;
    const bool pureView = intent && (LocalActionEffect(intent->action) == LocalEffect::Read ||
                                     LocalActionEffect(intent->action) == LocalEffect::View);
    // A native final of the engine is accepted: what it heard is checked against its own N-best readings before
    // (a disagreement never reaches this), destructive commands still ask for confirmation in the app, and requiring
    // a repeated partial left almost every spoken change as a proposal (2 of 252 real clips were "stable").
    (void)pureView;
    const bool accepted = calibrated || in.nativeFinal;
    // Standalone windows have their own final, independently checked text route.
    if (in.previewStaged || ((!intent || (intent->action != A::PassWindow && !intent->openedReplaySeek)) &&
        text.contains(QLatin1String("checkpoint"), Qt::CaseInsensitive) && text.size() > 45)) {
        const auto plan = ParseLocalSearchPlan(text);
        if (in.previewStaged || plan.state != PlanParseState::Other) {
            if (!plan.plan || !(calibrated || (in.nativeFinal && in.stable))) {
                QJsonObject r = refuse(plan.problem.isEmpty() ? kNoPlan : plan.problem, "blocked");
                r.insert(QStringLiteral("restore_preview"), true);
                return r;
            }
            return planAnswer(*plan.plan);
        }
    }
    if (!intent && (calibrated || in.nativeFinal)) {
        QString programProblem;
        if (const auto p = ParseLocalProgram(text, programProblem)) return programAnswer(*p);
        if (IsLocalProgramOrderProblem(programProblem)) return refuse(programProblem, "blocked");
        if (const auto p = rewrittenProgram(text)) return programAnswer(*p);
        if (const auto question = language::ClarifyCommand(text); !question.isEmpty()) return clarify(question);
    }
    if (in.nativeFinal && !accepted && intent) {
        // One reading offered as a card when it binds to the current run (the app checks that).
        const auto surface = language::NormalizeSpoken(text);
        if (BeamChoiceOffered(text, *intent) && !BeamChoiceWithdrawal(surface)) {
            QJsonObject r = intentAnswer(*intent);
            r.insert(QStringLiteral("uncertain"), true);
            r.insert(QStringLiteral("reason"), kProposal);  // shown when it does not bind
            r.insert(QStringLiteral("numbers"), QJsonArray::fromStringList(BeamChoiceNumbers(surface)));
            return r;
        }
    }
    if (!intent) return accepted ? notUnderstood(text) : proposal();
    if (!accepted) return proposal();
    return intentAnswer(*intent);
}

// Bindings the app has done for this request (request.bindings): a reading's intent bound to the
// current run (or not). The loops below ask for exactly the intents they meet; one that the request
// does not have yet counts as not binding for this run and is listed, and the answer is then a
// "bind" request for all of them (the app binds them and asks again, in the same turn).
class Binder {
public:
    explicit Binder(const QJsonArray &bindings)
    {
        for (const QJsonValue &b : bindings) {
            const QJsonObject o = b.toObject();
            known_.insert(QJsonDocument(o.value(QLatin1String("intent")).toObject()).toJson(QJsonDocument::Compact),
                          o.value(QLatin1String("bound")));
        }
    }
    std::optional<LocalIntent> operator()(const LocalIntent &intent)
    {
        const QJsonObject codec = EncodeLocalIntent(intent);
        const QByteArray key = QJsonDocument(codec).toJson(QJsonDocument::Compact);
        const auto it = known_.constFind(key);
        if (it == known_.cend()) {
            if (!asked_.contains(key)) { asked_.insert(key); missing_.append(codec); }
            return std::nullopt;
        }
        if (!it->isObject()) return std::nullopt;
        return DecodeLocalIntent(it->toObject(), nullptr);
    }
    const QJsonArray &missing() const { return missing_; }

private:
    QHash<QByteArray, QJsonValue> known_;
    QSet<QByteArray> asked_;
    QJsonArray missing_;
};

QJsonObject readingsAnswer(const char *status, const QJsonObject &fields = {})
{
    QJsonObject r = fields;
    r.insert(QStringLiteral("kind"), r.value(QLatin1String("kind")).toString(QStringLiteral("none")));
    r.insert(QStringLiteral("status_hint"), QLatin1String(status));
    return r;
}

// The engine's readings of one spoken final (offerSpeechAlternatives / resolveSpeechAlternatives,
// unchanged): agreement after binding, else a card of the readings, a seek that is the same in every
// reading, or the disagreement. "rank_only": the agreement step alone (resolveSpeechAlternatives).
QJsonObject decideReadings(const QJsonObject &request)
{
    Binder bind(request.value(QLatin1String("bindings")).toArray());
    const auto live = [&](const LocalIntent &v) { return bind(v); };
    const QString witness = request.value(QLatin1String("transcript")).toString();
    const QJsonArray rows = request.value(QLatin1String("alternatives")).toArray();
    const bool rankOnly = request.value(QLatin1String("rank_only")).toBool();
    const bool permitNavigation = request.value(QLatin1String("permit_navigation")).toBool();
    const auto answer = [&](QJsonObject r) {
        if (!bind.missing().isEmpty()) return QJsonObject{{"kind", "bind"}, {"intents", bind.missing()}};
        return r;
    };
    if (rows.isEmpty() || rows.size() > 12)
        return answer(readingsAnswer("blocked", {{"kind", "refuse"}, {"reason", QStringLiteral("No valid alternative list.")}}));
    QList<SpeechHypothesis> readings;
    for (const QJsonValue &row : rows) {
        const QJsonObject v = row.toObject();
        // A score that is a number but not finite (JSON has no infinity) is "nonfinite": the ranking
        // then refuses the list, as it did with the number itself.
        const bool nonfinite = v.value(QLatin1String("nonfinite")).toBool();
        if ((!v.value(QLatin1String("logprob")).isDouble() && !nonfinite) || !v.value(QLatin1String("text")).isString())
            return answer(readingsAnswer("blocked", {{"kind", "refuse"}, {"reason", QStringLiteral("Invalid hypothesis.")}}));
        readings.append({v.value(QLatin1String("text")).toString(),
                         nonfinite ? std::numeric_limits<double>::infinity() : v.value(QLatin1String("logprob")).toDouble()});
    }
    const NBestDecision choice = RankHypotheses(readings, live, witness);
    if (choice.status == NBestStatus::Consensus)
        return answer(readingsAnswer("agree", {{"chosen_text", choice.text},
                                               {"command", QString::fromLatin1(LocalActionId(choice.intent->action))},
                                               {"witness_agreed", choice.witnessAgreed}}));
    if (choice.status != NBestStatus::Disagreement || rankOnly)
        return answer(readingsAnswer(choice.status == NBestStatus::Disagreement ? "disagree" : "unsupported",
                                     {{"reason", choice.reason}}));
    BeamChoices choices = InspectBeamChoices(readings, live);
    if (choices.withdrawal || choices.entries.isEmpty())
        return answer(readingsAnswer("disagree", {{"reason", choice.reason}}));
    if (permitNavigation && choices.navigation) {
        // A contradictory native witness on a different action isn't a navigation-only ambiguity.
        QString why;
        const auto corroborates = ParseLocalIntent(witness, why);
        if (corroborates && corroborates->action == choices.entries.first().intent.action && live(*corroborates))
            return answer(readingsAnswer("navigate", {{"chosen_text", choices.entries.first().text}}));
    }
    // A genuinely different independent reading belongs to the card too; it has no comparable beam
    // score, so is not allowed to displace rank 1.
    if (!witness.isEmpty()) {
        QString why;
        const auto w = ParseLocalIntent(witness, why);
        const auto bound = w ? live(*w) : std::nullopt;
        if (bound && std::none_of(choices.entries.begin(), choices.entries.end(), [&](const BeamChoice &c) {
                return c.intent.action == bound->action && c.intent.integer == bound->integer &&
                       c.intent.argument == bound->argument && c.intent.optionValue == bound->optionValue;
            })) {
            const BeamChoices extra = InspectBeamChoices({{witness, 0.}}, live);
            if (!extra.entries.isEmpty() && choices.entries.size() < 12) choices.entries << extra.entries.first();
        }
    }
    QJsonArray options;
    for (const BeamChoice &c : choices.entries)
        options.append(QJsonObject{{"label", c.text},
                                   {"steps", QJsonArray{intentStep(c.parsed.value_or(c.intent))}},
                                   {"bound", EncodeLocalIntent(c.intent)},
                                   {"numbers", QJsonArray::fromStringList(c.numbers)}});
    return answer(QJsonObject{{"kind", "clarify"},
                              {"question", choices.numericOnly ? QStringLiteral("Which number?") : QStringLiteral("Which command?")},
                              {"options", options},
                              {"status_hint", "choices"},
                              {"allow_default", choices.topGrounded},
                              {"unavailable", choices.unavailable}});
}

// A spoken final with the engine's N-best readings (interface Change 4): the whole decision is the module's.
// The readings settle the text (agreement, a card of real alternatives, a seek every reading names, or a
// disagreement); then the final is accepted when the readings agree (policy 1: a native final whose N-best
// readings within the margin are one command), else it is decided as before. Bind rounds as for "readings".
QJsonObject decideSpokenFinal(const QJsonObject &request, const LocalVoiceInput &in)
{
    QJsonObject readings{{"transcript", in.text}, {"alternatives", request.value(QLatin1String("alternatives"))},
                         {"bindings", request.value(QLatin1String("bindings"))}, {"permit_navigation", true},
                         {"rank_only", false}};
    const QJsonObject r = decideReadings(readings);
    const QString kind = r.value(QLatin1String("kind")).toString();
    if (kind == QLatin1String("bind") || kind == QLatin1String("clarify")) return r;
    const QString status = r.value(QLatin1String("status_hint")).toString();
    if (status == QLatin1String("agree")) {
        LocalVoiceInput agreed = in;
        agreed.text = r.value(QLatin1String("chosen_text")).toString();
        agreed.stable = true;  // the readings are the evidence
        QJsonObject out = decideSpeech(agreed);
        if (agreed.text != in.text) out.insert(QStringLiteral("text"), agreed.text);
        return out;
    }
    if (status == QLatin1String("navigate")) {
        QJsonObject out = decideTyped(r.value(QLatin1String("chosen_text")).toString());
        out.insert(QStringLiteral("text"), r.value(QLatin1String("chosen_text")));
        return out;
    }
    if (status == QLatin1String("disagree"))
        return QJsonObject{{"kind", "refuse"}, {"status_hint", "disagree"},
                           {"reason", QStringLiteral("I heard that more than one way: %1 Nothing ran.").arg(r.value(QLatin1String("reason")).toString())}};
    // No reading is one available command (a compound program, a plan, or not a command): the final as before.
    return decideSpeech(in);
}

// Words answering a card (choiceResponse): the option they choose, a cancel, or why not. Voice
// answers need the engine's evidence: a native final or a calibrated confidence.
QJsonObject decideChoiceAnswer(const LocalVoiceInput &in)
{
    const LocalVoicePending &pending = *in.pending;
    QList<BeamChoice> choices;
    for (const QJsonValue &o : pending.options) {
        BeamChoice c;
        c.text = o.toObject().value(QLatin1String("label")).toString();
        for (const QJsonValue &n : o.toObject().value(QLatin1String("numbers")).toArray()) c.numbers << n.toString();
        choices << c;
    }
    const bool real = std::isfinite(in.confidence) && in.confidence > 0. && in.confidence <= 1.;
    const bool allowSelect = in.nativeFinal || (real && in.confidence >= .92);
    const bool allowCancel = in.nativeFinal || (real && in.confidence >= .50);
    const auto unrelated = [](const QString &why) {
        return QJsonObject{{"kind", "refuse"}, {"reason", why}, {"status_hint", "unrelated"}};
    };
    const ChoiceSelection answer = ResolveChoiceAnswer(in.text, choices);
    if (answer.action == ChoiceAnswer::Cancel && allowCancel)
        return QJsonObject{{"kind", "refuse"}, {"reason", QStringLiteral("Nothing changed.")}, {"status_hint", "cancelled"}};
    if (!allowSelect) return unrelated(QStringLiteral("Choose an option or cancel."));
    if (!pending.allowDefault && answer.genericDefault)
        return unrelated(QStringLiteral("The first reading is unavailable. Choose a specific option."));
    if (answer.action != ChoiceAnswer::Select || answer.index < 0 || answer.index >= pending.options.size())
        return unrelated(QStringLiteral("Choose an option or cancel."));
    const QJsonObject option = pending.options[answer.index].toObject();
    return QJsonObject{{"kind", "program"}, {"steps", option.value(QLatin1String("steps"))}, {"choice", answer.index},
                       {"status_hint", "choice"}};
}

}  // namespace

QJsonObject LocalVoiceRequestFields(const LocalVoiceInput &in)
{
    QJsonObject r{{"transcript", in.text},
                       {"mode", in.speech ? "speech" : "typed"},
                       {"confidence", std::isfinite(in.confidence) ? QJsonValue(in.confidence) : QJsonValue()},
                       {"native_final", in.nativeFinal},
                       {"stable", in.stable},
                       {"preview_staged", in.previewStaged}};
    // Only present when the words answer a card: requests without one stay as before.
    if (in.pending)
        r.insert(QStringLiteral("pending"), QJsonObject{{"question_id", in.pending->questionId},
                                                        {"options", in.pending->options},
                                                        {"allow_default", in.pending->allowDefault}});
    return r;
}

LocalVoiceInput LocalVoiceInputFromRequest(const QJsonObject &request)
{
    LocalVoiceInput in;
    in.text = request.value(QLatin1String("transcript")).toString();
    in.speech = request.value(QLatin1String("mode")).toString() == QLatin1String("speech");
    const QJsonValue confidence = request.value(QLatin1String("confidence"));
    if (confidence.isDouble()) in.confidence = confidence.toDouble();
    in.nativeFinal = request.value(QLatin1String("native_final")).toBool();
    in.stable = request.value(QLatin1String("stable")).toBool();
    in.previewStaged = request.value(QLatin1String("preview_staged")).toBool();
    const QJsonValue pending = request.value(QLatin1String("pending"));
    if (pending.isObject()) {
        const QJsonObject p = pending.toObject();
        in.pending = LocalVoicePending{p.value(QLatin1String("question_id")).toString(), p.value(QLatin1String("options")).toArray(),
                                       p.value(QLatin1String("allow_default")).toBool()};
    }
    return in;
}

QJsonObject DecideLocalVoice(const LocalVoiceInput &input)
{
    if (input.pending) return decideChoiceAnswer(input);
    return input.speech ? decideSpeech(input) : decideTyped(input.text);
}

QJsonObject DecideLocalVoicePrefix(const QString &partial)
{
    const auto prefix = ClosedLocalSearchPrefix(partial);
    return QJsonObject{{"kind", "none"}, {"prefix", prefix ? QJsonValue(EncodeLocalSearchPrefix(*prefix)) : QJsonValue()}};
}

QJsonObject AnswerLocalVoiceRequest(const QJsonObject &request)
{
    const QString transcript = request.value(QLatin1String("transcript")).toString();
    if (request.value(QLatin1String("mode")).toString() == QLatin1String("readings")) {
        QJsonObject r = decideReadings(request);
        r.insert(QStringLiteral("interface"), 1);
        r.insert(QStringLiteral("id"), request.value(QLatin1String("id")));
        if (request.contains(QLatin1String("context_revision")))
            r.insert(QStringLiteral("context_revision"), request.value(QLatin1String("context_revision")));
        if (r.value(QLatin1String("kind")) == QLatin1String("clarify"))
            r.insert(QStringLiteral("question_id"), QStringLiteral("q-") + request.value(QLatin1String("id")).toString());
        return r;
    }
    const LocalVoiceInput input = LocalVoiceInputFromRequest(request);
    const bool spokenWithReadings = request.value(QLatin1String("final")).toBool(true) && input.speech && !input.pending &&
                                    !request.value(QLatin1String("alternatives")).toArray().isEmpty();
    QJsonObject r = spokenWithReadings ? decideSpokenFinal(request, input)
                  : request.value(QLatin1String("final")).toBool(true) ? DecideLocalVoice(input)
                                                                       : DecideLocalVoicePrefix(transcript);
    r.insert(QStringLiteral("interface"), 1);
    r.insert(QStringLiteral("id"), request.value(QLatin1String("id")));
    if (request.contains(QLatin1String("context_revision")))
        r.insert(QStringLiteral("context_revision"), request.value(QLatin1String("context_revision")));
    if (r.value(QLatin1String("kind")) == QLatin1String("clarify"))
        r.insert(QStringLiteral("question_id"), QStringLiteral("q-") + request.value(QLatin1String("id")).toString());
    return r;
}

std::optional<LocalVoiceDecision> DecodeLocalVoiceDecision(const QJsonObject &answer, QString *error)
{
    QString local;
    QString &why = error ? *error : local;
    why.clear();
    LocalVoiceDecision d;
    const QString kind = answer.value(QLatin1String("kind")).toString();
    const QString status = answer.value(QLatin1String("status_hint")).toString();
    const QString reason = answer.value(QLatin1String("reason")).toString();
    if (kind == QLatin1String("program") && status == QLatin1String("choice")) {
        d.branch = LocalVoiceDecision::Branch::Choice;
        d.choice = answer.value(QLatin1String("choice")).toInt(-1);
        if (d.choice < 0) { why = QStringLiteral("a choice without its option"); return std::nullopt; }
        return d;
    }
    if (kind == QLatin1String("program")) {
        const QJsonArray steps = answer.value(QLatin1String("steps")).toArray();
        if (steps.isEmpty()) { why = QStringLiteral("a program without steps"); return std::nullopt; }
        const bool uncertain = answer.value(QLatin1String("uncertain")).toBool();
        const QJsonObject first = steps.first().toObject();
        const auto capability=first.value(QLatin1String("capability")).toString();
        if (steps.size() == 1 && (capability == kApplyPlan || capability == kApplyPlanIfBasic) && !uncertain) {
            const QJsonObject args = first.value(QLatin1String("args")).toObject();
            if (first.size() != 2) { why = QStringLiteral("a step is not {capability, args}"); return std::nullopt; }
            d.plan = DecodeLocalSearchPlan(args, &why);
            if (!d.plan) return std::nullopt;
            d.plan->keepBasicStrategy=capability==kApplyPlanIfBasic;
            d.branch = LocalVoiceDecision::Branch::Plan;
            return d;
        }
        LocalProgram p;
        for (const QJsonValue &s : steps) {
            auto step = DecodeLocalProgramStep(s.toObject(), &why);
            if (!step) return std::nullopt;
            p.steps.append(std::move(*step));
        }
        // One catalog command is the single-command path (a parsed program never is one command).
        if (p.steps.size() == 1 && p.steps.first().command) {
            d.intent = p.steps.first().command;
            if (uncertain) {
                d.branch = LocalVoiceDecision::Branch::Uncertain;
                d.message = reason;
                for (const QJsonValue &n : answer.value(QLatin1String("numbers")).toArray()) d.numbers << n.toString();
            } else {
                d.branch = LocalVoiceDecision::Branch::Intent;
            }
            return d;
        }
        if (uncertain) { why = QStringLiteral("only one command can be offered"); return std::nullopt; }
        d.program = std::move(p);
        d.branch = LocalVoiceDecision::Branch::Program;
        return d;
    }
    if (kind == QLatin1String("clarify")) {
        d.message = answer.value(QLatin1String("question")).toString();
        d.branch = LocalVoiceDecision::Branch::Clarify;
        return d;
    }
    if (kind == QLatin1String("refuse") && (status == QLatin1String("cancelled") || status == QLatin1String("unrelated"))) {
        d.branch = status == QLatin1String("cancelled") ? LocalVoiceDecision::Branch::Cancelled : LocalVoiceDecision::Branch::Unrelated;
        d.message = reason;
        return d;
    }
    if (kind == QLatin1String("refuse")) {
        d.branch = status == QLatin1String("invalid") ? LocalVoiceDecision::Branch::Invalid : LocalVoiceDecision::Branch::Blocked;
        d.message = reason;
        d.restorePreview = answer.value(QLatin1String("restore_preview")).toBool();
        return d;
    }
    if (kind == QLatin1String("none")) {
        d.branch = status == QLatin1String("proposal") ? LocalVoiceDecision::Branch::Proposal : LocalVoiceDecision::Branch::None;
        d.message = reason;
        return d;
    }
    why = QStringLiteral("unknown kind \"%1\"").arg(kind);
    return std::nullopt;
}

std::optional<LocalSearchPrefix> DecodeLocalVoicePrefix(const QJsonObject &answer, QString *error)
{
    const QJsonValue prefix = answer.value(QLatin1String("prefix"));
    if (!prefix.isObject()) {
        if (error) error->clear();
        return std::nullopt;
    }
    return DecodeLocalSearchPrefix(prefix.toObject(), error);
}

}  // namespace forevertas::app
