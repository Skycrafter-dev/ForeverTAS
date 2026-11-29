#include "app/manual_diagram.h"

#include "evaluators/iteration_evaluator.h"
#include "mutations/input_event_formatter.h"
#include "mutations/input_event_utils.h"
#include "searches/algorithm_registry.h"

#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>

namespace forevertas::app {
namespace {

using forevervalidator::experimental::PhysicsSandboxSwitchState;

constexpr int kTicks = 400;
constexpr std::int64_t kWindowFromMs = 500;
constexpr std::int64_t kWindowToMs = 3000;

// The sample run the pass diagrams change.
constexpr const char *kSampleScript =
        "0.00 press up\n0.00 steer 0\n0.40 steer 18000\n0.90 steer 6000\n1.30 steer -14000\n"
        "1.80 steer -3000\n2.30 steer 24000\n2.80 steer 9000\n3.10 rel up\n3.30 press up\n3.50 steer -6000\n";

// How each animated diagram plays: its steps, a step's length at 1x.
struct Timing {
    int steps;
    double stepMs;
};
const std::map<QString, Timing> &Timings() {
    static const std::map<QString, Timing> timings{
            {QStringLiteral("core-loop"), {5, 3800}},
            {QStringLiteral("passes-chain"), {10, 8000}},
            {QStringLiteral("pass-insertion"), {10, 5500}},
            {QStringLiteral("pass-perturbation"), {10, 5500}},
            {QStringLiteral("pass-deletion"), {10, 5500}},
            {QStringLiteral("pass-smooth"), {10, 5500}},
            {QStringLiteral("pass-random"), {10, 5500}},
            {QStringLiteral("butterfly"), {4, 3500}},
            {QStringLiteral("box-diagonal"), {3, 3500}},
            {QStringLiteral("precise-finish"), {4, 4500}},
            {QStringLiteral("pareto"), {12, 4500}},
            {QStringLiteral("strategies"), {8, 4500}},
            {QStringLiteral("restarts"), {3, 4500}},
            {QStringLiteral("approximate"), {4, 4200}},
    };
    return timings;
}

// A reproducible random number in [0, 1) for (a, b).
double Hash01(std::uint64_t a, std::uint64_t b) {
    std::uint64_t x = a * 0x9E3779B97F4A7C15ull ^ (b + 0x632BE59BD9B4E019ull);
    x ^= x >> 31;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBull;
    x ^= x >> 33;
    return static_cast<double>(x >> 11) / 9007199254740992.0;
}

// 0 before `from`, 1 after `to`, eased between.
double Ease(double t, double from, double to) {
    const double x = std::clamp((t - from) / (to - from), 0.0, 1.0);
    return x * x * (3.0 - 2.0 * x);
}

QColor Alpha(QColor color, double alpha) {
    color.setAlphaF(std::clamp(alpha, 0.0, 1.0) * color.alphaF());
    return color;
}

QString Seconds(double s, int decimals = 2) { return QString::number(s, 'f', decimals) + QStringLiteral(" s"); }

const std::vector<SandboxInputEvent> &SampleBaseline() {
    static const std::vector<SandboxInputEvent> events = [] {
        const InputScriptParseResult parsed = ParseInputScript(kSampleScript);
        return BuildInputScriptBaseline({}, parsed.commands, 10u).events;
    }();
    return events;
}

// The custom target's own comparison, for two "max" objectives.
const IterationEvaluator *ParetoEvaluator() {
    static const std::unique_ptr<IterationEvaluator> evaluator = []() -> std::unique_ptr<IterationEvaluator> {
        const EvaluationTargetRegistration *target = FindEvaluationTarget(kScriptedTargetEvaluationId);
        if (target == nullptr) return nullptr;
        OptionSettings settings = target->defaultSettings;
        settings["script"] = "max car.speed\nmax car.y";
        return target->create(settings, 10u);
    }();
    return evaluator.get();
}

// The Pareto diagram's runs: two objectives near a front.
std::pair<double, double> ParetoRun(std::uint64_t i) {
    const double a = Hash01(7u, i * 2u), b = Hash01(7u, i * 2u + 1u);
    const double reach = 0.3 + 0.62 * std::min(1.0, 0.35 + static_cast<double>(i) / 12.0) * (0.55 + 0.45 * b);
    return {0.08 + reach * (0.2 + 0.8 * a), 0.08 + reach * (0.2 + 0.8 * (1.0 - a))};
}

bool ParetoBetter(const std::pair<double, double> &a, const std::pair<double, double> &b) {
    const IterationEvaluator *evaluator = ParetoEvaluator();
    if (evaluator == nullptr) return false;
    return evaluator->IsBetter(EvaluationSample(0.0, 0.0, {}, {a.first, a.second}),
                               EvaluationSample(0.0, 0.0, {}, {b.first, b.second}));
}

}  // namespace

ManualDiagram::ManualDiagram(QQuickItem *parent) : QQuickPaintedItem(parent) {
    setAntialiasing(true);
    setAcceptedMouseButtons(Qt::LeftButton);
    timer_.setInterval(16);
    connect(&timer_, &QTimer::timeout, this, &ManualDiagram::tick);
    connect(this, &ManualDiagram::colorsChanged, this, [this] { update(); });
}

void ManualDiagram::setKind(const QString &kind) {
    if (kind == kind_) return;
    kind_ = kind;
    position_ = 0.0;
    playing_ = true;
    emit kindChanged();
    emit playingChanged();
    emit progressChanged();
    restartTimer();
    update();
}

bool ManualDiagram::animated() const { return Timings().count(kind_) != 0u; }

int ManualDiagram::stepCount() const {
    const auto found = Timings().find(kind_);
    return found == Timings().end() ? 0 : found->second.steps;
}

double ManualDiagram::stepMs() const {
    const auto found = Timings().find(kind_);
    return found == Timings().end() ? 1000.0 : found->second.stepMs;
}

int ManualDiagram::step() const { return std::min(stepCount() - 1, static_cast<int>(position_)); }

double ManualDiagram::phase() const { return position_ - std::floor(position_); }

double ManualDiagram::progress() const {
    return stepCount() > 0 ? position_ / stepCount() : 0.0;
}

void ManualDiagram::seek(double progress) {
    if (stepCount() == 0) return;
    position_ = std::clamp(progress, 0.0, 0.99999) * stepCount();
    emit progressChanged();
    update();
}

void ManualDiagram::setPlaying(bool playing) {
    if (playing == playing_) return;
    playing_ = playing;
    emit playingChanged();
    restartTimer();
}

void ManualDiagram::setSpeed(double speed) {
    speed = std::clamp(speed, 0.1, 4.0);
    if (speed == speed_) return;
    speed_ = speed;
    emit playingChanged();
}

void ManualDiagram::restartTimer() {
    if (animated() && playing_ && isVisible()) {
        clock_.restart();
        timer_.start();
    } else {
        timer_.stop();
    }
}

void ManualDiagram::itemChange(ItemChange change, const ItemChangeData &value) {
    if (change == ItemVisibleHasChanged) restartTimer();
    QQuickPaintedItem::itemChange(change, value);
}

void ManualDiagram::tick() {
    const double elapsed = static_cast<double>(clock_.restart());
    position_ += elapsed * speed_ / stepMs();
    if (position_ >= stepCount()) position_ = std::fmod(position_, static_cast<double>(stepCount()));
    emit progressChanged();
    update();
}

void ManualDiagram::next() {
    setPlaying(false);
    const int count = stepCount();
    if (count == 0) return;
    // the step shown whole: from a step's end, the next one's end
    const int target = phase() > 0.98 ? (step() + 1) % count : step();
    position_ = target + 0.999;
    emit progressChanged();
    update();
}

void ManualDiagram::previous() {
    setPlaying(false);
    const int count = stepCount();
    if (count == 0) return;
    position_ = ((step() - 1 + count) % count) + 0.999;
    emit progressChanged();
    update();
}

void ManualDiagram::restart() {
    position_ = 0.0;
    emit progressChanged();
    setPlaying(true);
    update();
}

QString ManualDiagram::stepLabel() const {
    if (!animated()) return {};
    if (kind_.startsWith(QStringLiteral("pass"))) return tr("Attempt %1 of %2").arg(step() + 1).arg(stepCount());
    if (kind_ == QStringLiteral("pareto")) return tr("Run %1 of %2").arg(step() + 2).arg(stepCount() + 1);
    return tr("Step %1 of %2").arg(step() + 1).arg(stepCount());
}

// ---- what is shown

QString ManualDiagram::caption() const {
    static const std::map<QString, QString> captions{
            {QStringLiteral("core-loop"), tr("The loop every part of a TAS goes round.")},
            {QStringLiteral("improvement-steps"), tr("The best so far, attempt after attempt, for two kinds of target.")},
            {QStringLiteral("passes-chain"), tr("Real attempts of ForeverTAS's own passes on a sample run: steering up is right, down is left; the green strip is acceleration.")},
            {QStringLiteral("butterfly"), tr("Three runs seen from above: the same small change, made early and made late.")},
            {QStringLiteral("pass-insertion"), tr("Input insertion on a sample run (steering up is right, down is left; the strip is acceleration).")},
            {QStringLiteral("pass-perturbation"), tr("Input changes on a sample run.")},
            {QStringLiteral("pass-deletion"), tr("Input deletion on a sample run.")},
            {QStringLiteral("pass-smooth"), tr("Smooth steering on a sample run.")},
            {QStringLiteral("pass-random"), tr("Random steering on a sample run.")},
            {QStringLiteral("evaluation-window"), tr("Drag the window's ends: the target judges the best moment inside the window, not the best of the run.")},
            {QStringLiteral("box-diagonal"), tr("Seen from above: three runs crossing a box's face at an angle.")},
            {QStringLiteral("precise-finish"), tr("The finish, seen from the side, tick by tick.")},
            {QStringLiteral("pareto"), tr("A custom target with two lines, both \"max\": each dot is a run.")},
            {QStringLiteral("strategies"), tr("What each attempt changes, segment by segment of the window, for each strategy.")},
            {QStringLiteral("restarts"), tr("The best so far of five searches from the same base, with other seeds.")},
            {QStringLiteral("approximate"), tr("How a search on approximate physics gives an exact result.")},
            {QStringLiteral("tabs-model"), tr("A map's TASes, the history of their base inputs, and the tabs showing them.")},
    };
    const auto found = captions.find(kind_);
    return found == captions.end() ? QString() : found->second;
}

double ManualDiagram::aspect() const {
    if (kind_ == QStringLiteral("passes-chain")) return 0.78;
    if (kind_.startsWith(QStringLiteral("pass-"))) return 0.36;
    if (kind_ == QStringLiteral("core-loop")) return 0.42;
    if (kind_ == QStringLiteral("strategies")) return 0.46;
    if (kind_ == QStringLiteral("tabs-model")) return 0.36;
    if (kind_ == QStringLiteral("approximate")) return 0.4;
    if (kind_ == QStringLiteral("improvement-steps")) return 0.36;
    return 0.46;
}

QString ManualDiagram::narration() const {
    const int s = step();
    const double t = phase();
    if (kind_ == QStringLiteral("core-loop")) {
        static const char *texts[] = {
                "Base: the inputs you start from: driven by you, pasted, or a result you kept.",
                "Target: what makes a run better here, such as more speed at a moment or an earlier time into a box.",
                "Passes: what each attempt may change, and where (the time window).",
                "Search: ForeverTAS makes attempts, simulates each one exactly, and keeps the best.",
                "Keep: a good result becomes the base, and the next part of the run starts from it."};
        return tr(texts[s]);
    }
    if (kind_.startsWith(QStringLiteral("pass"))) {
        const bool chain = kind_ == QStringLiteral("passes-chain");
        const std::vector<std::string> passes = chain
                ? std::vector<std::string>{kInputInsertionModifierId, kExistingEventPerturbationModifierId}
                : std::vector<std::string>{kind_ == QStringLiteral("pass-insertion")       ? kInputInsertionModifierId
                                           : kind_ == QStringLiteral("pass-perturbation") ? kExistingEventPerturbationModifierId
                                           : kind_ == QStringLiteral("pass-deletion")     ? kInputDeletionModifierId
                                           : kind_ == QStringLiteral("pass-smooth")       ? kSmoothSteeringModifierId
                                                                                          : kRandomSteeringModifierId};
        const PassRun &run = passRun(passes, static_cast<std::uint64_t>(s));
        if (run.after.size() != passes.size()) return {};
        const QStringList names{tr("Input insertion"), tr("Input changes")};
        if (!chain) {
            if (t < 0.18) return tr("Attempt %1 starts from the base run.").arg(s + 1);
            return describe(QString::fromStdString(FindModifier(passes.front())->displayName),
                            Changes(run.base, run.after.front())) + QLatin1Char('.');
        }
        if (t < 0.12) return tr("Attempt %1 starts from the base run (top).").arg(s + 1);
        if (t < 0.5) return describe(names[0], Changes(run.base, run.after[0])) + QLatin1Char('.');
        if (t < 0.88) return tr("On what insertion made, ") + describe(names[1], Changes(run.after[0], run.after[1])) + QLatin1Char('.');
        return tr("The attempt (bottom) is what both passes made: it is simulated and scored. The next attempt starts from the base again.");
    }
    if (kind_ == QStringLiteral("butterfly")) {
        static const char *texts[] = {
                "Three runs, seen from above: the original (dashed), one with a small change early (orange), one with the same change late (green).",
                "Right after it, the early change barely shows: the runs are a hair apart.",
                "But the difference grows as the race goes on: the early run drifts further and further off.",
                "When the target looks, the early change has had time to grow: it is far off. The late one is close. Changes near the target are the ones that survive."};
        return tr(texts[s]);
    }
    if (kind_ == QStringLiteral("box-diagonal")) {
        static const char *texts[] = {
                "Three runs drive side by side at the same speed, at an angle to the box: at every moment, they are equally far along their line (the dashed line).",
                "The box's face is not across their line but at an angle to it, so one run reaches it first, though none is ahead.",
                "Each enters at a different time. A better line can go unnoticed, or a worse one win, just by where it meets the face."};
        return tr(texts[s]);
    }
    if (kind_ == QStringLiteral("precise-finish")) {
        static const char *texts[] = {
                "Tick 4.23 s: the car is just before the finish line.",
                "Tick 4.24 s: the car is past it. The game only knows ticks: it counts 4.24.",
                "The car crossed the line somewhere between the two ticks.",
                "ForeverTAS works out when, inside that tick, the car touched the line, to the nanosecond. Two runs that both show 4.24 are told apart."};
        return tr(texts[s]);
    }
    if (kind_ == QStringLiteral("pareto")) {
        // the best before this run, and this run
        std::pair<double, double> best = ParetoRun(0u);
        for (int i = 1; i <= s; ++i) {
            if (ParetoBetter(ParetoRun(static_cast<std::uint64_t>(i)), best)) best = ParetoRun(static_cast<std::uint64_t>(i));
        }
        const std::pair<double, double> run = ParetoRun(static_cast<std::uint64_t>(s + 1));
        if (t < 0.25) return tr("A new run arrives (the large dot). The ring is the best so far.");
        if (ParetoBetter(run, best)) return tr("It is at least as good on both lines and better on one: it becomes the best.");
        const bool firstBetter = run.first > best.first, secondBetter = run.second > best.second;
        if (firstBetter != secondBetter)
            return tr("It is better on one line but worse on the other: neither run is better, so the best stays.");
        return tr("It is worse on both lines: the best stays.");
    }
    if (kind_ == QStringLiteral("strategies")) {
        static const char *texts[] = {
                "Basic changes the whole window every attempt. Tree search changes two segments and keeps the rest as in the best run. Escalation changes one segment while it improves.",
                "A new attempt: other segments, the same counts.",
                "Escalation is stuck (no improvement for a while): it widens to two segments.",
                "Still two segments per attempt.",
                "Stuck again: four segments.",
                "Still four.",
                "Stuck again: every segment, like Basic.",
                "An improvement: escalation goes back to one segment, small careful steps again."};
        return tr(texts[s]);
    }
    if (kind_ == QStringLiteral("restarts")) {
        static const char *texts[] = {
                "Five searches start from the same base with other seeds. Each climbs fast at first.",
                "Each settles on what looks best from where it went: they stop improving, at different heights.",
                "The best of them (highlighted) is far better than the worst: running several is how you find it."};
        return tr(texts[s]);
    }
    if (kind_ == QStringLiteral("approximate")) {
        static const char *texts[] = {
                "The approximate physics runs attempts fast.",
                "One attempt beats the best on the approximate physics: a new best.",
                "ForeverTAS rebuilds that run on exact physics, as the game runs it.",
                "The exact run is the result. The drift is how far apart the two runs end: small drift, the approximate physics was right."};
        return tr(texts[s]);
    }
    return {};
}

// ---- the passes, run for real

const ManualDiagram::PassRun &ManualDiagram::passRun(const std::vector<std::string> &passes,
                                                     std::uint64_t attempt) const {
    if (passes == cachedPasses_ && attempt == cachedAttempt_) return cachedRun_;
    const auto sample = [](const std::vector<SandboxInputEvent> &source) {
        std::vector<SandboxInputEvent> events = source;
        std::stable_sort(events.begin(), events.end(),
                         [](const SandboxInputEvent &a, const SandboxInputEvent &b) { return a.timeMs < b.timeMs; });
        Track track;
        track.steer.resize(kTicks);
        track.accelerate.resize(kTicks);
        float steer = 0.0f;
        bool accelerate = false;
        std::size_t next = 0u;
        for (int i = 0; i < kTicks; ++i) {
            const std::int32_t time = (i + 1) * 10;   // simulation time of the user's i * 10 ms
            for (; next < events.size() && events[next].timeMs <= time; ++next) {
                const SandboxInputEvent &event = events[next];
                const bool pressed = event.value.switchState == PhysicsSandboxSwitchState::Pressed;
                switch (event.action) {
                case SandboxInputAction::Steer: steer = static_cast<float>(event.value.analog) / 65536.0f; break;
                case SandboxInputAction::SteerLeft: steer = pressed ? -1.0f : 0.0f; break;
                case SandboxInputAction::SteerRight: steer = pressed ? 1.0f : 0.0f; break;
                case SandboxInputAction::Accelerate: accelerate = pressed; break;
                default: break;
                }
            }
            track.steer[static_cast<std::size_t>(i)] = std::clamp(steer, -1.0f, 1.0f);
            track.accelerate[static_cast<std::size_t>(i)] = accelerate;
        }
        return track;
    };
    PassRun run;
    run.base = sample(SampleBaseline());
    std::vector<SandboxInputEvent> inputs = SampleBaseline();
    for (std::size_t index = 0; index < passes.size(); ++index) {
        const ModifierRegistration *pass = FindModifier(passes[index]);
        if (pass == nullptr) break;
        OptionSettings settings = pass->defaultSettings;
        // settings that change enough to see, every attempt
        if (passes[index] == kInputInsertionModifierId) {
            settings["steerMinCount"] = "1";
            settings["steerOffsetMin"] = "-0.45";
            settings["steerOffsetMax"] = "0.45";
            settings["steerMaxHoldMs"] = "600";
            settings["accelerateEnabled"] = "true";
            settings["accelerateMaxHoldMs"] = "300";
        } else if (passes[index] == kExistingEventPerturbationModifierId) {
            settings["minCount"] = "1";
        }
        settings["minTimeMs"] = std::to_string(kWindowFromMs);
        settings["maxTimeMs"] = std::to_string(kWindowToMs);
        const std::unique_ptr<InputMutator> mutator = pass->create(settings, 10u);
        if (!mutator) break;
        MutationRequest request{inputs};
        request.iterationIndex = attempt;
        request.passIndex = static_cast<std::uint32_t>(index);
        inputs = mutator->Mutate(request).inputs;
        run.after.push_back(sample(inputs));
    }
    cachedPasses_ = passes;
    cachedAttempt_ = attempt;
    cachedRun_ = std::move(run);
    return cachedRun_;
}

std::vector<ManualDiagram::Change> ManualDiagram::Changes(const Track &before, const Track &after) {
    std::vector<Change> changes;
    for (const bool steering : {true, false}) {
        for (int i = 0; i < kTicks;) {
            const auto differs = [&](int k) {
                const auto u = static_cast<std::size_t>(k);
                return steering ? std::abs(before.steer[u] - after.steer[u]) > 1e-4f
                                : before.accelerate[u] != after.accelerate[u];
            };
            if (!differs(i)) {
                ++i;
                continue;
            }
            Change change;
            change.from = i;
            change.steering = steering;
            // the span's largest change, for its label
            float largest = -1.0f;
            while (i < kTicks && differs(i)) {
                const auto u = static_cast<std::size_t>(i);
                const float delta = steering ? std::abs(before.steer[u] - after.steer[u]) : 1.0f;
                if (delta > largest) {
                    largest = delta;
                    change.before = steering ? before.steer[u] : (before.accelerate[u] ? 1.0f : 0.0f);
                    change.after = steering ? after.steer[u] : (after.accelerate[u] ? 1.0f : 0.0f);
                }
                ++i;
            }
            change.to = i;
            changes.push_back(change);
        }
    }
    std::sort(changes.begin(), changes.end(), [](const Change &a, const Change &b) { return a.from < b.from; });
    return changes;
}

QString ManualDiagram::describe(const QString &pass, const std::vector<Change> &changes) const {
    if (changes.empty()) return tr("%1 changed nothing this time: it draws from none up to its maximum").arg(pass);
    const auto side = [&](float steer) {
        const int percent = static_cast<int>(std::lround(std::abs(steer) * 100.0f));
        return percent == 0 ? tr("straight") : steer > 0 ? tr("%1% right").arg(percent) : tr("%1% left").arg(percent);
    };
    QStringList parts;
    for (std::size_t i = 0; i < changes.size() && i < 2u; ++i) {
        const Change &c = changes[i];
        const QString span = tr("%1 to %2").arg(Seconds(c.from / 100.0)).arg(Seconds(c.to / 100.0));
        parts << (c.steering ? tr("the steering from %1 (%2 instead of %3)").arg(span, side(c.after), side(c.before))
                             : (c.after > 0.5f ? tr("acceleration on from %1").arg(span) : tr("acceleration off from %1").arg(span)));
    }
    QString text = tr("%1 changed %2").arg(pass, parts.join(tr(", and ")));
    if (changes.size() == 3u) text += tr(", and 1 more change");
    else if (changes.size() > 3u) text += tr(", and %1 more changes").arg(changes.size() - 2u);
    return text;
}

// ---- drawing helpers

void ManualDiagram::background(QPainter *p, const QRectF &r) const {
    QRadialGradient glow(r.center() - QPointF(r.width() * 0.2, r.height() * 0.3), std::max(r.width(), r.height()) * 0.8);
    glow.setColorAt(0.0, surfaceColor_.lighter(135));
    glow.setColorAt(1.0, surfaceColor_.darker(115));
    p->setPen(Qt::NoPen);
    p->setBrush(glow);
    p->drawRoundedRect(r, 10, 10);
}

void ManualDiagram::glowLine(QPainter *p, const QPainterPath &path, const QColor &color, double width) const {
    p->setBrush(Qt::NoBrush);
    p->setPen(QPen(Alpha(color, 0.18), width * 4.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p->drawPath(path);
    p->setPen(QPen(Alpha(color, 0.35), width * 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p->drawPath(path);
    p->setPen(QPen(color, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p->drawPath(path);
}

void ManualDiagram::pill(QPainter *p, const QPointF &at, const QString &text, const QColor &color, bool filled) const {
    const QFontMetricsF metrics(p->font());
    const QRectF box(at.x() - metrics.horizontalAdvance(text) / 2 - 8, at.y() - metrics.height() / 2 - 3,
                     metrics.horizontalAdvance(text) + 16, metrics.height() + 6);
    p->setPen(filled ? Qt::NoPen : QPen(color, 1.2));
    p->setBrush(filled ? color : Alpha(color, 0.12));
    p->drawRoundedRect(box, box.height() / 2, box.height() / 2);
    p->setPen(filled ? QColor(0x10, 0x14, 0x11) : color);
    p->drawText(box, Qt::AlignCenter, text);
}

void ManualDiagram::card(QPainter *p, const QRectF &r, const QString &title, const QString &body, const QColor &color,
                         double lit) const {
    // lifted when lit: a glow, a fill of its colour
    if (lit > 0.01) {
        for (int i = 3; i >= 1; --i) {
            p->setPen(Qt::NoPen);
            p->setBrush(Alpha(color, 0.06 * lit));
            p->drawRoundedRect(r.adjusted(-i * 3, -i * 3, i * 3, i * 3), 12 + i * 3, 12 + i * 3);
        }
    }
    QLinearGradient fill(r.topLeft(), r.bottomLeft());
    fill.setColorAt(0.0, Alpha(color, 0.14 + 0.32 * lit));
    fill.setColorAt(1.0, Alpha(color, 0.05 + 0.18 * lit));
    p->setBrush(fill);
    p->setPen(QPen(Alpha(color, 0.35 + 0.65 * lit), 1.2));
    p->drawRoundedRect(r, 10, 10);
    QFont font = p->font();
    font.setBold(true);
    p->save();
    p->setFont(font);
    p->setPen(textColor_);
    const QRectF inner = r.adjusted(8, 6, -8, -6);
    if (body.isEmpty()) {
        p->drawText(inner, Qt::AlignCenter | Qt::TextWordWrap, title);
    } else {
        p->drawText(QRectF(inner.left(), inner.top(), inner.width(), inner.height() * 0.45), Qt::AlignHCenter | Qt::AlignBottom, title);
        p->setFont(p->font());
        font.setBold(false);
        font.setPixelSize(std::max(10, font.pixelSize() - 1));
        p->setFont(font);
        p->setPen(mutedColor_);
        p->drawText(QRectF(inner.left(), inner.top() + inner.height() * 0.5, inner.width(), inner.height() * 0.5),
                    Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, body);
    }
    p->restore();
}

void ManualDiagram::arrow(QPainter *p, QPointF from, QPointF to, const QColor &color, double width) const {
    p->setPen(QPen(color, width, Qt::SolidLine, Qt::RoundCap));
    p->drawLine(from, to);
    const QPointF d = to - from;
    const double length = std::hypot(d.x(), d.y());
    if (length < 1.0) return;
    const QPointF u = d / length, n(-u.y(), u.x());
    QPolygonF head;
    head << to << to - u * 9 + n * 4.5 << to - u * 9 - n * 4.5;
    p->setBrush(color);
    p->setPen(Qt::NoPen);
    p->drawPolygon(head);
}

void ManualDiagram::legend(QPainter *p, const QRectF &r, const std::vector<std::pair<QColor, QString>> &entries) const {
    const QFontMetricsF metrics(p->font());
    double x = r.right();
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        const double w = metrics.horizontalAdvance(it->second);
        x -= w;
        p->setPen(mutedColor_);
        p->drawText(QRectF(x, r.top(), w + 2, r.height()), Qt::AlignVCenter | Qt::AlignLeft, it->second);
        x -= 16;
        p->setPen(Qt::NoPen);
        p->setBrush(it->first);
        p->drawRoundedRect(QRectF(x, r.center().y() - 4, 11, 8), 3, 3);
        x -= 14;
    }
}

// ---- input timelines

void ManualDiagram::drawTrack(QPainter *p, const QRectF &r, const Track &before, const Track &after, double morph,
                              const std::vector<Change> &changes, double calloutAlpha, const QString &label,
                              bool showBefore) const {
    background(p, r);
    const QRectF plot = r.adjusted(10, 30, -10, -34);
    const auto x = [&](double tick) { return plot.left() + plot.width() * tick / kTicks; };
    const auto y = [&](double steer) { return plot.center().y() - steer * plot.height() / 2.0; };
    // the window
    const double w0 = x(kWindowFromMs / 10.0), w1 = x(kWindowToMs / 10.0);
    QLinearGradient band(QPointF(0, r.top()), QPointF(0, r.bottom()));
    band.setColorAt(0.0, Alpha(accentColor_, 0.16));
    band.setColorAt(1.0, Alpha(accentColor_, 0.04));
    p->fillRect(QRectF(w0, r.top() + 22, w1 - w0, r.height() - 30), band);
    p->setPen(QPen(Alpha(accentColor_, 0.5), 1, Qt::DashLine));
    p->drawLine(QPointF(w0, r.top() + 22), QPointF(w0, r.bottom() - 8));
    p->drawLine(QPointF(w1, r.top() + 22), QPointF(w1, r.bottom() - 8));
    p->setPen(Alpha(accentColor_, 0.95));
    p->drawText(QRectF(r.left(), r.top() + 4, r.width() - 12, 18), Qt::AlignRight | Qt::AlignVCenter,
                tr("window %1–%2: changes only there").arg(Seconds(kWindowFromMs / 1000.0, 1)).arg(Seconds(kWindowToMs / 1000.0, 1)));
    // the time axis
    p->setPen(QPen(Alpha(mutedColor_, 0.25), 1, Qt::DotLine));
    p->drawLine(QPointF(plot.left(), plot.center().y()), QPointF(plot.right(), plot.center().y()));
    QFont small = p->font();
    small.setPixelSize(10);
    p->save();
    p->setFont(small);
    for (int s = 0; s <= 4; ++s) {
        const double at = x(s * 100.0);
        p->setPen(Alpha(mutedColor_, 0.8));
        p->drawText(QRectF(at - 20, r.bottom() - 16, 40, 14), Qt::AlignCenter, QStringLiteral("%1 s").arg(s));
    }
    p->setPen(Alpha(mutedColor_, 0.7));
    p->drawText(QRectF(plot.left(), plot.top() - 2, 60, 12), Qt::AlignLeft, tr("right ↑"));
    p->drawText(QRectF(plot.left(), plot.bottom() - 10, 60, 12), Qt::AlignLeft, tr("left ↓"));
    p->restore();
    // the changed spans, lit
    for (const Change &c : changes) {
        QLinearGradient hot(QPointF(0, plot.top()), QPointF(0, plot.bottom()));
        hot.setColorAt(0.0, Alpha(warnColor_, 0.22 * calloutAlpha));
        hot.setColorAt(1.0, Alpha(warnColor_, 0.06 * calloutAlpha));
        p->fillRect(QRectF(x(c.from) - 2, plot.top() - 4, std::max(4.0, x(c.to) - x(c.from) + 4), plot.height() + 8), hot);
    }
    const auto path = [&](const Track &t, const Track *from, double blend) {
        QPainterPath line;
        for (int i = 0; i < kTicks; ++i) {
            const auto u = static_cast<std::size_t>(i);
            const double v = from == nullptr ? t.steer[u] : from->steer[u] + (t.steer[u] - from->steer[u]) * blend;
            const QPointF at(x(i + 0.5), y(v));
            if (i == 0) line.moveTo(at);
            else {
                line.lineTo(QPointF(at.x(), line.currentPosition().y()));
                line.lineTo(at);
            }
        }
        return line;
    };
    const auto area = [&](const QPainterPath &line) {
        QPainterPath filled = line;
        filled.lineTo(QPointF(x(kTicks), plot.center().y()));
        filled.lineTo(QPointF(x(0), plot.center().y()));
        filled.closeSubpath();
        return filled;
    };
    if (showBefore) {
        const QPainterPath was = path(before, nullptr, 0.0);
        p->setPen(Qt::NoPen);
        p->setBrush(Alpha(mutedColor_, 0.10));
        p->drawPath(area(was));
        p->setBrush(Qt::NoBrush);
        p->setPen(QPen(Alpha(mutedColor_, 0.75), 1.4, Qt::DashLine));
        p->drawPath(was);
    }
    const QPainterPath now = path(after, &before, morph);
    QLinearGradient fill(QPointF(0, plot.top()), QPointF(0, plot.bottom()));
    fill.setColorAt(0.0, Alpha(accentColor_, 0.30));
    fill.setColorAt(0.5, Alpha(accentColor_, 0.04));
    fill.setColorAt(1.0, Alpha(accentColor_, 0.30));
    p->setPen(Qt::NoPen);
    p->setBrush(fill);
    p->drawPath(area(now));
    glowLine(p, now, showBefore ? accentColor_ : textColor_, 1.8);
    // acceleration
    const double stripY = r.bottom() - 30;
    for (int i = 0; i < kTicks;) {
        const auto u = static_cast<std::size_t>(i);
        const bool on = morph < 0.5 ? before.accelerate[u] : after.accelerate[u];
        const bool changed = before.accelerate[u] != after.accelerate[u];
        int j = i;
        while (j < kTicks && (morph < 0.5 ? before.accelerate[static_cast<std::size_t>(j)] : after.accelerate[static_cast<std::size_t>(j)]) == on &&
               (before.accelerate[static_cast<std::size_t>(j)] != after.accelerate[static_cast<std::size_t>(j)]) == changed)
            ++j;
        if (on || changed) {
            const QColor color = changed && calloutAlpha > 0.05 ? warnColor_ : accentColor_;
            p->setPen(Qt::NoPen);
            p->setBrush(on ? Alpha(color, 0.85) : Alpha(color, 0.25));
            p->drawRoundedRect(QRectF(x(i) + 1, stripY, x(j) - x(i) - 2, 7), 3.5, 3.5);
        }
        i = j;
    }
    // callouts over the changes
    if (calloutAlpha > 0.02) {
        p->save();
        p->setOpacity(calloutAlpha);
        QFont font = p->font();
        font.setPixelSize(11);
        font.setBold(true);
        p->setFont(font);
        double lastRight = -1e9;
        for (const Change &c : changes) {
            const double cx = (x(c.from) + x(c.to)) / 2.0;
            const QString text = c.steering
                    ? (c.after > c.before ? tr("→ more right") : tr("→ more left"))
                    : (c.after > 0.5f ? tr("accelerate") : tr("release"));
            const double width = QFontMetricsF(font).horizontalAdvance(text) + 16;
            if (cx - width / 2 < lastRight + 4) continue;
            const double cy = c.steering ? plot.top() + 6 : stripY - 12;
            pill(p, QPointF(cx, cy), text, warnColor_);
            lastRight = cx + width / 2;
        }
        p->restore();
    }
    QFont bold = p->font();
    bold.setBold(true);
    p->save();
    p->setFont(bold);
    p->setPen(textColor_);
    p->drawText(QRectF(r.left() + 12, r.top() + 4, r.width() * 0.6, 18), Qt::AlignLeft | Qt::AlignVCenter, label);
    p->restore();
}

void ManualDiagram::drawPasses(QPainter *p, const QRectF &r, const std::vector<std::string> &passes,
                               const QStringList &labels) const {
    const PassRun &run = passRun(passes, static_cast<std::uint64_t>(step()));
    if (run.after.size() != passes.size()) return;
    const double t = phase();
    const QRectF top(r.left(), r.top(), r.width(), 18);
    legend(p, top, {{Alpha(mutedColor_, 0.8), tr("before")}, {accentColor_, tr("after")}, {warnColor_, tr("changed")}});
    const QRectF body = r.adjusted(0, 24, 0, 0);
    if (passes.size() == 1u) {
        const double morph = Ease(t, 0.18, 0.5);
        const std::vector<Change> changes = Changes(run.base, run.after.front());
        drawTrack(p, body, run.base, run.after.front(), morph, changes, Ease(t, 0.45, 0.6), labels.value(0), true);
        return;
    }
    const double gap = 10;
    const double h = (body.height() - gap * 2) / 3;
    const QRectF rows[3] = {QRectF(body.left(), body.top(), body.width(), h),
                            QRectF(body.left(), body.top() + h + gap, body.width(), h),
                            QRectF(body.left(), body.top() + 2 * (h + gap), body.width(), h)};
    drawTrack(p, rows[0], run.base, run.base, 1.0, {}, 0.0, labels.value(0), false);
    const double m1 = Ease(t, 0.12, 0.32), m2 = Ease(t, 0.5, 0.7);
    drawTrack(p, rows[1], run.base, run.after[0], m1, Changes(run.base, run.after[0]), Ease(t, 0.3, 0.4), labels.value(1), true);
    drawTrack(p, rows[2], run.after[0], run.after[1], m2, Changes(run.after[0], run.after[1]), Ease(t, 0.68, 0.78),
              labels.value(2), true);
    // the flow between the rows
    for (int i = 0; i < 2; ++i) {
        const double lit = i == 0 ? Ease(t, 0.05, 0.15) : Ease(t, 0.42, 0.5);
        const QPointF from(r.center().x(), rows[i].bottom() + 1), to(r.center().x(), rows[i + 1].top() + 1);
        arrow(p, from, to, Alpha(accentColor_, 0.3 + 0.7 * lit), 2.0);
    }
}

// ---- concept diagrams

void ManualDiagram::drawCoreLoop(QPainter *p, const QRectF &r) const {
    background(p, r);
    const QStringList titles{tr("Base"), tr("Target"), tr("Passes"), tr("Search"), tr("Keep")};
    const QStringList bodies{tr("the inputs you start from"), tr("what \"better\" means"), tr("what may change, where"),
                             tr("try, simulate, keep the best"), tr("the result becomes the base")};
    const QPointF c = r.center() + QPointF(0, 4);
    const double rx = r.width() * 0.36, ry = r.height() * 0.32;
    const double w = std::min(190.0, r.width() * 0.24), h = 66;
    std::vector<QPointF> centres;
    for (int i = 0; i < 5; ++i) {
        const double angle = -M_PI / 2 + i * 2 * M_PI / 5;
        centres.emplace_back(c.x() + rx * std::cos(angle), c.y() + ry * std::sin(angle));
    }
    // the ring and a token going round
    QPainterPath ring;
    ring.addEllipse(c, rx, ry);
    p->setPen(QPen(Alpha(accentColor_, 0.25), 2, Qt::DashLine));
    p->setBrush(Qt::NoBrush);
    p->drawPath(ring);
    const int s = step();
    const double t = Ease(phase(), 0.65, 1.0);
    const double a0 = -M_PI / 2 + s * 2 * M_PI / 5, a1 = a0 + t * 2 * M_PI / 5;
    QPainterPath travelled;
    for (int i = 0; i <= 24; ++i) {
        const double a = a0 + (a1 - a0) * i / 24.0;
        const QPointF at(c.x() + rx * std::cos(a), c.y() + ry * std::sin(a));
        if (i == 0) travelled.moveTo(at);
        else travelled.lineTo(at);
    }
    glowLine(p, travelled, accentColor_, 2.2);
    const QPointF token(c.x() + rx * std::cos(a1), c.y() + ry * std::sin(a1));
    p->setPen(Qt::NoPen);
    p->setBrush(Alpha(accentColor_, 0.3));
    p->drawEllipse(token, 10, 10);
    p->setBrush(accentColor_);
    p->drawEllipse(token, 5, 5);
    for (int i = 0; i < 5; ++i) {
        const double lit = i == s ? 1.0 - 0.5 * t : (i == (s + 1) % 5 ? 0.5 * t : 0.0);
        card(p, QRectF(centres[static_cast<std::size_t>(i)].x() - w / 2, centres[static_cast<std::size_t>(i)].y() - h / 2, w, h),
             QStringLiteral("%1  %2").arg(i + 1).arg(titles[i]), bodies[i], accentColor_, lit);
    }
    QFont font = p->font();
    font.setPixelSize(13);
    p->save();
    p->setFont(font);
    p->setPen(mutedColor_);
    p->drawText(QRectF(c.x() - rx * 0.6, c.y() - 20, rx * 1.2, 40), Qt::AlignCenter | Qt::TextWordWrap,
                tr("one part of the run\nat a time"));
    p->restore();
}

void ManualDiagram::drawSteps(QPainter *p, const QRectF &r) const {
    const double gap = 14;
    const QRectF left(r.left(), r.top(), (r.width() - gap) / 2, r.height());
    const QRectF right(left.right() + gap, r.top(), left.width(), r.height());
    for (const QRectF &panel : {left, right}) {
        const bool graded = panel == left;
        background(p, panel);
        const QRectF plot = panel.adjusted(30, 46, -14, -28);
        const QColor color = graded ? accentColor_ : warnColor_;
        QFont bold = p->font();
        bold.setBold(true);
        p->save();
        p->setFont(bold);
        p->setPen(textColor_);
        p->drawText(QRectF(panel.left() + 12, panel.top() + 8, panel.width() - 24, 18), Qt::AlignLeft,
                    graded ? tr("Closer to a point") : tr("Into a box"));
        p->restore();
        p->setPen(mutedColor_);
        p->drawText(QRectF(panel.left() + 12, panel.top() + 24, panel.width() - 24, 16), Qt::AlignLeft,
                    graded ? tr("every centimetre closer counts") : tr("reached, or nothing"));
        p->setPen(QPen(Alpha(mutedColor_, 0.4), 1));
        p->drawLine(plot.bottomLeft(), plot.topLeft());
        p->drawLine(plot.bottomLeft(), plot.bottomRight());
        p->setPen(Alpha(mutedColor_, 0.8));
        p->drawText(QRectF(plot.left(), plot.bottom() + 4, plot.width(), 16), Qt::AlignCenter, tr("attempts →"));
        p->save();
        p->translate(plot.left() - 12, plot.center().y());
        p->rotate(-90);
        p->drawText(QRectF(-60, -10, 120, 16), Qt::AlignCenter, tr("best so far →"));
        p->restore();
        QPainterPath line;
        line.moveTo(plot.bottomLeft());
        const int steps = 16;
        for (int i = 1; i <= steps; ++i) {
            const double xx = plot.left() + plot.width() * i / steps;
            const double yy = graded ? plot.bottom() - plot.height() * 0.9 * (1.0 - std::exp(-i / 5.0))
                                     : (i < 12 ? plot.bottom() - 1 : plot.bottom() - plot.height() * 0.9);
            line.lineTo(QPointF(xx, line.currentPosition().y()));
            line.lineTo(QPointF(xx, yy));
        }
        QPainterPath filled = line;
        filled.lineTo(plot.bottomRight());
        filled.closeSubpath();
        QLinearGradient fill(plot.topLeft(), plot.bottomLeft());
        fill.setColorAt(0.0, Alpha(color, 0.35));
        fill.setColorAt(1.0, Alpha(color, 0.02));
        p->setPen(Qt::NoPen);
        p->setBrush(fill);
        p->drawPath(filled);
        glowLine(p, line, color, 2.0);
        if (!graded) {
            QFont small = p->font();
            small.setPixelSize(11);
            p->save();
            p->setFont(small);
            pill(p, QPointF(plot.left() + plot.width() * 0.4, plot.bottom() - 18), tr("nothing to climb"), warnColor_, false);
            p->restore();
        }
    }
}

void ManualDiagram::drawButterfly(QPainter *p, const QRectF &r) const {
    background(p, r);
    const QRectF plot = r.adjusted(16, 40, -16, -22);
    legend(p, QRectF(r.left(), r.top() + 8, r.width() * 0.62, 18),
           {{Alpha(mutedColor_, 0.8), tr("original")}, {warnColor_, tr("changed early")}, {accentColor_, tr("changed late")}});
    const double early = plot.left() + plot.width() * 0.18, late = plot.left() + plot.width() * 0.68;
    const double targetX = plot.right() - plot.width() * 0.1;
    const auto y = [&](double x, double changeAt) {
        const double base = plot.center().y() + std::sin((x - plot.left()) / plot.width() * 5.0) * plot.height() * 0.14;
        if (x <= changeAt) return base;
        return base + std::pow((x - changeAt) / plot.width(), 2.0) * plot.height() * 0.95;
    };
    // the race so far: the step and its phase move the cars along
    const double sweep = std::min(1.0, (step() + Ease(phase(), 0.0, 0.85)) / 4.0);
    const double now = plot.left() + plot.width() * (0.08 + 0.92 * sweep);
    const auto path = [&](double changeAt) {
        QPainterPath line;
        for (int i = 0; i <= 240; ++i) {
            const double x = plot.left() + plot.width() * i / 240.0;
            if (x > now) break;
            if (i == 0) line.moveTo(x, y(x, changeAt));
            else line.lineTo(x, y(x, changeAt));
        }
        return line;
    };
    // the target's moment
    QLinearGradient band(QPointF(targetX - 18, 0), QPointF(targetX + 18, 0));
    band.setColorAt(0.0, Alpha(infoColor_, 0.0));
    band.setColorAt(0.5, Alpha(infoColor_, 0.18));
    band.setColorAt(1.0, Alpha(infoColor_, 0.0));
    p->fillRect(QRectF(targetX - 18, plot.top() - 6, 36, plot.height() + 12), band);
    p->setPen(infoColor_);
    p->drawText(QRectF(targetX - 90, plot.top() - 24, 180, 16), Qt::AlignCenter, tr("the target looks here"));
    p->setBrush(Qt::NoBrush);
    p->setPen(QPen(Alpha(mutedColor_, 0.8), 1.6, Qt::DashLine));
    p->drawPath(path(plot.right() + 1));
    glowLine(p, path(early), warnColor_, 2.0);
    glowLine(p, path(late), accentColor_, 2.0);
    // where each change was made
    for (const auto &[x, color, label] : {std::tuple{early, warnColor_, tr("small change")}, std::tuple{late, accentColor_, tr("same change")}}) {
        if (now < x) continue;
        p->setPen(Qt::NoPen);
        p->setBrush(Alpha(color, 0.3));
        p->drawEllipse(QPointF(x, y(x, x)), 9, 9);
        p->setBrush(color);
        p->drawEllipse(QPointF(x, y(x, x)), 4, 4);
        QFont small = p->font();
        small.setPixelSize(11);
        p->save();
        p->setFont(small);
        pill(p, QPointF(x, y(x, x) - 22), label, color, false);
        p->restore();
    }
    // the cars, where the race is now
    for (const auto &[changeAt, color] : {std::pair{plot.right() + 1, mutedColor_}, std::pair{early, warnColor_}, std::pair{late, accentColor_}}) {
        const QPointF car(now, y(now, changeAt));
        p->setPen(QPen(textColor_, 1.5));
        p->setBrush(color);
        p->drawEllipse(car, 6, 6);
    }
    // at the target: how far each ended
    if (now >= targetX) {
        const double yOriginal = y(targetX, plot.right() + 1);
        for (const auto &[changeAt, color, label] : {std::tuple{early, warnColor_, tr("far off")}, std::tuple{late, accentColor_, tr("close")}}) {
            const double yy = y(targetX, changeAt);
            p->setPen(QPen(color, 2));
            p->drawLine(QPointF(targetX + 10, yOriginal), QPointF(targetX + 10, yy));
            QFont small = p->font();
            small.setPixelSize(11);
            small.setBold(true);
            p->save();
            p->setFont(small);
            pill(p, QPointF(targetX - 40, (yOriginal + yy) / 2 + (label == tr("close") ? -14 : 0)), label, color);
            p->restore();
        }
    }
}

QRectF ManualDiagram::windowCurveArea() const {
    return boundingRect().adjusted(46, 44, -18, -36);
}

void ManualDiagram::drawEvaluationWindow(QPainter *p, const QRectF &r) const {
    background(p, r);
    const QRectF plot = windowCurveArea();
    constexpr double from = 3.0, to = 8.0, closest = 6.2;
    const auto distance = [&](double t) { return 2.0 + 0.9 * (t - closest) * (t - closest); };
    const double top = distance(from);
    const auto at = [&](double t) {
        return QPointF(plot.left() + plot.width() * (t - from) / (to - from), plot.bottom() - plot.height() * 0.92 * distance(t) / top);
    };
    // the window, with handles
    const double x0 = at(windowFrom_).x(), x1 = at(windowTo_).x();
    QLinearGradient band(QPointF(0, plot.top()), QPointF(0, plot.bottom()));
    band.setColorAt(0.0, Alpha(accentColor_, 0.28));
    band.setColorAt(1.0, Alpha(accentColor_, 0.06));
    p->fillRect(QRectF(x0, plot.top(), x1 - x0, plot.height()), band);
    for (const double x : {x0, x1}) {
        p->setPen(QPen(accentColor_, 2));
        p->drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        p->setPen(Qt::NoPen);
        p->setBrush(accentColor_);
        p->drawRoundedRect(QRectF(x - 5, plot.top() - 2, 10, 22), 4, 4);
    }
    QFont small = p->font();
    small.setPixelSize(11);
    p->save();
    p->setFont(small);
    pill(p, QPointF((x0 + x1) / 2, plot.bottom() - 14), tr("window"), accentColor_, false);
    p->restore();
    // the run's distance to the point
    QPainterPath curve;
    for (int i = 0; i <= 200; ++i) {
        const double t = from + (to - from) * i / 200.0;
        if (i == 0) curve.moveTo(at(t));
        else curve.lineTo(at(t));
    }
    QPainterPath filled = curve;
    filled.lineTo(plot.bottomRight());
    filled.lineTo(plot.bottomLeft());
    filled.closeSubpath();
    QLinearGradient fill(plot.topLeft(), plot.bottomLeft());
    fill.setColorAt(0.0, Alpha(infoColor_, 0.22));
    fill.setColorAt(1.0, Alpha(infoColor_, 0.02));
    p->setPen(Qt::NoPen);
    p->setBrush(fill);
    p->drawPath(filled);
    glowLine(p, curve, infoColor_, 1.8);
    p->setPen(QPen(Alpha(mutedColor_, 0.5), 1));
    p->drawLine(plot.bottomLeft(), plot.bottomRight());
    p->drawLine(plot.bottomLeft(), plot.topLeft());
    p->setPen(mutedColor_);
    p->drawText(QRectF(plot.left(), plot.bottom() + 6, plot.width(), 16), Qt::AlignCenter, tr("race time →"));
    p->save();
    p->translate(plot.left() - 16, plot.center().y());
    p->rotate(-90);
    p->drawText(QRectF(-90, -10, 180, 16), Qt::AlignCenter, tr("distance to the point"));
    p->restore();
    // the run's own closest moment, and the moment the target judges
    const double judged = std::clamp(closest, windowFrom_, windowTo_);
    p->setPen(Qt::NoPen);
    p->setBrush(Alpha(mutedColor_, 0.9));
    p->drawEllipse(at(closest), 4, 4);
    p->setBrush(Alpha(accentColor_, 0.3));
    p->drawEllipse(at(judged), 11, 11);
    p->setBrush(accentColor_);
    p->drawEllipse(at(judged), 5.5, 5.5);
    const QString note = judged == closest ? tr("judged: the closest moment, inside the window")
                         : judged == windowTo_ ? tr("judged: the window's end (the closest moment is later)")
                                               : tr("judged: the window's start (the closest moment was earlier)");
    QFont bold = p->font();
    bold.setBold(true);
    p->save();
    p->setFont(bold);
    pill(p, QPointF(r.center().x(), r.top() + 20), note, accentColor_);
    p->restore();
}

void ManualDiagram::drawBoxDiagonal(QPainter *p, const QRectF &r) const {
    background(p, r);
    const QRectF area = r.adjusted(14, 36, -14, -12);
    const double s = std::min(area.width() * 0.62, area.height());
    const QRectF box(area.center().x() + s * 0.05, area.top() + s * 0.04, s * 0.52, s * 0.9);
    const QPointF along(0.7071, -0.7071), across(0.7071, 0.7071);
    const QPointF middle(box.left() - s * 0.42, box.center().y() + s * 0.22);
    constexpr double kSpeed = 50.0;
    const double metres = 30.0 / box.width();
    std::vector<QPointF> starts;
    std::vector<double> entry;   // how far along each enters
    for (int i = -1; i <= 1; ++i) {
        const QPointF start = middle + across * (i * s * 0.17);
        starts.push_back(start);
        double t = (box.left() - start.x()) / along.x();
        if ((start + along * t).y() > box.bottom()) t = (box.bottom() - start.y()) / along.y();
        entry.push_back(t);
    }
    const double longest = *std::max_element(entry.begin(), entry.end());
    const double travelled = (longest + s * 0.12) * std::min(1.0, (step() + Ease(phase(), 0.0, 0.9)) / 3.0);
    const double clock = 1.0 + travelled * metres / kSpeed;
    // the box, its entered face lit
    QLinearGradient boxFill(box.topLeft(), box.bottomRight());
    boxFill.setColorAt(0.0, Alpha(infoColor_, 0.22));
    boxFill.setColorAt(1.0, Alpha(infoColor_, 0.06));
    p->setPen(QPen(Alpha(infoColor_, 0.9), 1.6));
    p->setBrush(boxFill);
    p->drawRoundedRect(box, 4, 4);
    p->setPen(infoColor_);
    p->drawText(box.adjusted(0, 0, 0, -8), Qt::AlignHCenter | Qt::AlignBottom, tr("box"));
    // the runs
    const QColor colors[3] = {warnColor_, accentColor_, QColor(0xc8, 0x8c, 0xe6)};
    QFont small = p->font();
    small.setPixelSize(11);
    small.setBold(true);
    for (int i = 0; i < 3; ++i) {
        const QPointF start = starts[static_cast<std::size_t>(i)];
        const double shown = std::min(travelled, entry[static_cast<std::size_t>(i)] + s * 0.12);
        QPainterPath line;
        line.moveTo(start);
        line.lineTo(start + along * shown);
        p->setPen(QPen(Alpha(colors[i], 0.25), 1, Qt::DashLine));
        p->drawLine(start, start + along * (entry[static_cast<std::size_t>(i)] + s * 0.12));
        glowLine(p, line, colors[i], 2.0);
        const QPointF car = start + along * std::min(travelled, entry[static_cast<std::size_t>(i)] + s * 0.12);
        p->setPen(QPen(textColor_, 1.4));
        p->setBrush(colors[i]);
        p->drawEllipse(car, 6, 6);
        if (travelled >= entry[static_cast<std::size_t>(i)]) {
            const QPointF hit = start + along * entry[static_cast<std::size_t>(i)];
            p->setPen(Qt::NoPen);
            p->setBrush(Alpha(colors[i], 0.35));
            p->drawEllipse(hit, 10, 10);
            p->save();
            p->setFont(small);
            pill(p, QPointF(box.center().x() + 8, hit.y()), tr("in at %1").arg(Seconds(1.0 + entry[static_cast<std::size_t>(i)] * metres / kSpeed)), colors[i]);
            p->restore();
        }
    }
    // equally far along: a line through the cars
    const double common = std::min(travelled, *std::min_element(entry.begin(), entry.end()));
    p->setPen(QPen(Alpha(textColor_, 0.6), 1.2, Qt::DashLine));
    p->drawLine(starts.front() + along * common - across * 14, starts.back() + along * common + across * 14);
    p->save();
    QFont clockFont = p->font();
    clockFont.setPixelSize(13);
    clockFont.setBold(true);
    p->setFont(clockFont);
    pill(p, QPointF(r.left() + 70, r.top() + 20), tr("race time %1").arg(Seconds(clock)), textColor_, false);
    p->restore();
    p->setPen(mutedColor_);
    p->drawText(QRectF(r.right() - 180, r.top() + 10, 166, 18), Qt::AlignRight, tr("seen from above"));
}

void ManualDiagram::drawPreciseFinish(QPainter *p, const QRectF &r) const {
    background(p, r);
    const QRectF plot = r.adjusted(30, 50, -30, -40);
    const double ground = plot.bottom() - 10;
    const double x0 = plot.left() + plot.width() * 0.28, x1 = plot.left() + plot.width() * 0.72;
    const double line = plot.left() + plot.width() * 0.585;
    const int s = step();
    const double t = phase();
    // the road and the finish
    QLinearGradient road(QPointF(0, ground), QPointF(0, ground + 14));
    road.setColorAt(0.0, Alpha(mutedColor_, 0.35));
    road.setColorAt(1.0, Alpha(mutedColor_, 0.0));
    p->fillRect(QRectF(plot.left(), ground, plot.width(), 14), road);
    const int rows = 12;
    const double cell = (ground - plot.top()) / rows;
    for (int k = 0; k < rows; ++k) {
        for (int c = 0; c < 2; ++c) {
            p->fillRect(QRectF(line - cell + c * cell, plot.top() + k * cell, cell, cell),
                        (k + c) % 2 ? QColor(0xf0, 0xf3, 0xef) : QColor(0x1a, 0x1d, 0x1b));
        }
    }
    p->setPen(QPen(Alpha(textColor_, 0.6), 1));
    p->setBrush(Qt::NoBrush);
    p->drawRect(QRectF(line - cell, plot.top(), 2 * cell, ground - plot.top()));
    p->setPen(textColor_);
    p->drawText(QRectF(line - 60, plot.top() - 22, 120, 16), Qt::AlignCenter, tr("finish line"));
    // ticks
    QFont small = p->font();
    small.setPixelSize(11);
    for (const auto &[x, label] : {std::pair{x0, tr("tick 4.23 s")}, std::pair{x1, tr("tick 4.24 s")}}) {
        p->setPen(QPen(Alpha(mutedColor_, 0.6), 1, Qt::DashLine));
        p->drawLine(QPointF(x, plot.top()), QPointF(x, ground + 12));
        p->setPen(mutedColor_);
        p->drawText(QRectF(x - 60, ground + 16, 120, 16), Qt::AlignCenter, label);
    }
    // the car: one tick, then the next
    const auto car = [&](double x, double alpha) {
        const QRectF body(x - 34, ground - 22, 68, 18);
        p->setPen(Qt::NoPen);
        p->setBrush(Alpha(accentColor_, alpha));
        p->drawRoundedRect(body, 7, 7);
        p->setBrush(Alpha(textColor_, alpha * 0.8));
        p->drawEllipse(QPointF(x - 20, ground - 3), 6, 6);
        p->drawEllipse(QPointF(x + 20, ground - 3), 6, 6);
    };
    if (s == 0) car(x0, 1.0);
    else {
        car(x0, 0.25);
        car(x1, s == 1 ? Ease(t, 0.0, 0.25) : 1.0);
    }
    if (s == 1 && t > 0.4) {
        p->save();
        QFont bold = small;
        bold.setBold(true);
        p->setFont(bold);
        pill(p, QPointF(x1, ground - 44), tr("the game: 4.24"), mutedColor_);
        p->restore();
    }
    // the bracket, narrowing on the crossing
    if (s >= 2) {
        double lo = x0 + 34, hi = x1 + 34;   // the car's nose at each tick
        const double cross = line;
        const int halvings = s == 3 ? static_cast<int>(std::floor(Ease(t, 0.05, 0.8) * 9.0)) : 0;
        for (int k = 0; k < halvings; ++k) {
            const double mid = (lo + hi) / 2;
            (mid < cross ? lo : hi) = mid;
        }
        QLinearGradient fill(QPointF(lo, 0), QPointF(hi, 0));
        fill.setColorAt(0.0, Alpha(warnColor_, 0.12));
        fill.setColorAt(0.5, Alpha(warnColor_, 0.32));
        fill.setColorAt(1.0, Alpha(warnColor_, 0.12));
        p->fillRect(QRectF(lo, plot.top() + 8, std::max(2.0, hi - lo), ground - plot.top() - 30), fill);
        p->setPen(QPen(warnColor_, 2));
        p->drawLine(QPointF(lo, plot.top() + 8), QPointF(lo, ground - 22));
        p->drawLine(QPointF(hi, plot.top() + 8), QPointF(hi, ground - 22));
        p->save();
        QFont bold = small;
        bold.setBold(true);
        p->setFont(bold);
        const QString text = s == 2 ? tr("crossed somewhere in here")
                             : (halvings >= 9 ? tr("crossed at 4.236 418 207 s") : tr("narrowing…"));
        pill(p, QPointF((lo + hi) / 2, (plot.top() + ground) / 2 - 10), text, warnColor_);
        p->restore();
    }
}

void ManualDiagram::drawPareto(QPainter *p, const QRectF &r) const {
    background(p, r);
    const QRectF plot = r.adjusted(52, 22, -20, -40);
    p->setPen(QPen(Alpha(mutedColor_, 0.5), 1));
    p->drawLine(plot.bottomLeft(), plot.topLeft());
    p->drawLine(plot.bottomLeft(), plot.bottomRight());
    p->setPen(mutedColor_);
    p->drawText(QRectF(plot.left(), plot.bottom() + 8, plot.width(), 16), Qt::AlignCenter, tr("line 1: max car.speed  →  better"));
    p->save();
    p->translate(plot.left() - 22, plot.center().y());
    p->rotate(-90);
    p->drawText(QRectF(-110, -10, 220, 16), Qt::AlignCenter, tr("line 2: max car.y  →  better"));
    p->restore();
    const auto at = [&](const std::pair<double, double> &v) {
        return QPointF(plot.left() + plot.width() * v.first, plot.bottom() - plot.height() * v.second);
    };
    const int s = step();
    const double t = phase();
    std::pair<double, double> best = ParetoRun(0u);
    std::vector<std::pair<double, double>> earlier{best};
    for (int i = 1; i <= s; ++i) {
        const auto run = ParetoRun(static_cast<std::uint64_t>(i));
        earlier.push_back(run);
        if (ParetoBetter(run, best)) best = run;
    }
    const auto run = ParetoRun(static_cast<std::uint64_t>(s + 1));
    const bool replaces = ParetoBetter(run, best);
    // where a run must land to replace the best
    const QPointF corner = at(best);
    QLinearGradient shade(corner, plot.topRight());
    shade.setColorAt(0.0, Alpha(accentColor_, 0.26));
    shade.setColorAt(1.0, Alpha(accentColor_, 0.06));
    p->fillRect(QRectF(corner.x(), plot.top(), plot.right() - corner.x(), corner.y() - plot.top()), shade);
    QFont small = p->font();
    small.setPixelSize(11);
    p->save();
    p->setFont(small);
    p->setPen(accentColor_);
    p->drawText(QRectF(corner.x() + 8, plot.top() + 6, plot.right() - corner.x() - 12, 32), Qt::AlignLeft | Qt::TextWordWrap,
                tr("a run here replaces the best"));
    p->restore();
    for (const auto &e : earlier) {
        p->setPen(Qt::NoPen);
        p->setBrush(Alpha(mutedColor_, 0.55));
        p->drawEllipse(at(e), 3.5, 3.5);
    }
    // the new run, compared on each line
    const QPointF dot = at(run);
    const double appear = Ease(t, 0.0, 0.2);
    if (t > 0.25) {
        const double lit = Ease(t, 0.25, 0.45);
        const QColor first = run.first >= best.first ? accentColor_ : QColor(0xf0, 0x7b, 0x78);
        const QColor second = run.second >= best.second ? accentColor_ : QColor(0xf0, 0x7b, 0x78);
        p->setPen(QPen(Alpha(first, lit), 2, Qt::DashLine));
        p->drawLine(dot, QPointF(corner.x(), dot.y()));
        p->setPen(QPen(Alpha(second, lit), 2, Qt::DashLine));
        p->drawLine(dot, QPointF(dot.x(), corner.y()));
    }
    p->setPen(Qt::NoPen);
    p->setBrush(Alpha(warnColor_, 0.3 * appear));
    p->drawEllipse(dot, 13 * appear, 13 * appear);
    p->setBrush(Alpha(warnColor_, appear));
    p->drawEllipse(dot, 6.5 * appear, 6.5 * appear);
    // the best: a ring that moves when replaced
    const QPointF ring = replaces ? corner + (dot - corner) * Ease(t, 0.55, 0.75) : corner;
    p->setBrush(Qt::NoBrush);
    p->setPen(QPen(Alpha(accentColor_, 0.35), 7));
    p->drawEllipse(ring, 12, 12);
    p->setPen(QPen(accentColor_, 2.4));
    p->drawEllipse(ring, 12, 12);
    p->save();
    p->setFont(small);
    pill(p, ring + QPointF(0, 26), tr("best"), accentColor_);
    p->restore();
}

void ManualDiagram::drawStrategies(QPainter *p, const QRectF &r) const {
    background(p, r);
    constexpr int kSegments = 8;
    const int s = step();
    const double t = phase();
    const QStringList names{tr("Basic"), tr("Tree search"), tr("Adaptive escalation")};
    static const int kEscalation[] = {1, 1, 2, 2, 4, 4, 8, 1};
    const double labelWidth = 150;
    const QRectF lanes = r.adjusted(14, 34, -14, -14);
    legend(p, QRectF(r.left(), r.top() + 8, r.width() - 14, 18),
           {{accentColor_, tr("changed this attempt")}, {Alpha(mutedColor_, 0.4), tr("kept from the best")}});
    const double h = lanes.height() / 3;
    for (int row = 0; row < 3; ++row) {
        const QRectF lane(lanes.left(), lanes.top() + h * row, lanes.width(), h);
        QFont bold = p->font();
        bold.setBold(true);
        p->save();
        p->setFont(bold);
        p->setPen(textColor_);
        p->drawText(QRectF(lane.left(), lane.top(), labelWidth, lane.height() * 0.6), Qt::AlignLeft | Qt::AlignBottom, names[row]);
        p->restore();
        const int changed = row == 0 ? kSegments : row == 1 ? 2 : kEscalation[s];
        p->setPen(mutedColor_);
        p->drawText(QRectF(lane.left(), lane.top() + lane.height() * 0.6, labelWidth, 18), Qt::AlignLeft,
                    row == 0 ? tr("the whole window") : changed == 1 ? tr("1 segment changed") : tr("%1 segments changed").arg(changed));
        std::vector<bool> lit(kSegments, row == 0);
        for (int k = 0, guard = 0; row > 0 && k < changed && guard < 64; ++guard) {
            const int seg = static_cast<int>(Hash01(static_cast<std::uint64_t>(s) * 3u + static_cast<std::uint64_t>(row), static_cast<std::uint64_t>(guard)) * kSegments);
            if (!lit[static_cast<std::size_t>(seg)]) {
                lit[static_cast<std::size_t>(seg)] = true;
                ++k;
            }
        }
        const QRectF strip(lane.left() + labelWidth, lane.top() + lane.height() * 0.18, lane.width() - labelWidth, lane.height() * 0.64);
        const double w = strip.width() / kSegments;
        const double appear = Ease(t, 0.05, 0.3);
        for (int k = 0; k < kSegments; ++k) {
            const QRectF cell(strip.left() + w * k + 2, strip.top(), w - 4, strip.height());
            const bool on = lit[static_cast<std::size_t>(k)];
            if (on) {
                QLinearGradient fill(cell.topLeft(), cell.bottomLeft());
                fill.setColorAt(0.0, Alpha(accentColor_, 0.85 * appear + 0.1));
                fill.setColorAt(1.0, Alpha(accentColor_, 0.45 * appear + 0.05));
                p->setPen(Qt::NoPen);
                p->setBrush(fill);
            } else {
                p->setPen(Qt::NoPen);
                p->setBrush(Alpha(mutedColor_, 0.14));
            }
            p->drawRoundedRect(cell, 6, 6);
            // a sketch of the steering in it: a new one where changed
            QPainterPath wave;
            for (int i = 0; i <= 16; ++i) {
                const double xx = cell.left() + 4 + (cell.width() - 8) * i / 16.0;
                const double seed = on ? Hash01(static_cast<std::uint64_t>(s) * 31u + static_cast<std::uint64_t>(row), static_cast<std::uint64_t>(k)) * 6.0 : k * 0.7;
                const double yy = cell.center().y() + std::sin(i * 0.6 + seed) * cell.height() * 0.22;
                if (i == 0) wave.moveTo(xx, yy);
                else wave.lineTo(xx, yy);
            }
            p->setBrush(Qt::NoBrush);
            p->setPen(QPen(on ? QColor(0x10, 0x14, 0x11) : Alpha(mutedColor_, 0.5), 1.4));
            p->drawPath(wave);
        }
        if (row == 2) {
            static const char *notes[] = {"improving", "improving", "stuck: widen", "", "stuck: widen", "", "stuck: all", "improved: back to 1"};
            if (*notes[s]) {
                QFont small = p->font();
                small.setPixelSize(11);
                small.setBold(true);
                p->save();
                p->setFont(small);
                const bool good = s < 2 || s == 7;
                pill(p, QPointF(strip.right() - 60, lane.top() + 4), tr(notes[s]), good ? accentColor_ : warnColor_);
                p->restore();
            }
        }
    }
}

void ManualDiagram::drawRestarts(QPainter *p, const QRectF &r) const {
    background(p, r);
    const QRectF plot = r.adjusted(52, 20, -110, -40);
    p->setPen(QPen(Alpha(mutedColor_, 0.5), 1));
    p->drawLine(plot.bottomLeft(), plot.topLeft());
    p->drawLine(plot.bottomLeft(), plot.bottomRight());
    p->setPen(mutedColor_);
    p->drawText(QRectF(plot.left(), plot.bottom() + 8, plot.width(), 16), Qt::AlignCenter, tr("attempts →"));
    p->save();
    p->translate(plot.left() - 22, plot.center().y());
    p->rotate(-90);
    p->drawText(QRectF(-70, -10, 140, 16), Qt::AlignCenter, tr("best so far →"));
    p->restore();
    constexpr int kRestarts = 5, kSteps = 60;
    const double progress = std::min(1.0, (step() + Ease(phase(), 0.0, 0.9)) / 2.0);
    const QColor colors[kRestarts] = {QColor(0x69, 0xaf, 0xe5), QColor(0xe9, 0xb4, 0x5b), QColor(0xc8, 0x8c, 0xe6),
                                      QColor(0xf0, 0x7b, 0x78), QColor(0x62, 0xd0, 0x90)};
    std::vector<double> plateaus;
    int bestRestart = 0;
    for (int k = 0; k < kRestarts; ++k) {
        plateaus.push_back(0.3 + 0.62 * Hash01(77u, static_cast<std::uint64_t>(k)));
        if (plateaus.back() > plateaus[static_cast<std::size_t>(bestRestart)]) bestRestart = k;
    }
    const bool settled = step() == 2;
    std::vector<double> labelled;
    for (int k = 0; k < kRestarts; ++k) {
        const double speed = 4.0 + 8.0 * Hash01(91u, static_cast<std::uint64_t>(k));
        QPainterPath line;
        double value = 0.0;
        line.moveTo(plot.bottomLeft());
        for (int i = 1; i <= kSteps * progress; ++i) {
            const double target = plateaus[static_cast<std::size_t>(k)] * (1.0 - std::exp(-i / speed));
            if (Hash01(static_cast<std::uint64_t>(k) * 1000u + static_cast<std::uint64_t>(i), 5u) < 0.35) value = target;
            const double xx = plot.left() + plot.width() * i / kSteps;
            line.lineTo(QPointF(xx, line.currentPosition().y()));
            line.lineTo(QPointF(xx, plot.bottom() - plot.height() * value));
        }
        const bool highlight = settled && k == bestRestart;
        const QColor color = settled && !highlight ? Alpha(colors[k], 0.45) : colors[k];
        glowLine(p, line, color, highlight ? 2.6 : 1.6);
        QPointF end = line.currentPosition();
        // labels apart: below the ones already placed when too close
        for (const double placed : labelled)
            if (std::abs(end.y() - placed) < 14) end.setY(placed + 14);
        labelled.push_back(end.y());
        QFont small = p->font();
        small.setPixelSize(11);
        small.setBold(highlight);
        p->save();
        p->setFont(small);
        p->setPen(color);
        p->drawText(QRectF(end.x() + 8, end.y() - 8, 100, 16), Qt::AlignLeft,
                    highlight ? tr("restart %1: best").arg(k + 1) : tr("restart %1").arg(k + 1));
        p->restore();
    }
}

void ManualDiagram::drawApproximate(QPainter *p, const QRectF &r) const {
    background(p, r);
    const QStringList titles{tr("Approximate"), tr("New best"), tr("Exact again"), tr("Result")};
    const QStringList bodies{tr("many attempts, fast, approximate"), tr("on the approximate physics"),
                             tr("the same inputs, the game's physics"), tr("the exact run, and its drift")};
    const QColor colors[4] = {infoColor_, warnColor_, accentColor_, accentColor_};
    const int s = step();
    const double t = phase();
    const double w = std::min(170.0, (r.width() - 80) / 4.0), h = 62;
    std::vector<QRectF> boxes;
    for (int i = 0; i < 4; ++i)
        boxes.emplace_back(r.left() + 18 + (r.width() - 36 - w) * i / 3.0, r.top() + 18, w, h);
    for (int i = 0; i < 3; ++i)
        arrow(p, QPointF(boxes[static_cast<std::size_t>(i)].right() + 4, boxes[static_cast<std::size_t>(i)].center().y()),
              QPointF(boxes[static_cast<std::size_t>(i) + 1].left() - 4, boxes[static_cast<std::size_t>(i)].center().y()),
              Alpha(mutedColor_, i < s ? 0.9 : 0.35), 1.8);
    for (int i = 0; i < 4; ++i)
        card(p, boxes[static_cast<std::size_t>(i)], titles[i], bodies[i], colors[i], i == s ? 1.0 : i < s ? 0.25 : 0.0);
    // a token travelling to the next stage
    if (s < 3 && t > 0.6) {
        const double k = Ease(t, 0.6, 1.0);
        const QPointF from(boxes[static_cast<std::size_t>(s)].right(), boxes[static_cast<std::size_t>(s)].center().y());
        const QPointF to(boxes[static_cast<std::size_t>(s) + 1].left(), from.y());
        p->setPen(Qt::NoPen);
        p->setBrush(Alpha(colors[s + 1], 0.35));
        p->drawEllipse(from + (to - from) * k, 9, 9);
        p->setBrush(colors[s + 1]);
        p->drawEllipse(from + (to - from) * k, 4.5, 4.5);
    }
    // the two runs: what the twin expected, what exact physics gave
    const QRectF below(r.left() + 30, boxes.front().bottom() + 22, r.width() - 60, r.bottom() - boxes.front().bottom() - 34);
    const double shown = s == 0 ? 0.0 : s == 1 ? Ease(t, 0.1, 0.8) : 1.0;
    const auto path = [&](bool exact) {
        QPainterPath line;
        for (int i = 0; i <= 120; ++i) {
            const double f = i / 120.0;
            if (f > shown) break;
            const double x = below.left() + below.width() * 0.72 * f;
            const double y = below.center().y() + std::sin(f * 6.0) * below.height() * 0.28 + (exact ? std::pow(f, 3.0) * 9.0 : 0.0);
            if (i == 0) line.moveTo(x, y);
            else line.lineTo(x, y);
        }
        return line;
    };
    if (shown > 0.0) {
        const QPainterPath twin = path(false);
        p->setBrush(Qt::NoBrush);
        p->setPen(QPen(infoColor_, 2, Qt::DashLine));
        p->drawPath(twin);
        if (s >= 2) {
            const QPainterPath exact = path(true);
            glowLine(p, exact, accentColor_, 2.0);
            const QPointF a = twin.currentPosition(), b = exact.currentPosition();
            if (s == 3) {
                p->setPen(QPen(warnColor_, 2));
                p->drawLine(a + QPointF(10, 0), b + QPointF(10, 0));
                QFont small = p->font();
                small.setPixelSize(11);
                small.setBold(true);
                p->save();
                p->setFont(small);
                pill(p, QPointF((a.x() + below.right()) / 2 + 30, (a.y() + b.y()) / 2), tr("drift: 9 mm"), warnColor_);
                p->restore();
            }
        }
        legend(p, QRectF(below.left(), below.bottom() - 4, below.width(), 16),
               {{infoColor_, tr("the approximate run")}, {accentColor_, tr("the exact run")}});
    }
}

void ManualDiagram::drawTabsModel(QPainter *p, const QRectF &r) const {
    background(p, r);
    QFont bold = p->font();
    bold.setBold(true);
    p->save();
    p->setFont(bold);
    p->setPen(textColor_);
    p->drawText(QRectF(r.left() + 14, r.top() + 8, r.width(), 18), Qt::AlignLeft, tr("Map A01"));
    p->restore();
    p->setPen(mutedColor_);
    p->drawText(QRectF(r.left() + 80, r.top() + 8, r.width(), 18), Qt::AlignLeft, tr("its History holds every search on it"));
    const double rowH = (r.height() - 44) / 2;
    const QStringList tases{tr("TAS “Wall line”"), tr("TAS “Safe line”")};
    const QColor colors[2] = {accentColor_, infoColor_};
    for (int t = 0; t < 2; ++t) {
        const double y = r.top() + 36 + rowH * t;
        const QRectF tas(r.left() + 14, y + 6, 140, rowH - 16);
        card(p, tas, tases[t], tr("a run you work on"), colors[t], 0.6);
        // its base, revision after revision
        const int revisions = t == 0 ? 4 : 2;
        const QStringList kinds{tr("replay"), tr("kept"), tr("edit"), tr("kept")};
        double x = tas.right() + 18;
        for (int k = 0; k < revisions; ++k) {
            const QRectF rev(x, tas.center().y() - 15, 74, 30);
            const bool latest = k == revisions - 1;
            p->setPen(QPen(Alpha(colors[t], latest ? 1.0 : 0.45), 1.2));
            p->setBrush(Alpha(colors[t], latest ? 0.28 : 0.08));
            p->drawRoundedRect(rev, 15, 15);
            QFont small = p->font();
            small.setPixelSize(11);
            p->save();
            p->setFont(small);
            p->setPen(latest ? textColor_ : mutedColor_);
            p->drawText(rev, Qt::AlignCenter, QStringLiteral("r%1 · %2").arg(k + 1).arg(kinds[k]));
            p->restore();
            if (!latest) arrow(p, QPointF(rev.right() + 1, rev.center().y()), QPointF(rev.right() + 11, rev.center().y()), Alpha(colors[t], 0.6));
            x += 84;
        }
        const QPointF latest(x - 10, tas.center().y());
        // tabs showing it
        const int tabs = t == 0 ? 2 : 1;
        for (int k = 0; k < tabs; ++k) {
            const QRectF tab(r.right() - 168, tas.top() + k * (tas.height() / 2 + 2), 154, tabs == 1 ? tas.height() : tas.height() / 2 - 2);
            card(p, tab, t == 0 ? (k == 0 ? tr("Tab: speed setup") : tr("Tab: finish setup")) : tr("Tab"), {}, colors[t], 0.0);
            arrow(p, QPointF(tab.left() - 4, tab.center().y()), latest + QPointF(4, 0), Alpha(colors[t], 0.6));
        }
    }
}

void ManualDiagram::paint(QPainter *p) {
    QFont font = p->font();
    font.setPixelSize(12);
    p->setFont(font);
    p->setRenderHint(QPainter::Antialiasing);
    const QRectF r = boundingRect().adjusted(1, 1, -1, -1);
    if (kind_ == QStringLiteral("passes-chain"))
        drawPasses(p, r, {kInputInsertionModifierId, kExistingEventPerturbationModifierId},
                   {tr("1  The base run"), tr("2  After Input insertion"), tr("3  After Input changes: the attempt")});
    else if (kind_ == QStringLiteral("pass-insertion")) drawPasses(p, r, {kInputInsertionModifierId}, {tr("Input insertion")});
    else if (kind_ == QStringLiteral("pass-perturbation")) drawPasses(p, r, {kExistingEventPerturbationModifierId}, {tr("Input changes")});
    else if (kind_ == QStringLiteral("pass-deletion")) drawPasses(p, r, {kInputDeletionModifierId}, {tr("Input deletion")});
    else if (kind_ == QStringLiteral("pass-smooth")) drawPasses(p, r, {kSmoothSteeringModifierId}, {tr("Smooth steering")});
    else if (kind_ == QStringLiteral("pass-random")) drawPasses(p, r, {kRandomSteeringModifierId}, {tr("Random steering")});
    else if (kind_ == QStringLiteral("core-loop")) drawCoreLoop(p, r);
    else if (kind_ == QStringLiteral("improvement-steps")) drawSteps(p, r);
    else if (kind_ == QStringLiteral("butterfly")) drawButterfly(p, r);
    else if (kind_ == QStringLiteral("evaluation-window")) drawEvaluationWindow(p, r);
    else if (kind_ == QStringLiteral("box-diagonal")) drawBoxDiagonal(p, r);
    else if (kind_ == QStringLiteral("precise-finish")) drawPreciseFinish(p, r);
    else if (kind_ == QStringLiteral("pareto")) drawPareto(p, r);
    else if (kind_ == QStringLiteral("strategies")) drawStrategies(p, r);
    else if (kind_ == QStringLiteral("restarts")) drawRestarts(p, r);
    else if (kind_ == QStringLiteral("approximate")) drawApproximate(p, r);
    else if (kind_ == QStringLiteral("tabs-model")) drawTabsModel(p, r);
}

// A click pauses or plays; evaluation-window: drag either end.
void ManualDiagram::mousePressEvent(QMouseEvent *event) {
    if (kind_ != QStringLiteral("evaluation-window")) {
        if (animated()) setPlaying(!playing_);
        else event->ignore();
        return;
    }
    const QRectF plot = windowCurveArea();
    const auto x = [&](double t) { return plot.left() + plot.width() * (t - 3.0) / 5.0; };
    const double px = event->position().x();
    dragging_ = std::abs(px - x(windowFrom_)) <= std::abs(px - x(windowTo_)) ? 1 : 2;
    mouseMoveEvent(event);
}

void ManualDiagram::mouseMoveEvent(QMouseEvent *event) {
    if (dragging_ == 0) return;
    const QRectF plot = windowCurveArea();
    const double t = std::round(std::clamp(3.0 + 5.0 * (event->position().x() - plot.left()) / plot.width(), 3.0, 8.0) * 10.0) / 10.0;
    if (dragging_ == 1) windowFrom_ = std::min(t, windowTo_ - 0.1);
    else windowTo_ = std::max(t, windowFrom_ + 0.1);
    update();
}

void ManualDiagram::mouseReleaseEvent(QMouseEvent *) { dragging_ = 0; }

}  // namespace forevertas::app
