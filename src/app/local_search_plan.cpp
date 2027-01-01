
#include "app/local_search_plan.h"
#include "app/replay_event_reference.h"

#include <QRegularExpression>
#include <QStringList>
#include <algorithm>
#include <array>
#include <cmath>

namespace forevertas::app {
namespace {

QString Normalize(QStringView view) {
    QString text = view.toString().toLower();
    text.replace(u'’', u'\'');
    // A comma can be a decimal separator. Do not silently turn 0,005s
    // into 5s or 0,082 into 82. The sole grouped-integer slot is attempts.
    static const QRegularExpression groupedAttempts(QStringLiteral(
        R"(\b[1-9]\d{0,2}(?:,\d{3}){1,3}(?=\s+(?:iterations?|attempts?)\b))"));
    const auto integral = groupedAttempts.match(text);
    if (integral.hasMatch()) {
        auto digits = integral.captured();
        text.replace(integral.capturedStart(), integral.capturedLength(), digits.remove(u','));
    }
    text.replace(QRegularExpression(QStringLiteral(R"((?:pick-up|pick up))")), QStringLiteral("pickup"));
    text.replace(QRegularExpression(QStringLiteral(R"((?:brute-force|brute force))")), QStringLiteral("bruteforce"));
    text.replace(QRegularExpression(QStringLiteral(R"((?:km\s*/\s*h|kilomet(?:re|er)s per hour))")), QStringLiteral(" kph "));
    text.replace(QRegularExpression(QStringLiteral(R"((?<=\d)(?=(?:kph|seconds?|secs?|s|ms|meters?|metres?|m)(?:\W|$)))")), QStringLiteral(" "));
    text.replace(QRegularExpression(QStringLiteral(R"([.,?!;:](?!\d))")), QStringLiteral(" "));
    text.replace(QRegularExpression(QStringLiteral(R"(\bc p u\b)")), QStringLiteral("cpu"));
    text.replace(u'+', QStringLiteral(" plus "));
    return text.simplified();
}

QRegularExpressionMatch Take(QString &source, const QRegularExpression &pattern) {
    const auto match = pattern.match(source);
    if (match.hasMatch()) source = source.mid(match.capturedEnd()).trimmed();
    return match;
}

const QRegularExpression &Checkpoint() {
    static const QRegularExpression pattern(QStringLiteral(
        R"(^(?:please )?(?:(?:put|move|set) (?:the )?(?:race|replay|playhead) (?:at|to)|(?:go|jump|seek) to) (?:the )?(?:(next) |(first|second|third|fourth) )?checkpoint(?: (?:number )?(\d{1,2}|one|two|three|four|five|six|seven|eight|nine|ten))?(?: (?:pickup )?time)?(?:\b|$))"));
    return pattern;
}

std::optional<PlanCheckpoint> CheckpointValue(const QRegularExpressionMatch &m) {
    if (!m.hasMatch()) return std::nullopt;
    const auto modifier = m.captured(1), ordinal = m.captured(2), n = m.captured(3);
    if ((!modifier.isEmpty() || !ordinal.isEmpty()) && !n.isEmpty()) return std::nullopt;
    if (!modifier.isEmpty()) return PlanCheckpoint{PlanCheckpointKind::Next, 0};
    static const QStringList words{QStringLiteral("zero"), QStringLiteral("one"),
        QStringLiteral("two"), QStringLiteral("three"), QStringLiteral("four"),
        QStringLiteral("five"), QStringLiteral("six"), QStringLiteral("seven"),
        QStringLiteral("eight"), QStringLiteral("nine"), QStringLiteral("ten")};
    static const QStringList ordinals{QStringLiteral("first"), QStringLiteral("second"),
        QStringLiteral("third"), QStringLiteral("fourth")};
    if (!ordinal.isEmpty())
        return PlanCheckpoint{PlanCheckpointKind::Ordinal, static_cast<int>(ordinals.indexOf(ordinal)) + 1};
    if (n.isEmpty()) return PlanCheckpoint{};
    bool okay = false;
    const auto numeric = n.toInt(&okay);
    const auto value = okay ? numeric : static_cast<int>(words.indexOf(n));
    if (value <= 0 || value > 99) return std::nullopt;
    return PlanCheckpoint{PlanCheckpointKind::Number, value};
}

const QRegularExpression &WindowStart() {
    static const QRegularExpression pattern(QStringLiteral(
        R"(^(?:(?:and|then|and then) )?(?:make|set|limit|restrict|keep) (?:the )?(?:(?:input )?(?:modifications|mutations)|(?:mutation|modification|input modification) window) (?:from|to|between)(?: |$))"));
    return pattern;
}

bool UnsafeOrUnknown(const QString &source) {
    static const QRegularExpression forbidden(QStringLiteral(
        R"(\b(?:no|not|never|cancel|abort|except|unless|without|instead|don't|stop|neither|nor|wait|hold on|forget (?:it|that)|do nothing|i meant|scratch that|changed my mind)\b|\[unk\])"));
    return forbidden.match(source).hasMatch();
}

std::optional<int> SmallNumber(QStringView v) {
    static const std::array<const char *, 20> units{"zero","one","two","three","four","five",
        "six","seven","eight","nine","ten","eleven","twelve","thirteen","fourteen","fifteen",
        "sixteen","seventeen","eighteen","nineteen"};
    for (int i=0; i<static_cast<int>(units.size()); ++i)
        if (v == QLatin1String(units[i])) return i;
    return std::nullopt;
}

std::optional<double> Number(QStringView field) {
    const auto text = field.toString().simplified();
    if (text.contains(u',')) return std::nullopt;
    bool okay = false;
    const double numeric = text.toDouble(&okay);
    if (okay && std::isfinite(numeric)) return numeric;
    if (text == QLatin1String("half") || text == QLatin1String("half a")) return 0.5;
    const auto parts = text.split(u' ');
    if (parts.size() > 5 || parts.empty()) return std::nullopt;
    const int dot = static_cast<int>(parts.indexOf(QStringLiteral("point")));
    int limit = dot < 0 ? static_cast<int>(parts.size()) : dot;
    double sum = 0;
    int cursor = 0;
    if (limit > 1 && (parts[1] == "hundred" || parts[1] == "thousand")) {
        const auto digit = SmallNumber(parts[0]);
        if (!digit || *digit < 1 || *digit > 9) return std::nullopt;
        sum = *digit * (parts[1] == "hundred" ? 100 : 1000);
        cursor = 2;
        if (cursor < limit && parts[cursor] == "and" && ++cursor == limit) return std::nullopt;
    }
    static const std::array<const char *, 8> tens{"twenty","thirty","forty","fifty",
        "sixty","seventy","eighty","ninety"};
    if (cursor < limit) {
        const auto unit = SmallNumber(parts[cursor]);
        if (unit) { sum += *unit; ++cursor; }
        else {
            const auto term = parts[cursor];
            int i = 0;
            while (i < static_cast<int>(tens.size()) && term != QLatin1String(tens[i])) ++i;
            if (i == static_cast<int>(tens.size())) return std::nullopt;
            sum += 20 + i * 10; ++cursor;
            if (cursor < limit) {
                const auto ones = SmallNumber(parts[cursor]);
                if (!ones || *ones > 9 || *ones == 0) return std::nullopt;
                sum += *ones; ++cursor;
            }
        }
    }
    if (cursor != limit || (!limit && dot < 0)) return std::nullopt;
    if (dot >= 0) {
        if (static_cast<qsizetype>(dot+1) >= parts.size()) return std::nullopt;
        double scale = 0.1;
        for (auto i = dot + 1; i < parts.size(); ++i, scale *= 0.1) {
            const auto digit = SmallNumber(parts[i]);
            if (!digit || *digit > 9) return std::nullopt;
            sum += *digit * scale;
        }
    }
    return sum;
}

const QRegularExpression &WindowRange() {
    static const QRegularExpression pattern(QStringLiteral(
        R"(^(.{1,40}?) (milliseconds?|ms|seconds?|secs?|s) (?:to|and|until|through) (?:the )?checkpoint(?: pickup)?(?: time)?(?:\b|$))"));
    return pattern;
}

const QRegularExpression &MaximumSpeed() {
    static const QRegularExpression pattern(QStringLiteral(
        R"(^(?:(?:and|then|and then) )?(?:bruteforce (?:for )?(?:maximum|max|top) speed|(?:use|run) (?:basic )?bruteforce (?:for|to find) (?:maximum|max|top) speed|maximize (?:the )?speed (?:with|using) (?:basic )?bruteforce)(?:\b|$))"));
    return pattern;
}

const QRegularExpression &MinimumWorldY() {
    static const QRegularExpression pattern(QStringLiteral(
        R"(^(?:(?:though|and|but|then|with) )?(?:(?:add|set|require) (?:a |the )?)?(?:world )?(?:y|why) (?:condition )?(?:to be )?(?:at least|>=) (.{1,36}?)(?: (?:metres?|meters?|m))?(?= (?:and |then )?(?:start|launch) |$))"));
    return pattern;
}

const QRegularExpression &WorldYClause() {
    static const QRegularExpression pattern(QStringLiteral(
            R"(^(?:(?:though|and|but|then|with) )?(?:(?:add|set|require) (?:a |the )?)?(?:world )?(?:y|why)\b)"));
    return pattern;
}

const QRegularExpression &OptimizedStart() {
    static const QRegularExpression pattern(QStringLiteral(
        R"(^(?:(?:and|then|and then) )?(?:start|launch) (?:the )?(?:search|bruteforce) (?:on|using|with) (?:the )?(?:optimized (?:local )?cpu|local optimized cpu|(?:local )?cpu optimized)(?:\b|$))"));
    return pattern;
}

std::optional<int> WindowStartMilliseconds(const QRegularExpressionMatch &times) {
    const auto start = Number(times.captured(1));
    const auto unit = times.captured(2);
    const double ms = start.value_or(-1) * ((unit == "ms" || unit.startsWith("millisecond")) ? 1 : 1000);
    if (ms < 0 || ms > 600000 || std::abs(ms / 10 - std::round(ms / 10)) > 1e-8)
        return std::nullopt;
    return static_cast<int>(std::llround(ms));
}

// Free recognition is the independent witness, not a second closed grammar.
// If another clause is garbled, an explicitly closed value still vetoes a
// different executable value. Unknown words alone are not new instructions.
QRegularExpression AtWordBoundary(const QRegularExpression &anchored) {
    return QRegularExpression(QStringLiteral(R"(\b)") + anchored.pattern().mid(1));
}

std::optional<double> EdgeNumber(QStringView phrase, bool fromStart) {
    const auto words = phrase.toString().simplified().split(u' ', Qt::SkipEmptyParts);
    const auto maximum = std::min<qsizetype>(5, words.size());
    for (auto size = maximum; size > 0; --size) {
        const auto start = fromStart ? 0 : words.size() - size;
        // Don't interpret the recognizable tail of a malformed quantity
        // ("twenty two hundred" -> "two hundred") as independent evidence.
        const auto adjacent = fromStart ? size : start - 1;
        if (adjacent >= 0 && adjacent < words.size()) {
            const auto term = words[adjacent];
            if (Number(term) || term == "point" || term == "hundred" || term == "thousand")
                continue;
        }
        if (const auto value = Number(words.mid(start, size).join(u' ')); value) return value;
    }
    return {};
}

bool ExplicitWitnessConflict(const LocalSearchPlan &selected, const QString &heard,
                             qsizetype engineStart, qsizetype engineEnd) {
    const auto beforeEngine = heard.left(engineStart).trimmed();
    const auto checkpoint = CheckpointValue(Checkpoint().match(beforeEngine));
    // The free recognizer must preserve a named occurrence, number or
    // direction. A missing qualifier is not permission to pick one.
    if (selected.checkpoint.kind!=PlanCheckpointKind::Only) {
        const auto closed=ClosedPlanCheckpointPrefix(beforeEngine);
        if (!closed || *closed!=selected.checkpoint) return true;
    } else if (checkpoint && *checkpoint!=selected.checkpoint) return true;

    static const auto window = AtWordBoundary(WindowStart());
    for (auto matches = window.globalMatch(beforeEngine); matches.hasNext();) {
        const auto clause = matches.next();
        const auto range = WindowRange().match(beforeEngine.mid(clause.capturedEnd()));
        if (range.hasMatch() && Number(range.captured(1)) &&
            WindowStartMilliseconds(range) != selected.modificationStartMs) return true;
    }

    // Keep the entire field up to "start/launch"; "eighty to start" is an
    // observed free-ASR homophone for "eighty two", not a closed "eighty".
    static const auto minimum = AtWordBoundary(MinimumWorldY());
    for (auto matches = minimum.globalMatch(heard); matches.hasNext();) {
        const auto clause = matches.next();
        if (clause.capturedStart() >= engineStart) break;
        if (const auto y = Number(clause.captured(1)); y && y != selected.minimumWorldY) return true;
    }

    static const QRegularExpression alertIntro(QStringLiteral(R"(\b(?:notify(?: me)?|ping(?: me)?|alert me)\b)"));
    const auto alert = alertIntro.match(heard, engineEnd);
    if (!alert.hasMatch()) return false;
    const auto watch = heard.mid(alert.capturedEnd()).trimmed();
    static const QRegularExpression gain(QStringLiteral(
        R"(\bbase(?:line)? (?:by |plus )?(.{1,30}?) (?:kph|kmh)\b)"));
    for (auto matches = gain.globalMatch(watch); matches.hasNext();) {
        const auto clause = matches.next();
        if (const auto speed = Number(clause.captured(1));
            speed && std::abs(*speed - selected.improvementKph) > 1e-10) return true;
    }

    static const QRegularExpression counted(QStringLiteral(R"(\b(?:iterations?|attempts?)\b)"));
    static const QRegularExpression after(QStringLiteral(R"(\bor after\b)"));
    const auto differs = [&](const std::optional<double> &value) {
        return value && *value != static_cast<double>(selected.attemptsLimit);
    };
    for (auto matches = counted.globalMatch(watch); matches.hasNext();) {
        const auto clause = matches.next();
        if (differs(EdgeNumber(QStringView(watch).left(clause.capturedStart()), false))) return true;
    }
    for (auto matches = after.globalMatch(watch); matches.hasNext();) {
        const auto clause = matches.next();
        if (differs(EdgeNumber(QStringView(watch).mid(clause.capturedEnd()), true))) return true;
    }
    return false;
}

PlanParseResult Bad(QString why, PlanParseState state=PlanParseState::Invalid) {
    return {state, std::nullopt, std::move(why)};
}

}  // namespace

std::optional<qint64> ResolveLocalPlanCheckpoint(const PlanCheckpoint &checkpoint,
                                                const ReplayEventSnapshot &run) {
    ReplayEventKind kind;
    switch (checkpoint.kind) {
    case PlanCheckpointKind::Only: kind=ReplayEventKind::Only; break;
    case PlanCheckpointKind::Next: kind=ReplayEventKind::Next; break;
    case PlanCheckpointKind::Number: kind=ReplayEventKind::Number; break;
    case PlanCheckpointKind::Ordinal: kind=ReplayEventKind::Ordinal; break;
    default: return std::nullopt;
    }
    const auto resolved=ResolveReplayEvent({kind,checkpoint.number,0},run);
    return resolved.status==ReplayEventStatus::Unique ? resolved.timeMs : std::nullopt;
}

bool ConfirmLocalSearchSpeech(QStringView constrained, QStringView independent) {
    const auto parsed = ParseLocalSearchPlan(constrained);
    if (!parsed.plan || independent.isEmpty() || independent.size() > 900) return false;
    auto heard = Normalize(independent);
    static const QRegularExpression checkpointWords(QStringLiteral(R"(\bcheck point\b)"));
    heard.replace(checkpointWords,QStringLiteral("checkpoint"));
    static const QRegularExpression cpuSound(QStringLiteral(
        R"(\b(?:cp (?:u|you)|c p (?:u|you)|see (?:p|pee) (?:u|you))\b)"));
    heard.replace(cpuSound, QStringLiteral("cpu"));
    // This spelling equivalence applies only to the independent acoustic
    // witness, immediately before an explicitly heard CPU. It cannot turn
    // GPU, Reference, or an unspecified device into Optimized CPU.
    static const QRegularExpression optimizedSound(QStringLiteral(
        R"(\boptimi[sz]ed?(?= (?:local )?cpu\b))"));
    heard.replace(optimizedSound, QStringLiteral("optimized"));
    static const QRegularExpression incompatible(QStringLiteral(
        R"(\b(?:gpu|g p (?:u|you)|gp (?:u|you)|gee (?:p|pee) (?:u|you)|graphics(?: card)?|video card|cuda|hip|reference|remote|other computers|miles per hour|mph|meters per second|metres per second|feet|export|upload|delete|less than|at most|above only|minutes?|minimum speed|tree search|adaptive escalation|and after|or before|minus|wait|hold on|scratch that|changed my mind)\b)"));
    static const QRegularExpression engine(QStringLiteral(
        R"(\b(?:start|launch) (?:the )?(?:search|bruteforce) (?:on|using|with) (?:the )?(?:local )?optimi[sz]ed (?:local )?cpu\b)"));
    const auto namedDevice = engine.match(heard);
    if (UnsafeOrUnknown(heard) || incompatible.match(heard).hasMatch() || !namedDevice.hasMatch()) return false;
    const auto independentPlan = ParseLocalSearchPlan(heard);
    if (independentPlan.plan) {
        const auto &a = *parsed.plan, &b = *independentPlan.plan;
        if (a.checkpoint != b.checkpoint || a.modificationStartMs != b.modificationStartMs ||
            a.minimumWorldY != b.minimumWorldY || std::abs(a.improvementKph-b.improvementKph) > 1e-10 ||
            a.attemptsLimit != b.attemptsLimit) return false;
    }
    return !ExplicitWitnessConflict(*parsed.plan, heard, namedDevice.capturedStart(), namedDevice.capturedEnd());
}

QStringList LocalSearchVoiceFragments() {
    // Phrase hints cover the typed slots and their boundary words, rather
    // than a rehearsed command. Keep negation, repairs and unknown audio.
    return QStringLiteral(
        "put the race at the checkpoint time|set the race to the checkpoint|move the replay to the checkpoint|"
        "jump to checkpoint|go to checkpoint one|go to next checkpoint|the checkpoint pick up time|"
        "to the checkpoint pickup time|make the input modifications from|set the mutation window from|"
        "limit mutations from|restrict the input modifications from|zero point five seconds|"
        "half a second|one second|seconds|milliseconds|after iterations|after attempts|"
        "and brute force for maximum speed|use basic brute force for top speed|maximize speed using brute force|"
        "though add why condition to be at least|with world why at least|"
        "start the search on optimized c p u|launch search using local optimized c p u|"
        "then start the search using local optimized c p u|"
        "notify me with a ping if it gets|ping me when it reaches|alert me when it gets|"
        "base plus|baseline plus|by two kilometers per hour speed|kilometers per hour|"
        "base plus two kilometers per hour|or after|or after attempts|or after iterations|"
        "first|second|third|fourth|checkpoint number|next|and then|then|and|or|through|until|"
        "do not start the search|no cancel it|no wait|do not|not|except|unless|without|instead|don't|stop|no|cancel|"
        // Acoustic competitors, *not* executable language.
        "start the search on optimized g p u|optimized g p u|start search on the gpu|"
        "launch search using reference c p u|reference c p u|start the search on reference c p u|"
        "start the search using remote|on other computers|use the graphics card|g p u|gpu|cuda|hip|reference|remote|"
        "at most|less than|below|under|more than|minimum speed|tree search|adaptive escalation|"
        "miles per hour|meters per second|and after|stop after|finish time|leave it paused|abort|never mind|forget it|hold on|scratch that|"
        "zero|one|two|three|four|five|six|seven|eight|nine|ten|eleven|twelve|thirteen|fourteen|"
        "fifteen|sixteen|seventeen|eighteen|nineteen|twenty|thirty|forty|fifty|sixty|seventy|eighty|ninety|"
        "hundred|thousand|point|at least|maximum|five thousand iterations|fifty attempts|eighty two|[unk]"
    ).split(u'|');
}

std::optional<PlanCheckpoint> ClosedPlanCheckpointPrefix(QStringView text) {
    if (text.size() > 620) return std::nullopt;
    auto remaining = Normalize(text);
    if (UnsafeOrUnknown(remaining)) return std::nullopt;
    const auto checkpoint = CheckpointValue(Take(remaining, Checkpoint()));
    return checkpoint && WindowStart().match(remaining).hasMatch() ? checkpoint : std::nullopt;
}

std::optional<LocalSearchPrefix> ClosedLocalSearchPrefix(QStringView text) {
    if (text.isEmpty() || text.size() > 620) return std::nullopt;
    auto rest = Normalize(text);
    static const QRegularExpression competing(QStringLiteral(
        R"(\b(?:gpu|g p u|reference|remote|cuda|hip|at most|less than|miles per hour|mph|and after|scratch that|changed my mind|wait|hold on)\b)"));
    if (UnsafeOrUnknown(rest) || competing.match(rest).hasMatch()) return std::nullopt;
    const auto checkpoint = CheckpointValue(Take(rest, Checkpoint()));
    if (!checkpoint || !Take(rest, WindowStart()).hasMatch()) return std::nullopt;
    LocalSearchPrefix result;
    result.checkpoint = *checkpoint;

    const auto range = Take(rest, WindowRange());
    // "… to the checkpoint [two]" is not the same range. Wait until
    // we hear terms of the strategy, not just silence or a guessed "and".
    static const QRegularExpression speedIntro(QStringLiteral(
        R"(^(?:(?:and|then|and then) )?(?:(?:use|run) (?:basic )?bruteforce|bruteforce|maximize (?:the )?speed)(?:\b|$))"));
    if (!range.hasMatch() || !speedIntro.match(rest).hasMatch()) return result;
    result.modificationStartMs = WindowStartMilliseconds(range);
    if (!result.modificationStartMs || !Take(rest, MaximumSpeed()).hasMatch()) return result;

    static const QRegularExpression startIntro(QStringLiteral(
        R"(^(?:(?:and|then|and then) )?(?:start|launch) (?:the )?(?:search|bruteforce)(?:\b|$))"));
    static const QRegularExpression pingIntro(QStringLiteral(
        R"(^(?:(?:and|then|and then) )?(?:notify me|ping me|alert me)(?:\b|$))"));
    if (!WorldYClause().match(rest).hasMatch() && !startIntro.match(rest).hasMatch()) return result;
    result.maximumSpeed = true;
    const auto y = Take(rest, MinimumWorldY());
    if (y.hasMatch() && startIntro.match(rest).hasMatch()) {
        const auto min = Number(y.captured(1));
        if (!min || std::abs(*min) > 10000) return result;
        result.minimumWorldY = min;
    }
    else if (WorldYClause().match(rest).hasMatch()) return result;
    result.optimizedCpu = Take(rest, OptimizedStart()).hasMatch() && pingIntro.match(rest).hasMatch();
    return result;
}

PlanParseResult ParseLocalSearchPlan(QStringView text) {
    auto remaining = Normalize(text);
    // Keep ordinary short checkpoint queries on their existing narrow paths.
    if (!remaining.contains(QStringLiteral("checkpoint")) ||
        (!remaining.contains(QStringLiteral("mutations")) &&
         !remaining.contains(QStringLiteral("modifications")) &&
         !remaining.contains(QStringLiteral(" window")))) return {};
    if (remaining.size() > 620 || UnsafeOrUnknown(remaining))
        return Bad(QStringLiteral("Command cancelled or has an unsupported qualifier."));
    LocalSearchPlan plan;
    // A setup can hold a checkpoint condition ("window 3 to 5 seconds, only when after checkpoint 2") or a
    // checkpoint seek. Without a search goal, a device, a launch or an alert it is no plan: the program grammar
    // reads it.
    static const QRegularExpression searchWords(QStringLiteral(
        R"(\b(?:bruteforce|(?:max|maximum|top|highest|fastest) speed|maximi[sz]e|minimi[sz]e|optimi[sz]ed|cpu|gpu|start|launch|run|search(?:es|ing)?|ping|notify|alert|tell me)\b)"));
    const bool searches = searchWords.match(remaining).hasMatch();
    const auto checkpoint = CheckpointValue(Take(remaining, Checkpoint()));
    if (!checkpoint) return searches ? Bad(QStringLiteral("Name a checkpoint to use for this plan.")) : PlanParseResult{};
    plan.checkpoint = *checkpoint;
    if (!Take(remaining, WindowStart()).hasMatch())
        return !searches ? PlanParseResult{} : Bad(QStringLiteral("Specify where to start changing inputs."), PlanParseState::Incomplete);
    const auto times = Take(remaining, WindowRange());
    if (!times.hasMatch())
        return Bad(QStringLiteral("Use a start time and end the changes at that checkpoint."), PlanParseState::Incomplete);
    const auto ms = WindowStartMilliseconds(times);
    if (!ms) return Bad(QStringLiteral("Use a start time aligned to 10 ms."));
    plan.modificationStartMs = *ms;

    if (!Take(remaining, MaximumSpeed()).hasMatch())
        return Bad(QStringLiteral("This plan supports Basic bruteforce for maximum speed."), PlanParseState::Incomplete);

    const auto condition = Take(remaining, MinimumWorldY());
    if (condition.hasMatch()) {
        auto minimum = Number(condition.captured(1));
        if (!minimum || std::abs(*minimum) > 10000)
            return Bad(QStringLiteral("Use a numeric world Y minimum in metres."));
        plan.minimumWorldY = *minimum;
    } else {
        if (WorldYClause().match(remaining).hasMatch())
            return Bad(QStringLiteral("Use a world Y minimum: Y at least a number in metres."));
    }

    if (!Take(remaining, OptimizedStart()).hasMatch())
        return Bad(QStringLiteral("Name the local optimized CPU as the search device."), PlanParseState::Incomplete);

    static const QRegularExpression ping(QStringLiteral(
        R"(^(?:(?:and|then|and then) )?(?:notify(?: me)?(?: with a ping)?|ping(?: me)?|alert me) (?:if|when) (?:it (?:gets|reaches|finds|beats) )?(?:the )?base(?:line)? (?:by |plus )?(.{1,30}?) (?:kph|kmh)(?: speed)? or (?:after |at |when it (?:reaches|completes) )?(.{1,36}?) (?:iterations?|attempts?)$)"));
    const auto alert = Take(remaining, ping);
    if (!alert.hasMatch() || !remaining.isEmpty())
        return Bad(QStringLiteral("Give both ping thresholds: gain over base in km/h or completed attempts."),
                   PlanParseState::Incomplete);
    const auto speed = Number(alert.captured(1)), attempts = Number(alert.captured(2));
    if (!speed || *speed <= 0 || *speed > 500 || !attempts || *attempts < 1 ||
        *attempts > 1000000000 || std::trunc(*attempts) != *attempts)
        return Bad(QStringLiteral("Use a positive speed gain and a positive whole attempt limit."));
    plan.improvementKph = *speed;
    plan.attemptsLimit = static_cast<std::uint64_t>(*attempts);
    return {PlanParseState::Complete, plan, {}};
}

LocalSearchWatch::LocalSearchWatch(double baseMps, double improvementKph, std::uint64_t attemptLimit)
    : baseMps_(baseMps), requiredMps_(baseMps + improvementKph / 3.6), attempts_(attemptLimit) {}

LocalSearchPing LocalSearchWatch::observe(std::uint64_t completedAttempts, std::optional<double> candidateMps) {
    if (fired_) return LocalSearchPing::None;
    if (candidateMps && std::isfinite(*candidateMps) && std::isfinite(requiredMps_) &&
        *candidateMps >= requiredMps_) {
        fired_ = true;
        return LocalSearchPing::Faster;
    }
    if (attempts_ && completedAttempts >= attempts_) {
        fired_ = true;
        return LocalSearchPing::Attempts;
    }
    return LocalSearchPing::None;
}

}  // namespace forevertas::app
