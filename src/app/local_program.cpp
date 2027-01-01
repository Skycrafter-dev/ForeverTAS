#include "app/local_program.h"
#include "app/local_frames.h"
#include "app/local_pass_window.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <cmath>

namespace forevertas::app {
namespace {

QRegularExpression Rx(const char *pattern) {
    QRegularExpression rx(QString::fromUtf8(pattern), QRegularExpression::CaseInsensitiveOption);
    rx.optimize();
    return rx;
}

bool IsNumber(const QString &t) {
    static const auto rx = Rx(R"(^-?\d+(?:\.\d+)?(?:st|nd|rd|th|s|m|ms|x)?$)");
    return rx.match(t).hasMatch();
}
bool IsUnit(const QString &t) {
    static const QSet<QString> units{"m", "meter", "meters", "metre", "metres", "s", "sec", "secs", "second", "seconds",
                                     "ms", "millisecond", "milliseconds", "km/h", "kmh", "kph", "km", "kilometers",
                                     "per", "hour", "minutes", "minute", "ticks", "tick"};
    return units.contains(t);
}
bool IsPunct(const QString &t) { return t == u"," || t == u"." || t == u";" || t == u"!" || t == u"?"; }
bool IsDirection(const QString &t) {
    static const QSet<QString> dirs{"front", "ahead", "behind", "back", "left", "right", "above", "below", "under",
                                    "over", "up", "down", "upwards", "downwards", "forward", "forwards", "backward",
                                    "backwards"};
    return dirs.contains(t);
}

// Stage 1: fillers, self-corrections, restarts and repetitions.
QStringList Repair(QStringList t, bool *retracted) {
    static const QSet<QString> fillers{"um", "umm", "uh", "uhh", "er", "erm", "hmm", "ah", "oh", "basically",
                                       "literally", "like"};
    QStringList out;
    for (int i = 0; i < t.size(); ++i) {
        if (fillers.contains(t[i])) continue;
        if (i + 1 < t.size() && ((t[i] == u"you" && t[i + 1] == u"know") || (t[i] == u"kind" && t[i + 1] == u"of") ||
                                 (t[i] == u"sort" && t[i + 1] == u"of"))) { ++i; continue; }
        out << t[i];
    }
    t = out;
    // Self-corrections: REPARANDUM [,] MARKER [,] REPAIR -> REPAIR.
    static const QList<QStringList> markers{
        {"no", "wait"}, {"wait", "no"}, {"i", "mean"}, {"make", "that"}, {"or", "rather"}, {"scratch", "that"},
        {"let", "me", "rephrase"}, {"no", "no"}, {"no"}, {"sorry"}, {"rather"}, {"correction"}, {"wait"}, {"actually"}};
    for (int guard = 0; guard < 8; ++guard) {
        int at = -1, len = 0;
        for (int i = 1; i < t.size() && at < 0; ++i) {
            for (const auto &m : markers) {
                if (i + m.size() > t.size()) continue;
                bool same = true;
                for (int k = 0; k < m.size(); ++k) same = same && t[i + k] == m[k];
                // A correction marker follows something and is set off by a pause
                // or stands between two values ("5 m no 6 m").
                if (!same) continue;
                const bool pauseBefore = IsPunct(t[i - 1]);
                const bool valueBefore = IsNumber(t[i - 1]) || IsUnit(t[i - 1]) || IsDirection(t[i - 1]);
                if (!pauseBefore && !valueBefore && m.first() != u"i" && m.first() != u"scratch" && m.first() != u"make")
                    continue;
                at = i; len = m.size(); break;
            }
        }
        if (at < 0) break;
        // "10 ahead actually , size ...": a weak marker that ends its clause is only an afterthought.
        if (len == 1 && (t[at] == u"wait" || t[at] == u"actually") && (at + 1 >= t.size() || IsPunct(t[at + 1])) &&
            at > 0 && !IsPunct(t[at - 1])) {
            t.removeAt(at);
            continue;
        }
        int r = at + len;
        while (r < t.size() && IsPunct(t[r])) ++r;
        int stop = r;
        while (stop < t.size() && !IsPunct(t[stop])) ++stop;
        QStringList repair = t.mid(r, stop - r);
        // "make it 7.9 behind": the value is the correction.
        if (repair.size() > 2 && repair[0] == u"make" && (repair[1] == u"it" || repair[1] == u"that") &&
            (IsNumber(repair[2]) || IsDirection(repair[2]))) {
            t = t.mid(0, r) + repair.mid(2) + t.mid(stop);
            stop -= 2;
            repair = repair.mid(2);
        }
        // "wait" and "actually" are often only a pause: they correct only what
        // the repair can replace (same shape, a placement, the same verb or noun).
        const bool weak = len == 1 && (t[at] == u"wait" || t[at] == u"actually");
        const auto keepBoth = [&] { t = t.mid(0, at) + t.mid(at + len); };
        static const QSet<QString> giveUp{"forget", "never", "cancel", "nothing", "stop", "don't", "do"};
        if (repair.isEmpty() || giveUp.contains(repair.first())) { *retracted = true; return {}; }
        int end = at;  // reparandum ends before the marker (and its pause)
        while (end > 0 && IsPunct(t[end - 1])) --end;
        int start = -1;
        if (t[at] == u"scratch" || (t[at] == u"let" && t.value(at + 1) == u"me")) {
            start = 0;  // start over
        } else if (std::any_of(repair.begin(), repair.end(), [](const QString &w) { return IsDirection(w); }) &&
                   std::any_of(repair.begin(), repair.end(), [](const QString &w) { return IsNumber(w); })) {
            // A placement corrects the placement before it, in either order
            // ("behind 12 , wait , 10 ahead"; "behind the car by 8.2 m ... 7.9 behind").
            int dir = -1, num = -1;
            for (int i = end - 1; i >= 0 && !IsPunct(t[i]) && (dir < 0 || num < 0); --i) {
                if (dir < 0 && IsDirection(t[i])) dir = i;
                if (num < 0 && IsNumber(t[i])) num = i;
            }
            if (dir >= 0 && num >= 0) {
                start = std::min(dir, num);
                int last = std::max(dir, num);
                if (last + 1 < end && IsUnit(t[last + 1])) ++last;
                // placement replaced; the rest of that clause stays; the marker and the repair's own place go
                t = t.mid(0, start) + repair + t.mid(last + 1, end - last - 1) + t.mid(stop);
                continue;
            }
            if (weak) { keepBoth(); continue; }
        } else if (IsNumber(repair.first())) {
            // The same shape before the marker ("11 by 4 ; no , 10 by 4"): numbers
            // where the repair has numbers, the same words elsewhere.
            const auto shapeOf = [&](const QString &w) { return IsNumber(w) ? QStringLiteral("#") : w; };
            int span = 1;
            while (span < repair.size() && (IsNumber(repair[span]) || repair[span] == u"by" || repair[span] == u"x" ||
                                            repair[span] == u"to" || repair[span] == u"and" || IsUnit(repair[span]))) ++span;
            // "10 by 4 , no wait , 9.5 by 4 meters": a unit at the end of the repair need not be in what it corrects.
            int shape = span;
            while (shape > 1 && IsUnit(repair[shape - 1])) --shape;
            for (int sp : {span, shape}) {
                for (int i = end - sp; i >= 0 && start < 0 && sp > 1; --i) {
                    bool same = true;
                    for (int k = 0; k < sp && same; ++k) same = shapeOf(t[i + k]) == shapeOf(repair[k]);
                    if (same) start = i;
                }
                if (start >= 0 || sp == shape) break;
            }
            if (start < 0 && weak) { keepBoth(); continue; }
            for (int i = end - 1; i >= 0 && start < 0; --i) if (IsNumber(t[i])) start = i;
        } else if (IsDirection(repair.first())) {
            for (int i = end - 1; i >= 0 && start < 0; --i) if (IsDirection(t[i])) start = i;
            // "5 metres left of the car , left , sorry , right": the same direction said again corrects with it.
            if (start >= 0) {
                int k = start - 1;
                while (k >= 0 && IsPunct(t[k])) --k;
                if (k < start - 1) {
                    for (int j = k, n = 0; j >= 0 && n < 6 && !(t[j] == u"and" || t[j] == u"then"); --j, ++n)
                        if (t[j] == t[start]) {
                            // keep the clause, put the repair's direction in place of the first one
                            t[j] = repair.first();
                            repair = repair.mid(1);
                            t = t.mid(0, k + 1) + repair + t.mid(stop);
                            start = -2;
                            break;
                        }
                }
            }
            if (start == -2) continue;
        } else {
            static const QSet<QString> verbs{"turn", "switch", "set", "show", "hide", "open", "close", "start", "stop", "use",
                                             "make", "play", "pause", "add", "remove", "delete", "enable", "disable", "rename",
                                             "save", "export", "copy", "list", "go", "jump", "select", "change", "put", "clear",
                                             "reset", "undo", "duplicate", "move", "restart", "evaluate", "ping", "share"};
            static const QSet<QString> function{"as", "to", "at", "the", "a", "an", "by", "in", "of", "for", "from", "called",
                                                "named", "into", "on", "with", "and"};
            for (int i = end - 1; i >= 0 && start < 0; --i) if (t[i] == repair.first()) start = i;
            if (start < 0 && verbs.contains(repair.first())) {
                // A new command replaces the clause it corrects.
                start = end;
                while (start > 0 && !IsPunct(t[start - 1]) && t[start - 1] != u"and" && t[start - 1] != u"then") --start;
                if (weak) {
                    // ... unless it is about something else ("timeframe 3 to 6 first ... actually make a box target").
                    static const QSet<QString> nouns{"box", "target", "window", "timeframe", "frame", "size", "condition",
                        "tab", "pass", "passes", "search", "setup", "panel", "replay", "map", "input", "inputs", "camera", "speed"};
                    bool shared = false;
                    for (int i = start; i < end && !shared; ++i)
                        shared = t[i] == repair.first() || (nouns.contains(t[i]) && repair.contains(t[i])) ||
                                 (!function.contains(t[i]) && !verbs.contains(t[i]) && t[i].size() > 2 && repair.contains(t[i]));
                    if (!shared) { keepBoth(); continue; }
                }
            }
            if (start < 0) {
                start = end;
                for (int k = 0; k < repair.size() && start > 0 && !function.contains(t[start - 1]) && !IsPunct(t[start - 1]); ++k) --start;
            }
        }
        if (start < 0) { *retracted = true; return {}; }
        t = t.mid(0, start) + t.mid(r);
    }
    // Restarts and repetitions: "set a , set a box" / "the the box".
    for (bool changed = true; changed;) {
        changed = false;
        for (int n = 4; n >= 1 && !changed; --n)
            for (int i = 0; i + 2 * n <= t.size() && !changed; ++i) {
                int j = i + n;
                const bool pause = j < t.size() && IsPunct(t[j]);
                if (pause) ++j;
                if (j + n > t.size()) continue;
                bool same = true;
                for (int k = 0; k < n; ++k) same = same && t[i + k] == t[j + k] && !IsNumber(t[i + k]);
                if (same) { t = t.mid(0, i) + t.mid(j); changed = true; }
            }
    }
    return t;
}

// A statement is context, not a command: "i m recording", "this run is faster", "i m done with this
// workspace". Not when it holds a negation, condition, hedge, wish, time or number the request would lose.
bool IsStatement(const QString &c) {
    static const auto statement = Rx(
        R"(^(?:i\s*'?\s*m|i am|we\s*'?\s*re|we are|it\s*'?\s*s|it is|this is|that\s*'?\s*s|that is|thats|there\s*'?\s*s|there is|because|cause|since)\b(?!\s+(?:going to|about to)\b)|^(?:this|that|the|my|our|these|those)(?:\s+\w+){1,3}\s+(?:is|are|was|were|seems|looks|feels)\b)");
    static const auto risk = Rx(
        R"(\b(?:not|never|no|don|didn|won|if|unless|only|when|whenever|until|wait|cancel|instead|but|or|tomorrow|tonight|later|soon|want|need|like)\b|n't|\d)");
    return statement.match(c).hasMatch() && !risk.match(c).hasMatch();
}

// Stage 2: clauses. Joiners split, except "and" between two numbers
// ("between 6.3 and 7 seconds") and a pause inside a size ("5 m , by 2").
QList<QStringList> Clauses(const QStringList &t) {
    QList<QStringList> out;
    QStringList cur;
    const auto flush = [&] { if (!cur.isEmpty()) out << cur; cur.clear(); };
    for (int i = 0; i < t.size(); ++i) {
        const auto &w = t[i];
        const bool numberBefore = i > 0 && (IsNumber(t[i - 1]) || IsUnit(t[i - 1]));
        const bool numberAfter = i + 1 < t.size() && IsNumber(t[i + 1]);
        if (IsPunct(w)) { flush(); continue; }
        if (w == u"and" && numberBefore && numberAfter) { cur << w; continue; }  // "6.3 and 7 seconds"
        if (w == u"and") {
            flush();
            if (i + 1 < t.size() && t[i + 1] == u"then") ++i;
            continue;
        }
        // "after that", "afterwards", "next", "finally", "once that is done", "followed by".
        if (w == u"after" && i + 1 < t.size() && (t[i + 1] == u"that" || t[i + 1] == u"this")) { flush(); ++i; continue; }
        if (w == u"once" && i + 2 < t.size() && t[i + 1] == u"that" && (t[i + 2] == u"is" || t[i + 2] == u"done")) {
            flush(); i += t.value(i + 3) == u"done" ? 3 : 2; continue; }
        if (w == u"followed" && i + 1 < t.size() && t[i + 1] == u"by") { flush(); ++i; continue; }
        static const QSet<QString> nextVerbs{"set", "make", "show", "hide", "open", "close", "list", "start", "stop", "add",
            "remove", "use", "put", "go", "play", "pause", "enable", "disable", "save", "rename", "change", "switch", "turn",
            "place", "create", "give", "let", "i", "we", "please", "can", "could"};
        if (w == u"next" && !(i + 1 >= t.size() || IsPunct(t[i + 1]) || nextVerbs.contains(t[i + 1]))) { cur << w; continue; }
        if ((w == u"afterwards" || w == u"afterward" || w == u"finally" || w == u"lastly" || w == u"next") &&
            (cur.isEmpty() || i == 0 || IsPunct(t[i - 1]) || t[i - 1] == u"and" || t[i - 1] == u"then")) { flush(); continue; }
        if ((w == u"then" || w == u"also" || w == u"plus") && !cur.isEmpty()) { flush(); continue; }
        // "this run is faster so use ...": the statement before "so" is context.
        if (w == u"so" && !cur.isEmpty() && t.value(i + 1) != u"that" && IsStatement(cur.join(u' '))) { cur.clear(); continue; }
        if (w == u"also" || w == u"then" || w == u"plus" || w == u"so" || w == u"and" || w == u"first") continue;
        cur << w;
    }
    flush();
    return out;
}

// Comparison words -> operator; "not" flips.
QString Operator(QString words, bool *ok) {
    words = words.simplified();
    *ok = true;
    static const QList<QPair<QRegularExpression, QString>> ops{
        {Rx(R"(^(?:greater than or equal to|more than or equal to|higher than or equal to|above or equal to|at least|no less than|not less than|not lower than|not below|>=)$)"), ">="},
        {Rx(R"(^(?:less than or equal to|lower than or equal to|below or equal to|at most|no more than|not more than|not higher than|not above|<=)$)"), "<="},
        {Rx(R"(^(?:not equal to|not|different from|other than|!=)$)"), "!="},
        {Rx(R"(^(?:higher than|greater than|bigger than|larger than|more than|above|over|exceeding|exceeds|beyond|>)$)"), ">"},
        {Rx(R"(^(?:lower than|less than|smaller than|below|under|beneath|<)$)"), "<"},
        {Rx(R"(^(?:equal to|equals|equal|exactly|=|==)$)"), "="}};
    for (const auto &[rx, op] : ops)
        if (rx.match(words).hasMatch()) return op;
    *ok = false;
    return {};
}

QString Flip(const QString &op) {
    static const QHash<QString, QString> f{{">", "<="}, {"<", ">="}, {">=", "<"}, {"<=", ">"}, {"=", "!="}, {"!=", "="}};
    return f.value(op);
}

// One condition clause -> condition-language expression, or empty.
QString Condition(QString c, bool negated) {
    c = c.simplified();
    static const auto negativeWord = Rx(R"(\b(?:negative|minus)\s+(?=\d))");
    c.replace(negativeWord, QStringLiteral("-"));
    // Comparisons on car quantities: "car y higher than 87", "x to be greater than or equal to 3".
    static const auto cmp = Rx(
        R"((?:the\s+)?(?:car\s*(?:'s\s*)?)?(?:(x|y|z)|(height|altitude|elevation)|(speed|velocity))(?:\s+(?:position|coordinate|coord|value|component|axis))?(?:\s+(x|y|z))?(?:\s+(?:speed|velocity))?\s+(?:is\s+|be\s+|being\s+|must\s+be\s+|should\s+be\s+|has\s+to\s+be\s+|to\s+be\s+|of\s+|stays?\s+|remains?\s+)?((?:not\s+)?(?:greater|higher|bigger|larger|more|less|lower|smaller|above|over|below|under|beneath|exceeding|exceeds|beyond|equal|equals|exactly|at least|at most|no less|no more|different|other)(?:\s+than)?(?:\s+or\s+equal)?(?:\s+to)?|>=|<=|!=|==|=|>|<)\s*)" "(-?\\d+(?:\\.\\d+)?)" R"((?:\s*(km/h|kmh|kph|kilometers per hour|m/s|meters per second|metres per second|m|meters|metres))?$)");
    if (const auto m = cmp.match(c); m.hasMatch() && m.capturedStart() == 0) {
        bool ok = false;
        QString op = Operator(m.captured(5), &ok);
        if (!ok) return {};
        if (negated) op = Flip(op);
        const auto value = m.captured(6);
        if (!m.captured(3).isEmpty()) {  // speed / velocity
            if (!m.captured(4).isEmpty()) return QStringLiteral("car.velocity.%1 %2 %3").arg(m.captured(4), op, value);
            const auto unit = m.captured(7);
            if (unit.startsWith(u"m/") || unit.startsWith(u"meters per") || unit.startsWith(u"metres per"))
                return QStringLiteral("car.speed %1 %2").arg(op, value);
            return QStringLiteral("kmh(car.speed) %1 %2").arg(op, value);
        }
        const QString axis = !m.captured(1).isEmpty() ? m.captured(1).toLower() : QStringLiteral("y");
        return QStringLiteral("car.position.%1 %2 %3").arg(axis, op, value);
    }
    // "less than 200 km/h": a speed comparison without its subject.
    static const auto bareSpeed = Rx(R"(^((?:not\s+)?(?:greater|higher|more|faster|less|lower|slower|above|over|below|under|at least|at most)(?:\s+than)?(?:\s+or\s+equal)?(?:\s+to)?)\s+)" "(-?\\d+(?:\\.\\d+)?)" R"(\s*(km/h|kmh|kph|mph)$)");
    if (const auto m = bareSpeed.match(c); m.hasMatch()) {
        bool ok = false;
        QString words = m.captured(1);
        words.replace(QStringLiteral("faster"), QStringLiteral("greater")).replace(QStringLiteral("slower"), QStringLiteral("less"));
        QString op = Operator(words, &ok);
        if (ok) { if (negated) op = Flip(op); return QStringLiteral("kmh(car.speed) %1 %2").arg(op, m.captured(2)); }
    }
    // Curated conditions.
    struct Phrase { QRegularExpression rx; const char *expr; const char *negatedExpr; };
    static const QList<Phrase> table{
        {Rx(R"(\b(?:travel(?:l)?ing|moving|going|heading|driving|flying)\s+(?:up|upwards|upward|uphill)\b|\b(?:upwards|upward|uphill|climbing|rising|ascending)\b|^(?:up|going up)$)"),
         "car.velocity.y > 0", "car.velocity.y <= 0"},
        {Rx(R"(\b(?:travel(?:l)?ing|moving|going|heading|driving)\s+(?:down|downwards|downward|downhill)\b|\b(?:downwards|downward|downhill|falling|descending|dropping)\b|^(?:down|going down)$)"),
         "car.velocity.y < 0", "car.velocity.y >= 0"},
        {Rx(R"(\b(?:sliding|drifting|skidding)\b)"), "car.sliding = 1", "car.sliding = 0"},
    };
    // A phrase holds the whole condition: what is left must be filler
    // ("the car must be happy while travelling upward" is not "upward").
    static const QSet<QString> filler{"the", "car", "is", "be", "being", "must", "should", "when", "while", "it", "we",
        "are", "moving", "going", "travelling", "traveling", "heading", "driving", "flying", "still", "always", "only",
        "in", "a", "an", "keep", "keeps", "stay", "stays", "its", "has", "have", "to", "needs", "need", "so", "that",
        "were", "was", "currently", "condition", "require", "required", "once", "i", "am", "i'm", "im", "we", "we're"};
    const auto onlyFiller = [&](const QRegularExpressionMatch &m) {
        for (const auto &w : (c.left(m.capturedStart()) + u' ' + c.mid(m.capturedEnd())).split(u' ', Qt::SkipEmptyParts))
            if (!filler.contains(w)) return false;
        return true;
    };
    for (const auto &p : table)
        if (const auto m = p.rx.match(c); m.hasMatch() && onlyFiller(m)) return QString::fromLatin1(negated ? p.negatedExpr : p.expr);
    static const auto gear = Rx(R"(\b(?:in\s+)?gear\s+(\d)\b|\b(\d)(?:st|nd|rd|th)\s+gear\b)");
    if (const auto m = gear.match(c); m.hasMatch() && onlyFiller(m))
        return QStringLiteral("car.gear %1 %2").arg(negated ? QStringLiteral("!=") : QStringLiteral("="),
                                                    m.captured(1).isEmpty() ? m.captured(2) : m.captured(1));
    static const auto cps = Rx(R"(\b(after|past|before)\s+(?:the\s+)?(?:checkpoint|cp)\s+(\d+)\b|\b(after|past|before)\s+(?:the\s+)?(\d+)(?:st|nd|rd|th)\s+(?:checkpoint|cp)\b)");
    if (const auto m = cps.match(c); m.hasMatch() && onlyFiller(m)) {
        const auto when = m.captured(1).isEmpty() ? m.captured(3) : m.captured(1);
        const auto n = m.captured(2).isEmpty() ? m.captured(4) : m.captured(2);
        QString op = when == u"before" ? QStringLiteral("<") : QStringLiteral(">=");
        if (negated) op = Flip(op);
        return QStringLiteral("car.cps %1 %2").arg(op, n);
    }
    static const auto reached = Rx(R"(\b(?:checkpoint|cp)\s+(\d+)\s+(?:is\s+|has\s+been\s+|was\s+)?(?:reached|passed|taken|crossed)\b)");
    if (const auto m = reached.match(c); m.hasMatch() && onlyFiller(m))
        return QStringLiteral("car.cps %1 %2").arg(negated ? QStringLiteral("<") : QStringLiteral(">="), m.captured(1));
    static const auto inside = Rx(R"(\b(?:inside|in|within)\s+(box\s*\d+|shape\s*\d+)\b)");
    if (const auto m = inside.match(c); m.hasMatch() && !negated && onlyFiller(m))
        return QStringLiteral("inside(%1)").arg(QString(m.captured(1)).remove(u' '));
    return {};
}

struct Parsed {
    QList<LocalProgramStep> steps;
    QString unknown;
    int dropped = 0;  // statement clauses left out
};

// The same command said twice ("previous tab, uh, go back one tab") is one command.
bool SameCommand(const LocalIntent &a, const LocalIntent &b) {
    const bool plain = !a.replayEvent && !a.replayChoice && !a.passWindow && !a.openedReplaySeek &&
                       !b.replayEvent && !b.replayChoice && !b.passWindow && !b.openedReplaySeek;
    return plain && a.action == b.action && a.argument == b.argument && a.integer == b.integer && a.rate == b.rate &&
           a.optionValue == b.optionValue && a.predicate.channel == b.predicate.channel &&
           a.predicate.access == b.predicate.access && a.pickupReference == b.pickupReference &&
           a.replayFollowup == b.replayFollowup;
}

// Stage 3: one clause.
bool Clause(const QString &clause, Parsed &out) {
    QString c = clause.simplified();
    static const auto courtesy = Rx(R"(^(?:please|thanks|thank you|cheers|ok|okay|right|alright|so|well|now|yeah|yes)$)");
    if (c.isEmpty() || courtesy.match(c).hasMatch()) return true;
    static const auto lead = Rx(R"(^(?:and\s+|also\s+|then\s+|oh\s+|plus\s+|please\s+|can you\s+|could you\s+|i want(?: you)? to\s+|i need(?: you)? to\s+|i would like(?: you)? to\s+|let us\s+|go ahead and\s+|(?:the\s+)?command\s+(?=[a-z]))+)");
    c.remove(lead);
    // "first" said as a word of order ("first set the box ...", "size first: 2 by 6") is no value.
    static const auto firstWord = Rx(R"(^(?:1st|first|firstly)\s*[:,]?\s+(?=(?:set|make|put|place|add|use|create|give|change|switch|turn|the box|a box|box|size|dimensions?|window|timeframe|time frame)\b)|\s*\b(?:1st|first)\s*:\s*)");
    c.replace(firstWord, QStringLiteral(" "));
    c = c.simplified();
    static const auto tail = Rx(R"(\s+(?:please|for me|thanks|as well|too|also|afterward|afterwards|after that|quick|quickly|now|right now|then|i guess|i suppose|i think|again|let us move|let us go|go|first|1st|at first|to start|to begin)$)");
    c.remove(tail);
    bool matched = false;
    // Placement relative to the car.
    static const auto place = Rx(
        R"((?:(?:that\s+is|that's|which\s+is|placed|place\s+it|put\s+it|set\s+it|centred|centered|positioned)\s+)?(?:about\s+|roughly\s+|around\s+)?)" "(\\d+(?:\\.\\d+)?)"
        R"(\s*(?:meters?|metres?|m)?(?![a-z])\s+(in front of|ahead of|forward of|before|behind|back from|to the left of|left of|on the left of|to the right of|right of|on the right of|above|over|on top of|below|under|beneath|underneath)\s+(?:the\s+)?(?:car|vehicle|it|me|us)\b)");
    // Without "the car" ("4 m ahead", "ahead 8", "centred 4 overhead"): only about a box.
    const bool aboutBox = c.contains(QRegularExpression(QStringLiteral(R"(\b(?:box|centre|center|centred|centered|it|its)\b)"))) ||
                          std::any_of(out.steps.begin(), out.steps.end(), [](const LocalProgramStep &s) {
                              return s.kind == u"target" || s.kind == u"box_place" || s.kind == u"box_size"; });
    static const auto placeLoose = Rx(
        R"((?:(?:centred|centered|positioned|placed|place|put|set)\s+(?:it\s+|its\s+cent(?:re|er)\s+)?)?(?:(\d+(?:\.\d+)?)\s*(?:meters?|metres?|m)?(?![a-z])\s*(?:to\s+the\s+)?(ahead|forward|forwards|in front|behind|back|backwards|above|overhead|over|up|upwards|below|under|beneath|down|downwards|left|right)|(ahead|forward|in front|behind|back|above|overhead|up|below|under|down|left|right)\s+(?:by\s+)?(\d+(?:\.\d+)?)\s*(?:meters?|metres?|m)?(?![a-z]))(?:\s+(?:of|from)\s+(?:the\s+)?(?:car|vehicle|it|me|us))?\b(?!\s*(?:km|kph|kmh|mph|kilomet|per|an hour|seconds?|secs?|s\b|ms|ticks?)))");
    for (int again = 0; again < 3 && aboutBox && !place.match(c).hasMatch(); ++again) {
        if (const auto m = placeLoose.match(c); m.hasMatch() && !c.contains(QRegularExpression(QStringLiteral(R"(\b(?:seconds?|secs?|ticks?|ms|minutes?)\b)")))) {
            const double d = (m.captured(1).isEmpty() ? m.captured(4) : m.captured(1)).toDouble();
            const auto where = (m.captured(2).isEmpty() ? m.captured(3) : m.captured(2)).toLower();
            double ahead = 0, up = 0, left = 0;
            if (where == u"left") left = d;
            else if (where == u"right") left = -d;
            else if (where.contains(u"ahead") || where.contains(u"forward") || where.contains(u"front")) ahead = d;
            else if (where.contains(u"behind") || where.contains(u"back")) ahead = -d;
            else if (where.contains(u"above") || where.contains(u"over") || where.startsWith(u"up")) up = d;
            else up = -d;
            out.steps.append({QStringLiteral("box_place"), QJsonObject{{"ahead_m", ahead}, {"left_m", left}, {"up_m", up}}, {}});
            c = (c.left(m.capturedStart()) + u' ' + c.mid(m.capturedEnd())).simplified();
            matched = true;
        } else break;
    }
    if (const auto m = place.match(c); m.hasMatch()) {
        const double d = m.captured(1).toDouble();
        const auto where = m.captured(2).toLower();
        double ahead = 0, left = 0, up = 0;
        if (where.contains(u"front") || where.contains(u"ahead") || where.contains(u"forward") || where == u"before") ahead = d;
        else if (where.contains(u"behind") || where.contains(u"back")) ahead = -d;
        else if (where.contains(u"left")) left = d;
        else if (where.contains(u"right")) left = -d;
        else if (where.contains(u"above") || where.contains(u"over") || where.contains(u"top")) up = d;
        else up = -d;
        out.steps.append({QStringLiteral("box_place"), QJsonObject{{"ahead_m", ahead}, {"left_m", left}, {"up_m", up}}, {}});
        c = (c.left(m.capturedStart()) + u' ' + c.mid(m.capturedEnd())).simplified();
        matched = true;
    }
    // Size "A by B [by C]".
    static const auto size = Rx(
        R"((?:(?:with\s+)?(?:a\s+)?(?:size|dimensions?)\s+(?:of\s+)?|(?:make\s+it\s+|it\s+is\s+|that\s+is\s+|and\s+)?)?)" "(\\d+(?:\\.\\d+)?)"
        R"(\s*(?:meters?|metres?|m)?(?![a-z])\s*(?:long\s*)?(?:by|x|times)\s*)" "(\\d+(?:\\.\\d+)?)"
        R"(\s*(?:meters?|metres?|m)?(?![a-z])\s*(?:wide\s*)?(?:(?:by|x|times)\s*)" "(\\d+(?:\\.\\d+)?)" R"(\s*(?:meters?|metres?|m)?(?![a-z])\s*(?:high|tall)?)?(?:\s+(?:in\s+)?size|\s+big|\s+wide)?)");
    if (const auto m = size.match(c); m.hasMatch()) {
        QJsonObject f{{"length_m", m.captured(1).toDouble()}, {"width_m", m.captured(2).toDouble()}};
        f.insert(QStringLiteral("height_m"), m.captured(3).isEmpty() ? QJsonValue() : QJsonValue(m.captured(3).toDouble()));
        out.steps.append({QStringLiteral("box_size"), f, {}});
        c = (c.left(m.capturedStart()) + u' ' + c.mid(m.capturedEnd())).simplified();
        matched = true;
    }
    // Size with each value named: "3 wide by 7 long", "7 long and 3 wide by 2 high".
    static const auto sizeNamed = Rx(
        R"((?:(?:with\s+)?(?:a\s+)?(?:size|dimensions?)\s+(?:of\s+)?|make\s+it\s+)?)" "(\\d+(?:\\.\\d+)?)"
        R"(\s*(?:meters?|metres?|m)?\s*(wide|long|high|tall)\s*(?:by|x|and|,)?\s*)" "(\\d+(?:\\.\\d+)?)"
        R"(\s*(?:meters?|metres?|m)?\s*(wide|long|high|tall)(?:\s*(?:by|x|and|,)?\s*)" "(\\d+(?:\\.\\d+)?)"
        R"(\s*(?:meters?|metres?|m)?\s*(wide|long|high|tall))?\b)");
    if (!std::any_of(out.steps.begin(), out.steps.end(), [](const LocalProgramStep &s) { return s.kind == u"box_size"; }))
        if (const auto m = sizeNamed.match(c); m.hasMatch()) {
            QHash<QString, double> v;
            bool clash = false;
            for (int k : {2, 4, 6}) {
                if (m.captured(k).isEmpty()) continue;
                QString name = m.captured(k).toLower();
                if (name == u"tall") name = QStringLiteral("high");
                clash = clash || v.contains(name);
                v.insert(name, m.captured(k - 1).toDouble());
            }
            if (!clash && v.contains(QStringLiteral("long")) && v.contains(QStringLiteral("wide"))) {
                QJsonObject f{{"length_m", v.value(QStringLiteral("long"))}, {"width_m", v.value(QStringLiteral("wide"))}};
                f.insert(QStringLiteral("height_m"), v.contains(QStringLiteral("high")) ? QJsonValue(v.value(QStringLiteral("high"))) : QJsonValue());
                out.steps.append({QStringLiteral("box_size"), f, {}});
                c = (c.left(m.capturedStart()) + u' ' + c.mid(m.capturedEnd())).simplified();
                matched = true;
            }
        }
    // Target window.
    static const auto window = Rx(
        R"((?:set\s+|make\s+|put\s+|change\s+)?(?:the\s+|a\s+)?\b(?:time\s*frame|timeframe|time window|evaluation window|target window|window|time range|range)\s*(?:to|of|from|at|between|is|as)?\s*(?:from\s+|between\s+)?)" "(\\d+(?:\\.\\d+)?)"
        R"(\s*(?:seconds?|secs?|s)?(?![a-z])\s*(?:to|until|till|through|and|-)\s*)" "(\\d+(?:\\.\\d+)?)" R"(\s*(?:seconds?|secs?|s)?(?![a-z]))");
    static const auto window2 = Rx(
        R"((?:\b(?:set|make)\s+)?(?:\bthe\s+)?\b(?:inputs?|input changes?|changes?|modifications?)\s+(?:can\s+|may\s+|should\s+|only\s+)*(?:change\s+|be changed\s+|happen\s+|vary\s+)?(?:only\s+)?(?:from\s+|between\s+)?)" "(\\d+(?:\\.\\d+)?)"
        R"(\s*(?:seconds?|secs?|s)?(?![a-z])\s*(?:to|until|till|through|and|-)\s*)" "(\\d+(?:\\.\\d+)?)" R"(\s*(?:seconds?|secs?|s)?(?![a-z]))");
    if (!window.match(c).hasMatch()) {
        if (const auto m = window2.match(c); m.hasMatch()) {
            const double a = m.captured(1).toDouble(), b = m.captured(2).toDouble();
            if (!(b > a)) { out.unknown = clause; return false; }
            out.steps.append({QStringLiteral("window"), QJsonObject{{"from_s", a}, {"to_s", b}}, {}});
            c = (c.left(m.capturedStart()) + u' ' + c.mid(m.capturedEnd())).simplified();
            matched = true;
        }
    }
    // In a program that sets up a search, a time range is the input window: "from 3 to 4.6 seconds",
    // "between 13.4 and 16.9", "in the 2.3 to 7 window".
    const bool setupBefore = std::any_of(out.steps.begin(), out.steps.end(), [](const LocalProgramStep &s) { return s.kind != u"command"; });
    static const auto windowBare = Rx(
        R"(^(?:(?:with|and|only)\s+)?(?:the\s+)?(?:inputs?\s+(?:changing|changes?|can\s+change|may\s+change|to\s+change|change)\s+)?(?:from|between)\s+)" "(\\d+(?:\\.\\d+)?)"
        R"(\s*(?:seconds?|secs?|s)?(?![a-z])\s*(?:to|until|till|through|and|-)\s*)" "(\\d+(?:\\.\\d+)?)" R"(\s*(?:seconds?|secs?|s)?(?![a-z])$)");
    static const auto windowAfter = Rx(
        R"(^(?:in\s+|with\s+|use\s+)?(?:the\s+|a\s+)?)" "(\\d+(?:\\.\\d+)?)" R"(\s*(?:seconds?|secs?|s)?(?![a-z])\s*(?:to|until|till|through|-)\s*)"
        "(\\d+(?:\\.\\d+)?)" R"(\s*(?:seconds?|secs?|s)?(?![a-z])\s*(?:input\s+|time\s+|modification\s+)?window$)");
    if (!window.match(c).hasMatch() && (setupBefore || matched))
        for (const auto *rx : {&windowBare, &windowAfter})
            if (const auto m = rx->match(c); m.hasMatch()) {
                const double a = m.captured(1).toDouble(), b = m.captured(2).toDouble();
                if (!(b > a)) { out.unknown = clause; return false; }
                out.steps.append({QStringLiteral("window"), QJsonObject{{"from_s", a}, {"to_s", b}}, {}});
                c.clear();
                matched = true;
                break;
            }
    if (const auto m = window.match(c); m.hasMatch()) {
        const double a = m.captured(1).toDouble(), b = m.captured(2).toDouble();
        if (!(b > a)) { out.unknown = clause; return false; }
        out.steps.append({QStringLiteral("window"), QJsonObject{{"from_s", a}, {"to_s", b}}, {}});
        c = (c.left(m.capturedStart()) + u' ' + c.mid(m.capturedEnd())).simplified();
        matched = true;
    }
    // Box target (after the size and placement are taken out: "put a 4 by 3 box").
    static const auto box = Rx(R"(^(?:set|make|use|add|put|place|create|draw|give me|i want|we need|need|switch to|change to|go with|target|configure|set up|setup)?\s*(?:(?:the|this|my|our)\s+)?(?:target\s+(?:to\s+|as\s+|is\s+)?|it\s+)?(?:a|an|the|one)?\s*(?:new\s+)?(?:box|cube|cuboid)(?:\s+(?:target|trigger|goal))?(?:\s+(?:as\s+)?(?:the\s+)?target)?\b)");
    if (const auto m = box.match(c); m.hasMatch()) {
        out.steps.append({QStringLiteral("target"), QJsonObject{{"kind", "box"}}, {}});
        c = (c.left(m.capturedStart()) + u' ' + c.mid(m.capturedEnd())).simplified();
        matched = true;
    }
    // Framing words left around the extracted values ("put the box centre",
    // "set the box size", "make the target", "set the input change window").
    if (matched) {
        static const QSet<QString> framing{"put", "place", "set", "make", "the", "a", "an", "box", "centre", "center", "its",
            "it", "size", "sized", "dimensions", "dimension", "to", "of", "at", "target", "input", "inputs", "change",
            "changes", "window", "timeframe", "time", "frame", "can", "only", "from", "require", "required", "with", "be",
            "is", "should", "must", "centred", "centered", "positioned", "position", "located", "location", "metres",
            "meters", "m", "please", "this", "that", "up", "new", "trigger", "goal", "as", "my", "our", "range",
            "evaluation", "modification", "modifications", "where", "go", "goes", "here", "there", "now", "use", "let", "allow",
            "allowed", "permit"};
        bool onlyFraming = true;
        for (const auto &w : c.split(u' ', Qt::SkipEmptyParts)) onlyFraming = onlyFraming && framing.contains(w);
        if (onlyFraming) c.clear();
    }
    // Conditions: "the car must be travelling upwards", "having condition for x to be ...".
    // Only where the clause says so (condition words, the car as subject) or
    // other setup steps came first: "slow down" is a playback command.
    if (c.isEmpty()) return matched;
    static const auto condLead = Rx(
        R"(^(?:(?:with|having|add|set|put|use|make|require|requires|required)\s+)?(?:a\s+|the\s+)?(?:(?:condition|conditions|constraint|requirement)\b)?\s*(?:(?:that|where|of|for|so that)\b|:)?\s*(?:the\s+)?(?:(?:car|it)\b)?\s*(?:(?:must|should|has to|needs to|need to|have to|is|be|are|stays?|keeps?|remains?)\b)?\s*(?:(?:be|being|keep|stay)\b)?\s*)");
    static const auto conditionWords = Rx(R"(\b(?:condition|conditions|constraint|must|should|has to|needs to|while|only when|only if|the car is|the car must|car must|car should|require|requires|required|requirement|need|needs)\b|^(?:car\s+)?(?:x|y|z|speed|velocity|height)\b|[<>=]|^(?:after|past|before)\s+(?:the\s+)?(?:checkpoint|cp|\d))");
    const bool setupContext = std::any_of(out.steps.begin(), out.steps.end(),
                                          [](const LocalProgramStep &s) { return s.kind != u"command"; });
    const auto asCondition = [&]() -> QString {
        QString body = QString(c).remove(condLead).simplified();
        static const auto onlyWhen = Rx(R"(^(?:only\s+)?(?:while|when|whenever)\s+(?:the\s+)?(?:car\s+)?(?:is\s+)?)");
        body.remove(onlyWhen);
        static const auto notWord = Rx(R"(\b(?:not|never|isn't|is not|mustn't|must not|shouldn't)\b)");
        bool negated = false;
        if (notWord.match(body).hasMatch()) { negated = true; body.remove(notWord); body = body.simplified(); }
        return Condition(body, negated);
    };
    if (conditionWords.match(c).hasMatch() || matched || setupContext) {
        QString expr;
        static const auto orWord = Rx(R"(\s+or\s+(?!(?:equal|more|less|greater|higher|lower|above|below|over|under|bigger|smaller)\b))");
        if (orWord.match(c).hasMatch()) {
            // "falling or gear 2": one condition; every part must be one.
            QStringList parts;
            const auto whole = c;
            for (const auto &part : whole.split(orWord, Qt::SkipEmptyParts)) {
                c = part.simplified();
                const auto e = asCondition();
                if (e.isEmpty()) { parts.clear(); break; }
                parts << e;
            }
            c = whole;
            if (parts.size() >= 2) expr = parts.join(QStringLiteral(" or "));
        } else {
            expr = asCondition();
        }
        if (!expr.isEmpty()) {
            out.steps.append({QStringLiteral("condition"), QJsonObject{{"expr", expr}}, {}});
            return true;
        }
    }
    if (matched) { out.unknown = clause; return false; }
    // A statement is context, not a command: "i m recording", "i m done with this workspace".
    // Not once setup steps came first ("..., when y is over 250 and i m falling": "i" is the car), and never a
    // state of the car: such a clause must parse or the request is not understood.
    static const auto carState = Rx(R"(\b(?:falling|flying|airborne|in the air|rising|climbing|dropping|landing|sliding|drifting|skidding|spinning|turning|braking|accelerating|slowing|moving|going|on the ground|upside down|over|under|above|below|faster|slower|speed|gear)\b)");
    const bool afterSetup = std::any_of(out.steps.begin(), out.steps.end(), [](const LocalProgramStep &s) { return s.kind != u"command"; });
    if (IsStatement(c)) {
        static const auto firstPerson = Rx(R"(^(?:i\s*'?\s*m|i am|we\s*'?\s*re|we are)\b)");
        if (!afterSetup && !(firstPerson.match(c).hasMatch() && carState.match(c).hasMatch())) { ++out.dropped; return true; }
        out.unknown = clause;  // never a command ("i m recording" is not "export a video")
        return false;
    }
    // A whole catalog command.
    QString problem;
    if (auto intent = ParseLocalIntent(c, problem)) {  // the clause without courtesy ("too", "please")
        out.steps.append({QStringLiteral("command"), QJsonObject{}, intent});
        return true;
    }
    out.unknown = clause;
    return false;
}

int Rank(const QString &kind) {
    static const QStringList order{"target", "box_place", "box_size", "window", "condition", "command"};
    return order.indexOf(kind);
}

// Steps placed from the car (a box target alone goes at the car too).
bool PlacedFromCar(const QString &kind) {
    return kind == u"target" || kind == u"box_place" || kind == u"box_size" || kind == u"point_place_v1" ||
           kind == u"target_translate_v1";
}

bool FromPlayhead(const LocalIntent &intent) {
    using A = LocalAction;
    if (intent.action == A::TasBranchHere) return true;
    if (intent.action != A::PassWindow || !intent.passWindow) return false;
    const auto fromHere = [](const std::optional<ReplayEventReference> &event) {
        return event && (event->kind == ReplayEventKind::Current || event->kind == ReplayEventKind::Next ||
                         event->kind == ReplayEventKind::Previous);
    };
    return fromHere(intent.passWindow->startEvent) || fromHere(intent.passWindow->endEvent);
}
}  // namespace

bool IsLocalProgramOrderProblem(const QString &problem) {
    return problem.contains(QLatin1String(" first, then ")) && problem.endsWith(QLatin1String(" on its own. Nothing changed."));
}

QString LocalProgramOrderProblem(const QList<LocalProgramStep> &said) {
    using A = LocalAction;
    for (int i = 0; i < said.size(); ++i) {
        if (said[i].kind != u"command" || !said[i].command) continue;
        const A first = said[i].command->action;
        const auto firstEffect = LocalActionEffect(first);
        const bool view = firstEffect == LocalEffect::Read || firstEffect == LocalEffect::View;
        for (int j = i + 1; j < said.size(); ++j) {
            const auto &later = said[j];
            const bool command = later.kind == u"command";
            if (command && !later.command) continue;
            if (command) {
                const auto effect = LocalActionEffect(later.command->action);
                // Views keep their order among themselves, and a changing command already runs before the views.
                if (!view || effect == LocalEffect::Read || effect == LocalEffect::View) continue;
            }
            switch (first) {
            case A::TabNew: case A::TabDuplicate: case A::NextTab: case A::PreviousTab: case A::JumpTab: case A::TabByName:
                return QStringLiteral("Change the tab first, then say the rest on its own. Nothing changed.");
            case A::Seek: case A::Rewind: case A::Step: case A::InputJump: case A::JumpBack: case A::SelectRun:
                if (command ? FromPlayhead(*later.command) : PlacedFromCar(later.kind))
                    return QStringLiteral("Move the replay first, then say the rest on its own. Nothing changed.");
                break;
            case A::HistorySelect:
                if (command && (later.command->action == A::UseHistorySetup || later.command->action == A::HistoryKeep ||
                                later.command->action == A::OpenHistoryCopy))
                    return QStringLiteral("Select the History result first, then say the rest on its own. Nothing changed.");
                break;
            case A::ConditionClear:
                if (later.kind == u"condition")
                    return QStringLiteral("Clear the conditions first, then add the new one on its own. Nothing changed.");
                break;
            case A::PassReset: case A::PassAdd: case A::PassEnable: case A::PassSetOne: case A::PassRange:
                // The window goes to the passes that are on when it is set.
                if (later.kind == u"window" && !(first == A::PassSetOne && said[i].command->argument == u"off") &&
                    !(first == A::PassRange && said[i].command->argument.startsWith(QLatin1String("off"))))
                    return QStringLiteral("Change the passes first, then set the input window on its own. Nothing changed.");
                break;
            case A::SetupUse: case A::UseHistorySetup: case A::TasOpen: case A::TabClose: case A::OpenFirstRun: case A::OpenHistoryCopy:
                return QStringLiteral("Say that change first, then the rest on its own. Nothing changed.");
            default: break;
            }
        }
    }
    return {};
}

QString RepairSpoken(const QString &spoken) {
    bool retracted = false;
    const auto t = Repair(language::PrepareSpoken(spoken, true).split(u' ', Qt::SkipEmptyParts), &retracted);
    return retracted ? QString() : t.join(u' ');
}

std::optional<LocalProgram> ParseLocalProgram(const QString &spoken, QString &problem, std::optional<LocalIntent> *single) {
    if (single) single->reset();
    if (spoken.size() > 600) { problem = QStringLiteral("That is too long. Say it in parts."); return {}; }
    // Negated or hypothetical as a whole: not a request.
    static const auto refuse = Rx(R"(^\s*(?:don't|do not|never|please don't|i don't want|what if|would it|will it|could it|suppose)\b)");
    if (refuse.match(spoken).hasMatch()) { problem = QStringLiteral("Nothing changed."); return {}; }
    static const auto hypothetical = Rx(R"(\b(?:hypothetically|hypothetical|if it were|if it was|if the car were|imagine|pretend|in theory|theoretically)\b)");
    if (hypothetical.match(spoken).hasMatch()) { problem = QStringLiteral("That sounds hypothetical. Nothing changed."); return {}; }
    bool retracted = false;
    const auto tokens = Repair(language::PrepareSpoken(spoken, true).split(u' ', Qt::SkipEmptyParts), &retracted);
    if (retracted) { problem = QStringLiteral("Cancelled. Nothing changed."); return {}; }
    Parsed parsed;
    QString lastVerb;
    static const QSet<QString> carryVerbs{"show", "hide", "open", "close", "list", "enable", "disable", "start", "stop",
                                          "remove", "delete", "select", "duplicate", "describe", "reset"};
    for (const auto &clause : Clauses(tokens)) {
        // "show telemetry and then the splits panel": a clause without its verb
        // takes the previous command's verb, only if it then parses whole.
        if (!clause.isEmpty() && !lastVerb.isEmpty() && !carryVerbs.contains(clause.first())) {
            Parsed probe = parsed;
            if (!Clause(clause.join(u' '), probe)) {
                Parsed withVerb = parsed;
                if (Clause(lastVerb + u' ' + clause.join(u' '), withVerb)) { parsed = withVerb; continue; }
            }
        }
        if (!clause.isEmpty() && carryVerbs.contains(clause.first())) lastVerb = clause.first();
        if (!Clause(clause.join(u' '), parsed)) {
            problem = QStringLiteral("I did not understand “%1”. Nothing changed.").arg(
                QString(parsed.unknown).replace(QRegularExpression(QStringLiteral("(?<=\\d)_(?=\\d)")), QStringLiteral(",")).left(80));
            return {};
        }
    }
    if (parsed.steps.isEmpty()) { problem = QStringLiteral("Nothing to do."); return {}; }
    // Later corrections of the same single-valued step win ("size 5 by 2 ... make it 6 by 2");
    // placements on different axes combine ("9 m ahead and 2.5 down").
    QList<LocalProgramStep> steps;
    int repeated = 0;
    for (auto s : parsed.steps) {
        if (s.kind == u"command" && s.command && !steps.isEmpty() && steps.last().kind == u"command" && steps.last().command &&
            SameCommand(*steps.last().command, *s.command)) { ++repeated; continue; }
        if (s.kind == u"box_place") {
            for (const auto &o : steps) {
                if (o.kind != u"box_place") continue;
                for (const char *axis : {"ahead_m", "left_m", "up_m"})
                    if (s.fields.value(QLatin1String(axis)).toDouble() == 0) s.fields.insert(QLatin1String(axis), o.fields.value(QLatin1String(axis)));
            }
        }
        if (s.kind != u"condition" && s.kind != u"command")
            steps.erase(std::remove_if(steps.begin(), steps.end(), [&](const LocalProgramStep &o) { return o.kind == s.kind; }), steps.end());
        steps.append(s);
    }
    if (const auto order = LocalProgramOrderProblem(steps); !order.isEmpty()) { problem = order; return {}; }
    std::stable_sort(steps.begin(), steps.end(), [](const LocalProgramStep &a, const LocalProgramStep &b) {
        return Rank(a.kind) < Rank(b.kind);
    });
    // One catalog command alone is not a program (ParseLocalIntent handles it).
    // "a box 5 m ahead": placing or sizing a box means the box target.
    static const auto boxWord = Rx(R"(\b(?:box|cube|cuboid)\b)");
    const bool boxStep = std::any_of(steps.begin(), steps.end(), [](const LocalProgramStep &st) { return st.kind == u"box_place" || st.kind == u"box_size"; });
    const bool targetStep = std::any_of(steps.begin(), steps.end(), [](const LocalProgramStep &st) { return st.kind == u"target"; });
    if (boxStep && !targetStep && boxWord.match(spoken.toLower()).hasMatch()) {
        steps.prepend({QStringLiteral("target"), QJsonObject{{"kind", "box"}}, {}});
        std::stable_sort(steps.begin(), steps.end(), [](const LocalProgramStep &a, const LocalProgramStep &b) { return Rank(a.kind) < Rank(b.kind); });
    }
    if (steps.size() == 1 && steps.first().kind == u"command") {
        // One command left once restatements and statements are taken out: that command.
        if (single && (repeated || parsed.dropped)) *single = steps.first().command;
        problem = QStringLiteral("A single command.");
        return {};
    }
    // All or nothing: commands cannot be checked before they run, so one
    // request holds at most one command that changes something. It runs in
    // the request's undo step; views and answers run only once it succeeded.
    int changing = 0;
    for (const auto &st : steps)
        if (st.kind == u"command" && st.command) {
            const auto effect = LocalActionEffect(st.command->action);
            if (effect != LocalEffect::Read && effect != LocalEffect::View) ++changing;
        }
    if (changing > 1) { problem = QStringLiteral("Say those changes one at a time. Nothing changed."); return {}; }
    return LocalProgram{steps};
}

QJsonObject ProgramStepJson(const LocalProgramStep &step) {
    QJsonObject o = step.fields;
    o.insert(QStringLiteral("step"), step.kind);
    return o;
}

}  // namespace forevertas::app
