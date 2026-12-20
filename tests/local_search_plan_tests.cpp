
#include "app/local_search_plan.h"
#include "app/replay_event_reference.h"

#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace forevertas::app;

namespace {
void Check(bool valid, const char *why) { if (!valid) throw std::runtime_error(why); }
constexpr QLatin1String full(
    "Put the race at the checkpoint time, make the input modifications from 0.5s to the checkpoint pick-up time, "
    "and bruteforce for maximum speed, though add y condition to be at least 82. Start the search on optimized cpu. "
    "Notify me with a ping if it gets base+2kph speed, or after 5000 iterations");
constexpr QLatin1String alternate(
    "jump to checkpoint two then limit mutations from zero point five seconds until the checkpoint "
    "and use basic brute force for top speed with world y at least eighty two then launch search using local optimized cpu "
    "and ping me when it reaches baseline plus two kilometres per hour or after five thousand attempts");
void CheckPlan(QStringView phrase, PlanCheckpoint checkpoint) {
    const auto parsed = ParseLocalSearchPlan(phrase);
    if (!parsed.plan) throw std::runtime_error(parsed.problem.toStdString());
    Check(parsed.state == PlanParseState::Complete && parsed.plan->checkpoint == checkpoint &&
          parsed.plan->modificationStartMs == 500 && parsed.plan->minimumWorldY == 82.0 &&
          parsed.plan->improvementKph == 2.0 && parsed.plan->attemptsLimit == 5000, "plan fields changed");
}
}
int main(int argc, char **) {
    try {
        CheckPlan(full.toString(), {});
        CheckPlan(alternate.toString(), {PlanCheckpointKind::Number, 2});
        const auto chronological=alternate.toString().replace("checkpoint two","the second checkpoint");
        CheckPlan(chronological,{PlanCheckpointKind::Ordinal,2});
        const auto early=ClosedLocalSearchPrefix(u"jump to the second checkpoint then limit mutations from");
        Check(early && early->checkpoint==PlanCheckpoint{PlanCheckpointKind::Ordinal,2},
              "a provisional occurrence became a checkpoint number");
        Check(ConfirmLocalSearchSpeech(chronological,chronological) &&
              ConfirmLocalSearchSpeech(chronological,QString(chronological).replace("second checkpoint","second check point")) &&
              !ConfirmLocalSearchSpeech(chronological,alternate.toString()) &&
              !ConfirmLocalSearchSpeech(alternate.toString(),chronological) &&
              !ConfirmLocalSearchSpeech(chronological,QString(chronological).replace("second ","")) &&
              !ConfirmLocalSearchSpeech(chronological,QString(chronological).replace("second","third")) &&
              !ConfirmLocalSearchSpeech(chronological,QString(chronological).replace("second checkpoint","second checkpoint or third checkpoint")) &&
              !ConfirmLocalSearchSpeech(chronological,QString(chronological).replace("second checkpoint","second checkpoint in the other tab")) &&
              !ConfirmLocalSearchSpeech(chronological,QString(chronological).replace("the second checkpoint","somewhere")),
              "independent speech lost the reference mode, explicit ordinal or destination");
        const ReplayEventSnapshot run{{"preview",4,9},120,1000,10,
            {{2,100,false},{9,200,false},{2,300,false},{0,999,true,true}}};
        Check(ResolveLocalPlanCheckpoint(early->checkpoint,run)==200 &&
              ResolveLocalPlanCheckpoint({PlanCheckpointKind::Number,9},run)==200 &&
              !ResolveLocalPlanCheckpoint({PlanCheckpointKind::Number,2},run) &&
              !ResolveLocalPlanCheckpoint({PlanCheckpointKind::Ordinal,4},run) &&
              !ResolveLocalPlanCheckpoint({PlanCheckpointKind::Ordinal,0},run) &&
              !ResolveLocalPlanCheckpoint({PlanCheckpointKind::Only,2},run) &&
              ResolveLocalPlanCheckpoint({PlanCheckpointKind::Next,0},run)==200,
              "search context depends on the displayed label rather than the requested event");
        auto tied=run;
        tied.splits[2].timeMs=200;
        Check(!ResolveLocalPlanCheckpoint(early->checkpoint,tied),"a tied occurrence launched a search");
        Check(!ClosedPlanCheckpointPrefix(u"Put the race at the checkpoint") &&
              !ClosedPlanCheckpointPrefix(u"Put the race at the checkpoint time and do not") &&
              !ClosedPlanCheckpointPrefix(u"Put the race at the checkpoint time and make the input modifications") &&
              ClosedPlanCheckpointPrefix(u"Put the race at the checkpoint time and make the input modifications from") == PlanCheckpoint{} &&
              ClosedPlanCheckpointPrefix(u"jump to next checkpoint then set mutation window from") ==
                      PlanCheckpoint{PlanCheckpointKind::Next,0}, "checkpoint boundary");
        const auto plan = full.toString();
        const auto through = [&](const char *marker) {
            const QLatin1String stop(marker);
            const auto idx = plan.indexOf(stop);
            Check(idx >= 0, "missing prefix test marker");
            return ClosedLocalSearchPrefix(plan.left(idx + stop.size()));
        };
        auto leading = through("modifications from");
        Check(leading && leading->checkpoint == PlanCheckpoint{} && !leading->modificationStartMs &&
              !leading->maximumSpeed && !leading->minimumWorldY && !leading->optimizedCpu, "only checkpoint closed");
        for (auto *cut : {"0.5", "0.5s to", "checkpoint pick-up time", "and bruteforce for max"}) {
            auto prefix = through(cut);
            if (QLatin1String(cut) == "and bruteforce for max")
                Check(prefix && prefix->modificationStartMs == 500 && !prefix->maximumSpeed, "range not goal closed");
            else
                Check(prefix && !prefix->modificationStartMs, "truncated time range previewed");
        }
        auto range = through("and bruteforce");
        Check(range && range->modificationStartMs == 500 && !range->maximumSpeed && !range->minimumWorldY,
              "closed pass ranges not available while speaking");
        auto speedPrefix = through("add y");
        Check(speedPrefix && speedPrefix->modificationStartMs == 500 &&
              speedPrefix->maximumSpeed && !speedPrefix->minimumWorldY, "speed did not close at next clause");
        for (auto *cut : {"at least 82", "82. Start", "82. Start the"}) {
            auto prefix = through(cut);
            Check(prefix && prefix->maximumSpeed && !prefix->minimumWorldY, "unclosed Y previewed");
        }
        auto yPrefix = through("82. Start the search");
        Check(yPrefix && yPrefix->minimumWorldY == 82. && !yPrefix->optimizedCpu, "closed Y or pending CPU incorrect");
        auto device = through("Notify me");
        Check(device && device->minimumWorldY == 82. && device->optimizedCpu,
              "closed explicit CPU not recognized");
        Check(!ClosedLocalSearchPrefix(plan + " no cancel") &&
              !ClosedLocalSearchPrefix(QString(plan).replace("optimized cpu", "optimized g p u")) &&
              !ClosedLocalSearchPrefix(QString(plan).replace("at least 82", "at most 82")) &&
              !ClosedLocalSearchPrefix(QString(plan).replace("5000", "5000 and after 2 iterations")),
              "unsupported or retracted tail still presents provisional settings");
        const auto malformedY = ClosedLocalSearchPrefix(QString(plan).replace("at least 82", "at least eighty two or eighty"));
        Check(malformedY && !malformedY->minimumWorldY && !malformedY->optimizedCpu,
              "an ambiguous Y expression staged a later device");
        auto otherNumber = ClosedLocalSearchPrefix(QString(plan).replace("0.5s", ".6s"));
        auto otherY = ClosedLocalSearchPrefix(QString(plan).replace("at least 82", "at least eighty two point five"));
        Check(otherNumber && otherNumber->modificationStartMs == 600 &&
              otherY && otherY->minimumWorldY == 82.5 && *otherNumber != *device && *otherY != *device,
              "a revised numeric field did not invalidate its predecessor");
        const auto anotherSplit = ClosedLocalSearchPrefix(QString(plan).replace("checkpoint pick-up time", "checkpoint 2"));
        Check(anotherSplit && !anotherSplit->modificationStartMs, "ambiguous second split was staged");
        Check(ParseLocalSearchPlan(u"go to checkpoint two").state == PlanParseState::Other, "simple route was captured");
        for (const auto &bad : {" don't run it", " then delete those files", " or after 100 attempts",
                                " unless another worker is running", " stop first"})
            Check(!ParseLocalSearchPlan(full.toString() + QString::fromLatin1(bad)).plan, "unsafe tail accepted");
        for (const auto &fraction : {QStringLiteral(".5s"), QStringLiteral("point five seconds")}) {
            const auto time = ParseLocalSearchPlan(full.toString().replace("0.5s", fraction));
            Check(time.plan && time.plan->modificationStartMs == 500, "leading fraction changed the time");
        }
        CheckPlan(full.toString().replace("5000", "5,000"), {});
        for (const auto &ambiguous : {full.toString().replace("0.5s", "0,005s"),
                                    full.toString().replace("base+2kph", "base+0,002kph"),
                                    full.toString().replace("at least 82", "at least 0,082"),
                                    full.toString().replace("5000", "0,005"),
                                    full.toString().replace("5000", "5,00")})
            Check(!ParseLocalSearchPlan(ambiguous).plan, "ambiguous decimal comma silently changed scale");
        const auto fractionalGain = ParseLocalSearchPlan(full.toString().replace("base+2kph", "base+.2kph"));
        Check(fractionalGain.plan && fractionalGain.plan->improvementKph == 0.2, "leading fraction changed the speed threshold");
        const auto negativeY = ParseLocalSearchPlan(full.toString().replace("at least 82", "at least -.5"));
        Check(negativeY.plan && negativeY.plan->minimumWorldY == -0.5, "leading fraction changed signed world Y");
        Check(!ParseLocalSearchPlan(full.toString().replace("5000", ".5")).plan,
              "fractional attempt count became a positive integer");
        Check(!ParseLocalSearchPlan(full.toString().replace("0.5s","0.503 s")).plan, "unaligned input time");
        Check(!ParseLocalSearchPlan(full.toString().replace("5000","-5000")).plan, "negative attempt limit");
        Check(!ParseLocalSearchPlan(full.toString().replace("optimized cpu","cuda")).plan, "unexpected device");
        Check(!ParseLocalSearchPlan(full.toString().replace("bruteforce","tree search")).plan, "unexpected strategy");
        Check(!ParseLocalSearchPlan(full.toString().replace("greater than", "unknown").replace("at least 82","42 or 82")).plan,
              "unknown predicate");
        Check(!ParseLocalSearchPlan(full.toString().replace("or after", "and after")).plan, "changed OR to AND");
        for (const auto &bad : {"five hundred and milliseconds", "one hundred and seconds"})
            Check(!ParseLocalSearchPlan(full.toString().replace("0.5s", QString::fromLatin1(bad))).plan, "stray numeric conjunction accepted");
        Check(!ParseLocalSearchPlan(full.toString().replace("5000", "five thousand and")).plan,
              "stray numeric conjunction in attempts");
        const auto seam = ParseLocalSearchPlan(full.toString().replace("82. Start", "one hundred and start"));
        Check(seam.plan && seam.plan->minimumWorldY == 100.0, "valid conjunction at clause seam rejected");
        const auto upperY = ParseLocalSearchPlan(full.toString().replace("at least 82", "at most 82"));
        Check(!upperY.plan && upperY.problem.contains("world Y minimum"),
              "wrong correction for an unsupported Y comparator");
        Check(ConfirmLocalSearchSpeech(full.toString(), full.toString()), "independent CPU did not confirm");
        Check(ConfirmLocalSearchSpeech(full.toString(), full.toString().replace("optimized cpu", "optimized cp you")),
              "acoustic CPU abbreviation did not confirm");
        for (const auto &different : {"optimized g p u", "reference cpu", "remote", "optimized something"})
            Check(!ConfirmLocalSearchSpeech(full.toString(), full.toString().replace("optimized cpu", QString::fromLatin1(different))),
                  "unsupported acquisition mistaken for optimized CPU");
        Check(!ConfirmLocalSearchSpeech(full.toString(), full.toString().replace("5000", "500")) &&
              !ConfirmLocalSearchSpeech(full.toString(), full.toString().replace("at least", "less than")) &&
              !ConfirmLocalSearchSpeech(full.toString(), full.toString() + " no cancel"), "conflicting independent speech accepted");
        Check(ConfirmLocalSearchSpeech(full.toString(), full.toString().replace("optimized cpu", "optimize cp you")) &&
              !ConfirmLocalSearchSpeech(full.toString(), full.toString().replace("optimized cpu", "optimize gp you")),
              "inflected Optimized speech confused the CPU and GPU witness");
        Check(!ConfirmLocalSearchSpeech(full.toString(),
              full.toString().replace("optimized cpu", "optimize cp you") + " and export the settings"),
              "unknown follow-on export accepted by the independent witness");
        const auto britishCpu = full.toString().replace("optimized cpu", "optimised c p u");
        Check(ConfirmLocalSearchSpeech(full.toString(), britishCpu) &&
              !ConfirmLocalSearchSpeech(full.toString(), QString(britishCpu).replace("5000", "500")),
              "British CPU witness skipped numeric agreement");
        const auto freeCpu = full.toString().replace("optimized cpu", "optimized cp you");
        Check(!ConfirmLocalSearchSpeech(full.toString(), QString(freeCpu).replace("5000", "500")) &&
              !ConfirmLocalSearchSpeech(full.toString(), QString(freeCpu).replace("0.5s", "5s")) &&
              !ConfirmLocalSearchSpeech(full.toString(), QString(freeCpu).replace("at least 82", "at least 80")) &&
              !ConfirmLocalSearchSpeech(full.toString(), QString(freeCpu).replace("2kph", "20kph")),
              "CPU homophone prevented comparing a conflicting number");
        Check(!ConfirmLocalSearchSpeech(full.toString(), QString(freeCpu).replace("or after", "and after")) &&
              !ConfirmLocalSearchSpeech(full.toString(), QString(freeCpu).replace("2kph", "2 meters per second")) &&
              !ConfirmLocalSearchSpeech(full.toString(), QString(freeCpu).replace("at least 82", "at least minus eighty two")) &&
              !ConfirmLocalSearchSpeech(full.toString(), freeCpu + " hold on"), "clear independent contradiction skipped");
        const auto cleanPrimary = QStringLiteral(
            "put the race at the checkpoint time make the input modifications from zero point five seconds to the checkpoint "
            "pick up time and brute force for maximum speed though add why condition to be at least eighty two "
            "start the search on optimized c p u notify me with a ping if it gets base plus two kilometers per hour or after sixty iterations");
        const auto noisy60 = QStringLiteral(
            "put the race at the checkpoint time make the input modifications from zero point five seconds to the checkpoint "
            "pick up time and brute force for maximum speed though add why condition to be at least eighty to "
            "start the search on optimized cp you notify me with a ping if it gets base plus two kilometers per hour or after sixty it or asians");
        // Two independent transcripts of the actual known Kokoro positives.
        const auto primary5000 = QString(cleanPrimary).replace("sixty iterations", "five thousand iterations");
        const auto noisy5000 = QString(noisy60).replace("why condition", "why conditioned")
                                              .replace("or after sixty it or asians", "or aft or five thousand or asians");
        Check(ConfirmLocalSearchSpeech(cleanPrimary, noisy60) && ConfirmLocalSearchSpeech(primary5000, noisy5000),
              "a noisy witness was treated as a different number");
        for (const auto &contradiction : {
                QString(noisy60).replace("eighty to start", "eighty one start"),
                QString(noisy60).replace("zero point five seconds", "five seconds"),
                QString(noisy60).replace("zero point five seconds", "fifty one milliseconds"),
                QString(noisy60).replace("base plus two kilometers", "base plus twenty kilometers"),
                QString(noisy60).replace("or after sixty it or asians", "five hundred iterations whichever first"),
                QString(noisy60).replace("or after sixty it or asians", "or after five hundred it or asians"),
                QString(noisy60).replace("at the checkpoint time", "at the next checkpoint time"),
                QString(noisy60) + " abort",
                QString(noisy60) + " i meant fifty",
                QString(noisy60) + " forget it"}) {
            Check(!ConfirmLocalSearchSpeech(cleanPrimary, contradiction),
                  "an explicitly contradictory slot was ignored when other words were unclear");
        }
        Check(ConfirmLocalSearchSpeech(cleanPrimary, QString(noisy60).replace("two kilometers per hour or",
                                                    "two kilometers per hour speed or")) &&
              ConfirmLocalSearchSpeech(cleanPrimary, QString(noisy60).replace("sixty it or asians", "sixty attempts whichever first")),
              "clear witness clauses stopped accepting matching values");
        Check(!ClosedLocalSearchPrefix(plan + " abort") && !ClosedLocalSearchPrefix(plan + " never mind") &&
              !ClosedPlanCheckpointPrefix(plan + " i meant the next one"),
              "an explicit repair did not revoke a provisional search plan");
        LocalSearchWatch speed(100, 2, 5000);
        const double threshold = 100.0 + 2.0/3.6;
        Check(speed.observe(20, std::nextafter(threshold, 0.)) == LocalSearchPing::None &&
              speed.observe(21, threshold) == LocalSearchPing::Faster &&
              speed.observe(5000, 115) == LocalSearchPing::None, "speed threshold fired at wrong observation");
        LocalSearchWatch attempts(100, 2, 5000);
        Check(attempts.observe(4999, 100.) == LocalSearchPing::None &&
              attempts.observe(5000, std::nullopt) == LocalSearchPing::Attempts &&
              attempts.observe(5001, 200.) == LocalSearchPing::None, "iteration threshold not one-shot");
        std::cout << "Local composed search: grammar, checkpoint boundaries and both one-shot ping thresholds passed.\n";
        if (argc > 1) {
            using Clock = std::chrono::steady_clock;
            auto begin = Clock::now();
            std::uint64_t matched=0;
            const auto one = full.toString(), two=alternate.toString();
            for (int i=0; i<20000; ++i) matched += ParseLocalSearchPlan(i%2 ? one : two).plan.has_value();
            auto us=std::chrono::duration<double,std::micro>(Clock::now()-begin).count();
            Check(matched==20000, "benchmark parse drift");
            std::cout << "20,000 warm plan parses in " << us/1000 << " ms, mean " << us/20000 << " us.\n";
        }
    } catch (const std::exception &e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
