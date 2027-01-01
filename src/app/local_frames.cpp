#include "app/local_frames.h"
#include "app/local_number_normalizer.h"

#include <QHash>
#include <QList>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <optional>

namespace forevertas::language {
namespace {

struct LexSpec { const char *tag; const char *rx; };
struct FrameSpec { const char *id; const char *tmpl; const char *need; const char *opt; const char *signature; const char *name; };

#define NEUTRAL(words)
#define LEX(tag, rx) {tag, rx},
#define FRAME(id, tmpl, need, opt, slots, name)
const LexSpec kLexicon[] = {
#include "app/voice_frames/all.inc"
};
#undef LEX
#undef FRAME
#undef NEUTRAL

#define NEUTRAL(words)
#define LEX(tag, rx)
#define FRAME(id, tmpl, need, opt, slots, name) {id, tmpl, need, opt, slots, name},
const FrameSpec kFrames[] = {
#include "app/voice_frames/all.inc"
};
#undef LEX
#undef FRAME
#undef NEUTRAL

#define NEUTRAL(words) words " "
#define LEX(tag, rx)
#define FRAME(id, tmpl, need, opt, slots, name)
const char *const kNeutral =
#include "app/voice_frames/all.inc"
    "";
#undef LEX
#undef FRAME
#undef NEUTRAL

struct Slot {
    char kind = 'N';   // N number, O ordinal, T time with unit, K ticks, X speed factor
    double value = 0;  // as spoken (T: in its unit)
    double ms = 0;     // T only
    QString unit;      // T only: milliseconds, seconds, minutes, hours
};

struct Lexeme { QString tag; QRegularExpression rx; };
struct Frame {
    QString id, tmpl;
    QList<QStringList> need;
    QSet<QString> allowed, forbidden;
    QString signature;
    QRegularExpression name;
};

struct Item { enum Kind { Concept, SlotRef, Unknown } kind; QString text; int slot = -1; QString surface; QStringList tags; };

struct Parsed {
    QString normalized;
    QList<Slot> args;
    QString name;      // set by a frame's name pattern
    QList<Item> items;
};

QRegularExpression Rx(const QString &pattern) {
    QRegularExpression rx(pattern, QRegularExpression::UseUnicodePropertiesOption);
    rx.optimize();
    return rx;
}

const QList<Lexeme> &Lexicon() {
    static const QList<Lexeme> lex = [] {
        QList<Lexeme> out;
        for (const auto &l : kLexicon) {
            // Longest alternative first: a regular expression takes the first
            // one that matches ("best score" before "best").
            QStringList alternatives;
            int depth = 0;
            QString current;
            for (const QChar c : QString::fromUtf8(l.rx)) {
                if (c == u'(') ++depth;
                if (c == u')') --depth;
                if (c == u'|' && depth == 0) { alternatives << current; current.clear(); continue; }
                current += c;
            }
            alternatives << current;
            std::stable_sort(alternatives.begin(), alternatives.end(),
                             [](const QString &a, const QString &b) { return a.size() > b.size(); });
            auto rx = Rx(QStringLiteral(R"((?<![\w#])(?:%1)(?![\w]))").arg(alternatives.join(u'|')));
            Q_ASSERT(rx.isValid());
            out.append({QString::fromUtf8(l.tag), rx});
        }
        return out;
    }();
    return lex;
}

const QSet<QString> &Neutral() {
    static const QSet<QString> words = [] {
        QSet<QString> out;
        for (const auto &w : QString::fromUtf8(kNeutral).split(u' ', Qt::SkipEmptyParts)) out.insert(w);
        return out;
    }();
    return words;
}

const QList<Frame> &Frames() {
    static const QList<Frame> frames = [] {
        QList<Frame> out;
        for (const auto &f : kFrames) {
            // "a b / c d": either need set (one frame each).
            for (const auto &needSet : QString::fromUtf8(f.need).split(u'/', Qt::SkipEmptyParts)) {
                Frame frame;
                frame.id = QString::fromUtf8(f.id);
                frame.tmpl = QString::fromUtf8(f.tmpl);
                for (const auto &group : needSet.split(u' ', Qt::SkipEmptyParts)) {
                    const auto alternatives = group.split(u'|', Qt::SkipEmptyParts);
                    frame.need.append(alternatives);
                    for (const auto &a : alternatives) frame.allowed.insert(a);
                }
                for (const auto &o : QString::fromUtf8(f.opt).split(u' ', Qt::SkipEmptyParts)) {
                    if (o.startsWith(u'!')) frame.forbidden.insert(o.mid(1)); else frame.allowed.insert(o);
                }
                frame.signature = QString::fromUtf8(f.signature);
                if (f.name && *f.name) {
                    frame.name = Rx(QString::fromUtf8(f.name));
                    Q_ASSERT(frame.name.isValid());
                }
                out.append(frame);
            }
        }
        return out;
    }();
    return frames;
}

void Replace(QString &s, const char *pattern, const char *with) {
    static QHash<const char *, QRegularExpression> cache;
    auto it = cache.find(pattern);
    if (it == cache.end()) it = cache.insert(pattern, Rx(QString::fromUtf8(pattern)));
    s.replace(*it, QString::fromUtf8(with));
}

// Commas between digits. "12,500" is grouped thousands and "2,5" a decimal
// comma; one comma must never make two numbers out of one ("at 2,5 seconds"
// is not from 2 to 5 seconds). Where it could mean two things the number is
// left as a word no command knows (12_500), so nothing runs.

QString ReadCommas(const QString &s) {
    static const QRegularExpression number(QStringLiteral(R"((?<![\w.,])\d+(?:,\d+)+(?:\.\d+)?)"));
    static const QRegularExpression grouped(QStringLiteral(R"(^[1-9]\d{0,2}(?:,\d{3})+(?:\.\d+)?$)"));
    // The unit of the number, or of the range it starts ("2,5 to 3,5 seconds").
    static const QRegularExpression measured(QStringLiteral(
        R"(^(?:\s*(?:to|and|until|till|or|-|\x{2013}|\x{2014})\s*\d+(?:[.,]\d+)?)?\s*(milliseconds?|ms|ticks?|seconds?|secs?|s|minutes?|mins?|hours?|hrs?|percent|per cent|%|x|times|met(?:er|re)s?|m|km/h|kmh|kph|mph|kilomet(?:er|re)s?|km|miles?|degrees?)(?![\w]))"));
    static const QRegularExpression fine(QStringLiteral(R"(^(?:s|sec.*|min.*|h.*|m|met.*)$)"));
    // "passes 1,2": a list. (Inputs are not numbered: "inputs 2,5" is a time.)
    static const QRegularExpression listed(QStringLiteral(R"(\b(?!inputs\b)[a-z]+s\s+$)"));
    QString out;
    qsizetype last = 0;
    for (auto it = number.globalMatch(s); it.hasNext();) {
        const auto m = it.next();
        QString token = m.captured();
        const auto commas = token.count(u',');
        const auto unit = measured.match(s.mid(m.capturedEnd()));
        out += s.mid(last, m.capturedStart() - last);
        last = m.capturedEnd();
        if (grouped.match(token).hasMatch()) {
            // 12,500 attempts; but 12,500 seconds may be twelve and a half
            const bool unclear = commas == 1 && !token.contains(u'.') && unit.hasMatch() &&
                                 fine.match(unit.captured(1)).hasMatch();
            if (unclear) token.replace(u',', u'_');
            else token.remove(u',');
        } else if (commas == 1 && !token.contains(u'.')) {
            if (unit.hasMatch() || token.startsWith(QLatin1String("0,"))) token.replace(u',', u'.');
            else if (!listed.match(out).hasMatch()) token.replace(u',', u'_');
        }
        out += token;
    }
    return out + s.mid(last);
}

// Words before the shared number normalizer: forms it does not read.
QString Prepare(const QString &raw, bool keepPunctuation = false) {
    QString s = raw.toLower();
    // "tab #2": a '#' the user wrote is "number" (the frame matcher marks its own slots "#<index>").
    Replace(s, R"(#\s*(?=\d))", "number ");
    s.replace(u'#', u' ');
    s.replace(QChar(0x2019), u'\'');
    s.replace(QChar(0x2018), u'\'');
    if (s.contains(u',')) s = ReadCommas(s);
    // Wake phrases and slang contractions.
    Replace(s, R"(^\s*(?:(?:hey|hi|ok|okay|yo)\s+)?(?:forevertas|forever tas|computer|assistant|tas)\s*[,:!.]?\s+)", "");
    Replace(s, R"(\bgimme\b)", "give me");
    Replace(s, R"(\blemme\b)", "let me");
    Replace(s, R"(\bwanna\b)", "want to");
    Replace(s, R"(\bgonna\b)", "going to");
    Replace(s, R"(\bgotta\b)", "got to");
    Replace(s, R"(\b(?:pls|plz|plez)\b)", "please");
    Replace(s, R"(\b(the|my|our|a|that|this) (\w+) set up\b(?!\s+(?:a|an|the|my|to|for)\b))", "\\1 \\2 setup");
    Replace(s, R"(\b(?:kilometers?|kilometres?|km)\s+(?:an|per|a|each)\s+hour\b)", "km/h");
    Replace(s, R"(\bmiles\s+(?:an|per)\s+hour\b)", "mph");
    Replace(s, R"(\b(?:a|one) tenth of (?:a |one )?second\b)", "0.1 seconds");
    Replace(s, R"(\b(?:a|one) quarter of (?:a |one )?second\b)", "0.25 seconds");
    Replace(s, R"(\bhalf (?:a|one) second\b)", "0.5 seconds");
    Replace(s, R"(\bhalf (?:a|one) minute\b)", "30 seconds");
    Replace(s, R"(\b(\w+) and a half\b)", "\\1 point five");
    Replace(s, R"(\b(?:a|one) thousand\b)", "1000");
    Replace(s, R"(\b(?:a|one) hundred\b)", "100");
    Replace(s, R"((?<![\w.])thousand\b)", "1000");
    // Ordinal words ("the second and third passes"). "second" only after a
    // determiner: "a second" is a time.
    Replace(s, R"(\b(the|my|your|its|and|then|to|or) second\b(?! (?:half|of a|long))(?!s))", "\\1 2nd");
    Replace(s, R"(\bfirst\b)", "1st");
    Replace(s, R"(\bthird\b)", "3rd");
    Replace(s, R"(\bfourth\b)", "4th");
    Replace(s, R"(\bfifth\b)", "5th");
    Replace(s, R"(\bsixth\b)", "6th");
    Replace(s, R"(\bseventh\b)", "7th");
    Replace(s, R"(\beighth\b)", "8th");
    Replace(s, R"(\bninth\b)", "9th");
    Replace(s, R"(\btenth\b(?! of))", "10th");
    // Pauses survive the shared normalizer (it removes a comma between two
    // words): the program parser needs them as clause and repair marks.
    if (keepPunctuation) {
        Replace(s, R"((\d)\s*[\x{2014}\x{2013}-]\s*(\d))", "\\1 to \\2");  // "12.9-17.1": a range
        Replace(s, R"(\s*[\x{2014}\x{2013}]\s*)", " , ");
        Replace(s, R"(\s*([,;]|(?<!\d)\.(?!\d))\s*)", " \\1 ");
    }
    s = NormalizeSpoken(s);
    // "five thousand" -> 5000 (the bare "thousand" rule above runs first).
    {
        static const QRegularExpression times(QStringLiteral(R"(\b(\d+(?:\.\d+)?) 1000\b)"));
        for (auto m = times.match(s); m.hasMatch(); m = times.match(s))
            s.replace(m.capturedStart(), m.capturedLength(), QString::number(m.captured(1).toDouble() * 1000, 'g', 12));
    }
    // Contractions.
    Replace(s, R"(\b(what|that|it|there|here|who|how|where|when|which)'s\b)", "\\1 is");
    Replace(s, R"(\blet's\b)", "let us");
    Replace(s, R"(\bcan't\b)", "can not");
    Replace(s, R"(\bwon't\b)", "will not");
    Replace(s, R"(\b(\w+)n't\b)", "\\1 not");
    Replace(s, R"(\b(\w+)'re\b)", "\\1 are");
    Replace(s, R"(\b(\w+)'ve\b)", "\\1 have");
    Replace(s, R"(\b(\w+)'ll\b)", "\\1 will");
    Replace(s, R"(\b(\w+)'d\b)", "\\1 would");
    Replace(s, R"(\bi'm\b)", "i am");
    Replace(s, R"('s\b)", "");
    if (keepPunctuation) {
        // Pauses as tokens of their own: "5 m , no , 6 m".
        Replace(s, R"((?<!\d)\.(?!\d)|\.(?!\d)|(?<!\d)\.)", " . ");
        Replace(s, R"(\s*([,;!?])\s*)", " \\1 ");
        Replace(s, R"((?<=\w)-(?=\w))", " ");
        return s.simplified();
    }
    // Punctuation is pauses, not meaning (a decimal point stays).
    Replace(s, R"((?<!\d)\.|\.(?!\d))", " ");
    Replace(s, R"([,;:!?"()\[\]/\\'’‘“”])", " ");
    Replace(s, R"((?<=\w)-(?=\w))", " ");
    return s.simplified();
}

QString UnitName(const QString &u) {
    if (u.startsWith(QLatin1String("ms")) || u.startsWith(QLatin1String("milli"))) return QStringLiteral("milliseconds");
    if (u.startsWith(QLatin1String("min"))) return QStringLiteral("minutes");
    if (u.startsWith(QLatin1String("h"))) return QStringLiteral("hours");
    if (u.startsWith(QLatin1String("tick"))) return QStringLiteral("ticks");
    return QStringLiteral("seconds");
}

double UnitMs(const QString &unit) {
    if (unit == QLatin1String("milliseconds")) return 1;
    if (unit == QLatin1String("minutes")) return 60000;
    if (unit == QLatin1String("hours")) return 3600000;
    return 1000;
}

// Arguments out of the text, replaced by "#k" (k = index in slots).
void ExtractSlots(Parsed &p) {
    struct Rule { QRegularExpression rx; char kind; };
    static const QList<Rule> rules = {
        {Rx(R"((?<![\w.#])(\d+(?:\.\d+)?) ?(milliseconds?|ms|seconds?|secs?|minutes?|mins?|hours?|hrs?)(?!\w))"), 'T'},
        {Rx(R"((?<![\w.#])(\d+(?:\.\d+)?)(s)(?!\w))"), 'T'},
        {Rx(R"((?<![\w.#])(\d+) ?(?:physics |game |simulation )?(ticks?)(?!\w))"), 'K'},
        {Rx(R"((?<![\w.#])(\d+(?:\.\d+)?) ?(percent|per cent|%)(?!\w))"), 'P'},
        {Rx(R"((?<![\w.#])(\d+(?:\.\d+)?) ?(x|times)(?!\w))"), 'X'},
        {Rx(R"((?<![\w.#])(\d+)(st|nd|rd|th)(?!\w))"), 'O'},
        {Rx(R"((?<![\w.#])(\d+(?:\.\d+)?)(?![\w.]))"), 'N'},
    };
    for (const auto &rule : rules) {
        QString out;
        qsizetype last = 0;
        for (auto it = rule.rx.globalMatch(p.normalized); it.hasNext();) {
            const auto m = it.next();
            Slot slot;
            slot.kind = rule.kind;
            slot.value = m.captured(1).toDouble();
            if (rule.kind == 'P') { slot.kind = 'X'; slot.value /= 100.; }
            if (rule.kind == 'T') {
                slot.unit = UnitName(m.captured(2));
                slot.ms = slot.value * UnitMs(slot.unit);
            }
            out += p.normalized.mid(last, m.capturedStart() - last);
            out += QStringLiteral(" #%1 ").arg(p.args.size());
            p.args.append(slot);
            last = m.capturedEnd();
        }
        out += p.normalized.mid(last);
        p.normalized = out.simplified();
    }
}

void Tag(Parsed &p) {
    struct Hit { qsizetype start, length; QString tag; };
    QList<Hit> hits;
    // Every phrase at every word start (a left-to-right scan would hide
    // "next checkpoint pickup" behind "the next checkpoint").
    QList<qsizetype> starts;
    for (qsizetype i = 0; i < p.normalized.size(); ++i)
        if (i == 0 || p.normalized.at(i - 1) == u' ') starts.append(i);
    for (const auto &l : Lexicon())
        for (const auto at : starts) {
            const auto m = l.rx.match(p.normalized, at, QRegularExpression::NormalMatch,
                                      QRegularExpression::AnchorAtOffsetMatchOption);
            if (m.hasMatch() && m.capturedLength() > 0) hits.append({m.capturedStart(), m.capturedLength(), l.tag});
        }
    std::stable_sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) {
        return a.length != b.length ? a.length > b.length : a.start < b.start;
    });
    // A span keeps every concept whose phrase is exactly that span ("speed":
    // a search target and a playback rate); a frame takes the one it knows.
    QList<Hit> chosen;
    QHash<qsizetype, QStringList> tagsAt;
    for (const auto &h : hits) {
        bool overlap = false, same = false;
        for (const auto &c : chosen) {
            if (c.start == h.start && c.length == h.length) { same = true; break; }
            if (h.start < c.start + c.length && c.start < h.start + h.length) { overlap = true; break; }
        }
        if (same) { if (!tagsAt[h.start].contains(h.tag)) tagsAt[h.start].append(h.tag); continue; }
        if (!overlap) { chosen.append(h); tagsAt[h.start] = {h.tag}; }
    }
    std::sort(chosen.begin(), chosen.end(), [](const Hit &a, const Hit &b) { return a.start < b.start; });
    const auto words = [&](const QString &span) {
        for (const auto &w : span.split(u' ', Qt::SkipEmptyParts)) {
            if (w.startsWith(u'#')) {
                if (w == QLatin1String("#name")) p.items.append({Item::Concept, QStringLiteral("NAME"), -1, {}, {QStringLiteral("NAME")}});
                else p.items.append({Item::SlotRef, w, w.mid(1).toInt(), {}, {}});
            } else if (!Neutral().contains(w)) {
                p.items.append({Item::Unknown, w, -1, {}, {}});
            }
        }
    };
    qsizetype at = 0;
    for (const auto &c : chosen) {
        words(p.normalized.mid(at, c.start - at));
        const auto tags = tagsAt.value(c.start);
        if (!tags.contains(QStringLiteral("_")))
            p.items.append({Item::Concept, tags.join(u'/'), -1, p.normalized.mid(c.start, c.length), tags});
        at = c.start + c.length;
    }
    words(p.normalized.mid(at));
}

QString Number(double v) {
    if (std::abs(v - std::round(v)) < 1e-9) return QString::number(static_cast<qint64>(std::llround(v)));
    return QString::number(v, 'g', 12);
}

bool SlotFits(char want, const Slot &s) {
    switch (want) {
    case 'N': return s.kind == 'N';
    case 'O': return s.kind == 'O';
    case 'I': return (s.kind == 'N' || s.kind == 'O') && s.value == std::round(s.value) && s.value >= 0;
    case 'T': return s.kind == 'T' && s.unit != QLatin1String("ticks");
    case 'S': return (s.kind == 'T' && s.unit != QLatin1String("ticks")) || s.kind == 'N';
    case 'K': return s.kind == 'K' || (s.kind == 'N' && s.value == std::round(s.value));
    case 'X': return s.kind == 'X' || s.kind == 'N';
    default: return false;
    }
}

QString Render(const Frame &f, const QList<const Slot *> &values, const QString &name, const QHash<QString, QString> &surface) {
    static const QRegularExpression placeholder(QStringLiteral(R"(\{(\d+|name|=[\w+]+)(?::(\w+))?\})"));
    QString out;
    qsizetype last = 0;
    for (auto it = placeholder.globalMatch(f.tmpl); it.hasNext();) {
        const auto m = it.next();
        out += f.tmpl.mid(last, m.capturedStart() - last);
        last = m.capturedEnd();
        if (m.captured(1) == QLatin1String("name")) { out += name; continue; }
        if (m.captured(1).startsWith(u'=')) {
            // The words the user said for that concept ("pose", "car pose").
            const auto said = surface.value(m.captured(1).mid(1));
            if (said.isEmpty()) return {};
            out += said;
            continue;
        }
        const int index = m.captured(1).toInt() - 1;
        if (index < 0 || index >= values.size()) return {};
        const Slot &s = *values[index];
        const auto format = m.captured(2);
        const double seconds = s.kind == 'T' ? s.ms / 1000. : s.value;
        if (format == QLatin1String("s")) out += Number(seconds);
        else if (format == QLatin1String("ms")) out += Number(s.kind == 'T' ? s.ms : s.value * 1000);
        else if (format == QLatin1String("min")) out += Number(s.kind == 'T' ? s.ms / 60000. : s.value);
        else if (format == QLatin1String("2f")) {
            // An input time is on the 10 ms grid: never round one onto it.
            if (std::abs(seconds * 100 - std::round(seconds * 100)) > 1e-6) return {};
            out += QString::number(seconds, 'f', 2);
        }
        else if (format == QLatin1String("u")) {
            const QString unit = s.kind == 'T' ? s.unit : QStringLiteral("seconds");
            out += Number(s.value) + u' ' + (s.value == 1 ? unit.chopped(1) : unit);
        } else if (format == QLatin1String("t")) out += Number(s.value) + (s.value == 1 ? QStringLiteral(" tick") : QStringLiteral(" ticks"));
        else if (s.kind == 'X' || (index < f.signature.size() && f.signature.at(index) == u'X')) out += Number(s.value);
        else out += Number(s.kind == 'T' ? s.value : s.value);
    }
    out += f.tmpl.mid(last);
    return out;
}

// Words that say an argument is still missing or being thought about.
bool Hesitant(const QString &name) {
    static const QRegularExpression rx(QStringLiteral(
        R"(\b(?:um+|uh+|er+m?|hmm+|wait|hang on|hold on|sorry|forg[eo]t|not sure|have not|haven t|decided|think|thinking|looking|later|something|whatever|dunno|know)\b)"));
    return name.isEmpty() || rx.match(name).hasMatch() || name.count(u' ') > 4;
}

struct Candidate { const Frame *frame; QString canonical; int specificity; };

std::optional<Candidate> Try(const Frame &f, const QString &prepared, const Parsed &base, const QString &raw) {
    Parsed named;
    const bool hasName = f.name.isValid() && !f.name.pattern().isEmpty();
    if (hasName) {
        // Names are words: a path or file pattern is not a name.
        // ("?" only inside a word: at the end it is a question mark.)
        static const QRegularExpression pathLike(QStringLiteral(R"([\\/:*<>|]|\?(?=\S))"));
        if (pathLike.match(raw).hasMatch()) return {};
        const auto m = f.name.match(prepared);
        if (!m.hasMatch()) return {};
        named.name = m.captured(QStringLiteral("name"));
        if (!raw.contains(u'_')) named.name.replace(u'_', u' ');  // (ReadCommas')
        named.name = named.name.simplified();
        if (Hesitant(named.name)) return {};
        named.normalized = (prepared.left(m.capturedStart(QStringLiteral("name"))) + QStringLiteral(" #name ") +
                            prepared.mid(m.capturedEnd(QStringLiteral("name")))).simplified();
        ExtractSlots(named);
        Tag(named);
    }
    const Parsed &p = hasName ? named : base;
    QSet<QString> concepts;
    QHash<QString, QString> surface;
    QList<const Slot *> taken;
    // An unknown word means no action: tolerating even one turned 4% more
    // matches into four times the wrong actions on near-miss requests.
    for (const auto &item : p.items) {
        if (item.kind == Item::Unknown) return {};
        if (item.kind == Item::SlotRef) {
            if (item.slot < 0 || item.slot >= p.args.size()) return {};  // never index past the slots
            taken.append(&p.args[item.slot]);
            continue;
        }
        // The frame must know one of the span's concepts; it only sees those.
        bool known = false;
        for (const auto &t : item.tags)
            if (f.forbidden.contains(t)) return {};
        for (const auto &t : item.tags) {
            if (!t.startsWith(u'+') && !f.allowed.contains(t)) continue;
            known = true;
            concepts.insert(t);
            if (!surface.contains(t)) surface.insert(t, item.surface);
        }
        if (!known) return {};
    }
    for (const auto &group : f.need) {
        bool any = false;
        for (const auto &a : group) any = any || concepts.contains(a);
        if (!any) return {};
    }
    // Once the command is complete, another action verb that the frame does
    // not need starts a second request or a restart ("open the map, uh, add"):
    // nothing is dropped silently.
    {
        // Only verbs that never describe a state ("saved", "set", "open" do).
        static const QSet<QString> verbs{"add", "remove", "move", "list", "rename", "copy", "export", "clear"};
        QSet<QString> needed;
        for (const auto &group : f.need) for (const auto &a : group) needed.insert(a);
        QList<QStringList> left = f.need;
        for (const auto &item : p.items) {
            if (item.kind != Item::Concept) continue;
            if (left.isEmpty()) {
                bool needs = false, verb = false;
                for (const auto &t : item.tags) { needs = needs || needed.contains(t); verb = verb || verbs.contains(t); }
                if (verb && !needs) return {};
            }
            for (qsizetype g = left.size() - 1; g >= 0; --g)
                for (const auto &t : item.tags)
                    if (left[g].contains(t)) { left.removeAt(g); break; }
        }
    }
    if (taken.size() != f.signature.size()) return {};
    for (qsizetype i = 0; i < taken.size(); ++i) {
        if (!SlotFits(f.signature[i].toLatin1(), *taken[i])) return {};
        // A plain number is a speed only next to the word speed ("speed 2"),
        // never by itself ("the viewer one").
        if (f.signature[i] == u'X' && taken[i]->kind == 'N' && !concepts.contains(QStringLiteral("speed"))) return {};
    }
    const auto canonical = Render(f, taken, p.name, surface);
    if (canonical.isEmpty()) return {};
    return Candidate{&f, canonical, static_cast<int>(f.need.size() + f.signature.size())};
}

}  // namespace

FrameMatch MatchFramesOnce(const QString &spoken);

FrameMatch MatchFrames(const QString &spoken) {
    // A frame never spans a sentence break: "Remove the comparison car. Export
    // a video." is two requests (a program), not one with extra words.
    static const QRegularExpression sentenceBreak(QStringLiteral(R"([.;!?]\s+\w)"));
    const bool sentences = sentenceBreak.match(spoken.trimmed()).hasMatch();
    FrameMatch out = sentences ? FrameMatch{} : MatchFramesOnce(spoken);
    if (!out.canonical.isEmpty() || !out.competing.isEmpty()) return out;
    // "I'm checking the racing line, so show the trajectory": context, then
    // the request. Only when the context has no condition, negation, hedge
    // or question that the request would lose.
    static const QRegularExpression cut(QStringLiteral(R"(;|\.\s+|,?\s+so\s+(?!far\b))"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression risky(QStringLiteral(
        R"(\b(?:if|unless|only|when|whenever|after|before|until|not|never|no|don|didn|won|would|could|might|maybe|perhaps|should|will|wait|cancel|instead|but|then|or|what|which|why|how|whether|except|tomorrow|tonight|later|soon|eventually|someday|week|hour|hours|day|days|o clock|oclock|schedule|scheduled|happen|happens|once|every)\b|n't|\?|\d)"),
        QRegularExpression::CaseInsensitiveOption);
    qsizetype at = -1, length = 0;
    for (auto it = cut.globalMatch(spoken); it.hasNext();) {
        const auto m = it.next();
        at = m.capturedStart();
        length = m.capturedLength();
    }
    static const QRegularExpression reasonLike(QStringLiteral(
        R"(^\s*(?:i|i m|i am|i want|i need|i would|i have|i ve|we|we re|because|cause|since|as|for|that is|thats|it is|its|this is|my|just|it s|ok|okay|right|alright|well)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    if (at > 0) {
        const auto context = spoken.left(at), request = spoken.mid(at + length);
        const auto contextMatch = MatchFramesOnce(context);
        if (!risky.match(context).hasMatch() && reasonLike.match(context).hasMatch() && contextMatch.competing.isEmpty() &&
            request.trimmed().size() >= 3) {
            const auto tail = MatchFramesOnce(request);
            // The context may name the same command ("I'm checking the racing
            // line, so show the trajectory"), never another one.
            if (!tail.canonical.isEmpty() && (contextMatch.canonical.isEmpty() || contextMatch.canonical == tail.canonical))
                return tail;
        }
    }
    // "I lost track of the open work, list tabs", "before I switch maps, export the best inputs as finish run":
    // a statement or a "before/while I ..." context, a pause, then the request. Each pause from the last; the
    // context may hold no condition, negation, hedge, time or number and may not name another command.
    {
        static const QRegularExpression commaCut(QStringLiteral(R"(,\s+)"));
        static const QRegularExpression statementLead(QStringLiteral(
            R"(^\s*(?:i|i m|i am|i ve|i have|i had|i just|we|we re|we are|we ve|this|that|it|its|it s|so i can|so that i|so we can|before i|before we|while i|while we|as i|now that i|since i|because i)\b)"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression contextRisk(QStringLiteral(
            R"(\b(?:if|unless|only|when|whenever|after|until|not|never|no|don|didn|won|would|could|might|maybe|perhaps|should|will|wait|cancel|instead|but|then|or|what|which|why|how|whether|except|tomorrow|tonight|later|soon|eventually|week|hour|hours|day|days|schedule|scheduled|every|also|and)\b|n't|\?|\d)"),
            QRegularExpression::CaseInsensitiveOption);
        QList<QRegularExpressionMatch> cuts;
        for (auto it = commaCut.globalMatch(spoken); it.hasNext();) cuts.prepend(it.next());
        for (const auto &m : cuts) {
            QString context = spoken.left(m.capturedStart());
            const QString request = spoken.mid(m.capturedEnd());
            if (!statementLead.match(context).hasMatch() || request.trimmed().size() < 3) continue;
            // "before I ..." / "while I ...": the time is the context's own, not a condition on the request.
            static const QRegularExpression ownTime(QStringLiteral(R"(^\s*(?:before|while|as)\s+(?:i|we)\b)"), QRegularExpression::CaseInsensitiveOption);
            if (contextRisk.match(context).hasMatch() || (!ownTime.match(context).hasMatch() && context.contains(QLatin1String("before"), Qt::CaseInsensitive)))
                continue;
            const auto contextMatch = MatchFramesOnce(context);
            if (!contextMatch.competing.isEmpty()) break;
            const auto tail = MatchFramesOnce(request);
            if (!tail.canonical.isEmpty() && (contextMatch.canonical.isEmpty() || contextMatch.canonical == tail.canonical))
                return tail;
            break;  // only the last pause whose context reads as one
        }
    }
    // A request and a reason, in either order: "Can I get another tab? I want
    // to keep this run here." Exactly one part may be a request; every other
    // part must be harmless (no command, condition, negation, hedge, question).
    static const QRegularExpression parts(QStringLiteral(
        R"([.?!]+\s+|;\s*|,\s*(?=(?:i want|i need|i am|i m|so i can|so that|because|cause|since|as i|for)\b)|\s+(?=(?:because|so that|so i can|since)\b))"),
        QRegularExpression::CaseInsensitiveOption);
    const auto pieces = spoken.split(parts, Qt::SkipEmptyParts);
    if (pieces.size() < 2) return out;
    FrameMatch only;
    int requests = 0;
    for (const auto &piece : pieces) {
        const auto m = MatchFramesOnce(piece);
        if (!m.canonical.isEmpty() || !m.competing.isEmpty()) {
            if (!m.competing.isEmpty() || (requests > 0 && m.canonical != only.canonical)) return out;
            if (requests == 0) only = m;
            ++requests;
        }
    }
    if (requests < 1) return out;
    // The other parts must be reasons, not more requests: "close the search
    // panel afterward" is a second command even when no frame names it.
    static const QRegularExpression reason(QStringLiteral(
        R"(^\s*(?:i|i m|i am|i want|i need|i would|we|we re|because|cause|since|so|as|for|that is|thats|it is|its|this is|my|just|it s)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression courtesy(QStringLiteral(
        R"(^\s*(?:please|thanks|thank you|cheers|ok|okay|now|right now|quick|quickly|thx|ta)[\s.!]*$)"), QRegularExpression::CaseInsensitiveOption);
    for (const auto &piece : pieces) {
        if (MatchFramesOnce(piece).canonical == only.canonical || courtesy.match(piece).hasMatch()) continue;
        if (risky.match(piece).hasMatch() || !reason.match(piece).hasMatch()) return out;
    }
    return only;
}

FrameMatch MatchFramesOnce(const QString &spoken) {
    FrameMatch out;
    if (spoken.size() > 256) return out;
    const auto prepared = Prepare(spoken);
    if (prepared.isEmpty()) return out;
    Parsed base;
    base.normalized = prepared;
    ExtractSlots(base);
    Tag(base);
    QList<Candidate> found;
    for (const auto &f : Frames())
        if (auto c = Try(f, prepared, base, spoken)) found.append(*c);
    if (found.isEmpty()) return out;
    int best = 0;
    for (const auto &c : found) best = std::max(best, c.specificity);
    QStringList phrases;
    QString id;
    for (const auto &c : found)
        if (c.specificity == best && !phrases.contains(c.canonical)) { phrases.append(c.canonical); id = c.frame->id; }
    if (phrases.size() == 1) { out.canonical = phrases.first(); out.id = id; }
    else out.competing = phrases;
    return out;
}

QString PrepareSpoken(const QString &spoken, bool keepPunctuation) { return Prepare(spoken, keepPunctuation); }

QString StripDiscourse(const QString &spoken) {
    QString t = spoken.trimmed();
    t.replace(QChar(0x2019), u'\'');
    // A removed piece may not change the request.
    static const QRegularExpression unsafe(QStringLiteral(
        R"(\d|\b(?:no|not now|don't|do not|never|never mind|nevermind|cancel|forget|stop|scratch|instead|only if|unless|but only|except|rather|undo|wrong)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression interjection(QStringLiteral(
        R"(^\s*(?:(?:ugh+|oh+|ah+|eh|hmm+|um+|uh+|er+m?|ok(?:ay)?|right|alright|all right|so|well|wait|sorry|actually|yeah|yes|sure|fine|look|listen|hey|yo|man|dude|bro|guys|chat|come on|okay so|right then|alright then|now then|let's see|let me see|quick one|real quick|here we go|for (?:goodness|god|pete|heaven)'?s?'? sake|goodness|gosh|jeez|geez|seriously|honestly|basically|anyway|anyways|so yeah|i mean|you know)\b[\s,!.:;-]*)+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression speaker(QStringLiteral(
        R"(^\s*(?:(?:my\s+)?(?:coach|friend|teammate|mate|buddy|boss|streamer|chat)(?:\s+(?:says|said|wants|asks|asked))?|[a-z]+\s+(?:says|said))\s*[:,-]\s*)"),
        QRegularExpression::CaseInsensitiveOption);
    // Addressing the assistant or pointing at the control: "hey assistant, X",
    // "quick, X", "click this: X", "click the control to X". The control word
    // must be said, so "press left at 1.2" stays a command.
    static const QRegularExpression carrier(QStringLiteral(
        R"(^\s*(?:(?:(?:hey|hi|ok|okay|yo)\s+)?(?:assistant|computer|forevertas|forever tas|voice control)\s*[,:!.-]+|(?:hey|hi|ok|okay|yo)\s+(?:assistant|computer|forevertas|forever tas|tas)\b[,:!.-]*|quick(?:ly)?\s*[,:!-]+|(?:click|tap|press|hit|select)\s+(?:on\s+)?(?:this|that|here|(?:the|this|that)\s+(?:control|button|option|item|entry|one))\s*(?:[:,-]+|\s+to\b|\s+for\b)|(?:and\s+now|and\s+then|and|now|then)\b[\s,]*(?=[a-z])|(?:would|could|can|will)\s+you\s+(?:(?:kindly|please|just|possibly|maybe|quickly)\s+)*(?:(?:make it so|make sure|see to it)(?:\s+that)?\s+)?(?=[a-z])|(?:can|could)\s+we\s+(?:please\s+)?(?=[a-z])|it\s*(?:'d|\s+would)\s+be\s+(?:really\s+|very\s+|so\s+)?(?:great|nice|good|helpful|useful|handy|lovely|cool|awesome|ideal|perfect)\s+(?:if\s+you\s+(?:could|would|can)\s+|to\s+)(?=[a-z])|(?:gonna|going\s+to)\s+(?!(?:need|have|want|be|got|try)\b)(?=[a-z]))\s*)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression unsure(QStringLiteral(
        R"(^\s*(?:i(?:'m| am) not (?:sure|certain)|i don't know|i dunno|not sure)\b[^,;:]*[,;:]\s*(?:but\s+|so\s+|anyway\s+)?)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression context(QStringLiteral(
        R"(^\s*(?:while|as|since|because|now that|given that|my workflow needs this|for my workflow|i(?:'m| am) (?:lining up|trying|working|checking|testing|getting ready|about to start)|this is for)\b[^,;:]{0,120}[,;:]\s*(?:please\s+)?)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reasonSentence(QStringLiteral(
        R"(^\s*(?:i(?:'m| am)|i want|i need|i would|i'd|i have|i've|we|we're|it helps|that helps|this helps|it's|it is|that's|this is|my|because|so|since|just|for)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    for (int guard = 0; guard < 4; ++guard) {
        const QString before = t;
        for (const auto *rx : {&interjection, &carrier, &speaker, &unsure, &context}) {
            const auto m = rx->match(t);
            if (m.hasMatch() && m.capturedLength() > 0 && m.capturedEnd() < t.size() && !unsafe.match(m.captured(0)).hasMatch())
                t = t.mid(m.capturedEnd()).trimmed();
        }
        // Trailing reason sentences after the request.
        static const QRegularExpression sentenceEnd(QStringLiteral(R"([.?!;]\s+)"));
        const auto parts = t.split(sentenceEnd, Qt::SkipEmptyParts);
        if (parts.size() >= 2) {
            const auto last = parts.last();
            if (reasonSentence.match(last).hasMatch() && !unsafe.match(last).hasMatch()) {
                t = t.left(t.lastIndexOf(last)).trimmed();
                while (!t.isEmpty() && QStringLiteral(".;!").contains(t.back())) t.chop(1);
            }
        }
        // A filler between two words is not part of the request ("rename this tab, um, to replay
        // check", "go to the, uh, speed test tab"); one at the end is still hesitation.
        static const QRegularExpression midFiller(QStringLiteral(
            R"((?<=[a-z0-9])\s*[,;]?\s*\b(?:u+h+m*|u+m+|e+r+m*|h+m+)\b\s*[,;.]*\s*(?=[a-z0-9]))"),
            QRegularExpression::CaseInsensitiveOption);
        {
            // Not when what follows hedges ("speed test uh, like", "the, um, one of those") or starts
            // the request again ("show the base run, uh, show the base run": a restatement).
            static const QRegularExpression hedge(QStringLiteral(
                R"(^(?:like|whatever|something|i guess|i think|maybe|kind of|sort of|one of|some|any|you know|i mean|or)\b)"),
                QRegularExpression::CaseInsensitiveOption);
            const QString first = t.section(u' ', 0, 0).toLower();
            QString kept;
            qsizetype from = 0;
            for (auto it = midFiller.globalMatch(t); it.hasNext();) {
                const auto m = it.next();
                const QString rest = t.mid(m.capturedEnd());
                // Only before a word that introduces the rest ("this tab, um, to replay check"); a filler
                // right before the value itself is hesitation over it ("to, uh, ...").
                static const QRegularExpression introduces(QStringLiteral(R"(^(?:to|into|as|at|for|on|in|from|by|with)\b)"),
                                                           QRegularExpression::CaseInsensitiveOption);
                if (!introduces.match(rest).hasMatch() || hedge.match(rest).hasMatch() ||
                    rest.section(u' ', 0, 0).toLower() == first) continue;
                kept += t.mid(from, m.capturedStart() - from) + u' ';
                from = m.capturedEnd();
            }
            t = kept + t.mid(from);
        }
        // Acknowledgements after a pause at the end: "..., yep", "..., go, go", "..., come on".
        static const QRegularExpression ackTail(QStringLiteral(
            R"((?<=[a-z0-9])\s*(?:[,;!]|\.+)\s*(?:(?:yep|yup|yeah|yes|ok|okay|alright|all right|right|go|come on|after all|now)\b[\s,!.]*)+\??\s*$)"),
            QRegularExpression::CaseInsensitiveOption);
        t.replace(ackTail, QString());
        // Polite tails: "... at your earliest convenience", "..., ta", "... if you could".
        static const QRegularExpression politeTail(QStringLiteral(
            R"((?<![a-z0-9'])\s*[,;]?\s*\b(?:for me|for us|at your earliest convenience|when you (?:get|have) a (?:chance|moment|sec|second)|if you (?:could|would|can|don't mind|do not mind|please)|if possible|please|ta|cheers|thanks|thank you|thx|ty)\s*[.?!]*$)"),
            QRegularExpression::CaseInsensitiveOption);
        if (const auto m = politeTail.match(t); m.hasMatch() && m.capturedStart() > 0 && !unsafe.match(m.captured(0)).hasMatch())
            t = t.left(m.capturedStart()).trimmed();
        // "...; it helps me check the run" / ", it helps".
        static const QRegularExpression tailReason(QStringLiteral(
            R"([,;]\s*(?:it|that|this) helps\b[^.?!]*[.!]?$|[,;]\s*(?:just|for) (?:testing|practice|science|the test|the stream|chat)[.!]?$)"),
            QRegularExpression::CaseInsensitiveOption);
        if (const auto m = tailReason.match(t); m.hasMatch() && !unsafe.match(m.captured(0)).hasMatch())
            t = t.left(m.capturedStart()).trimmed();
        // The pause before a removed tail is not part of the request ("explain checkpoint, please").
        if (t != before) {
            while (!t.isEmpty() && (t.back() == u',' || t.back() == u';' || t.back() == u':')) t.chop(1);
            t = t.trimmed();
        }
        if (t == before) break;
    }
    return t.isEmpty() ? spoken : t;
}

QString SpansFrames(const QString &spoken) {
    Parsed p;
    p.normalized = Prepare(spoken);
    ExtractSlots(p);
    Tag(p);
    QStringList parts;
    for (const auto &item : p.items)
        if (item.kind == Item::Concept && !item.surface.isEmpty()) parts << item.tags.join(u'/') + u'=' + item.surface;
    return parts.join(u'|');
}

QString ExplainFrames(const QString &spoken) {
    Parsed p;
    p.normalized = Prepare(spoken);
    ExtractSlots(p);
    Tag(p);
    QStringList parts;
    for (const auto &item : p.items) {
        if (item.kind == Item::Concept) parts << item.text;
        else if (item.kind == Item::Unknown) parts << QStringLiteral("?") + item.text;
        else {
            const auto &s = p.args[item.slot];
            parts << QStringLiteral("#%1%2").arg(QChar::fromLatin1(s.kind)).arg(s.kind == 'T' ? Number(s.value) + s.unit.left(3) : Number(s.value));
        }
    }
    return p.normalized + QStringLiteral("  =>  ") + parts.join(u' ');
}

}  // namespace forevertas::language
