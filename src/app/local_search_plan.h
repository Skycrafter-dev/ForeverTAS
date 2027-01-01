
#ifndef FOREVERTAS_APP_LOCAL_SEARCH_PLAN_H
#define FOREVERTAS_APP_LOCAL_SEARCH_PLAN_H

#include <QString>
#include <QStringView>
#include <QStringList>
#include <cstdint>
#include <optional>

namespace forevertas::app {

// The language adapter produces these fields, never a method name or a script.
struct ReplayEventSnapshot;
enum class PlanCheckpointKind { Only, Next, Number, Ordinal };
struct PlanCheckpoint {
    PlanCheckpointKind kind = PlanCheckpointKind::Only;
    int number = 0;
    bool operator==(const PlanCheckpoint &other) const { return kind == other.kind && number == other.number; }
    bool operator!=(const PlanCheckpoint &other) const { return !(*this == other); }
};

// Both the provisional view and the final search must bind the same
// reference against the complete selected run, including repeated numbers.
std::optional<qint64> ResolveLocalPlanCheckpoint(const PlanCheckpoint &checkpoint,
                                                const ReplayEventSnapshot &run);

struct LocalSearchPlan {
    PlanCheckpoint checkpoint;
    int modificationStartMs = 0;
    std::optional<double> minimumWorldY;
    double improvementKph = 0;
    std::uint64_t attemptsLimit = 0;
    // The intent is always total speed, Basic, and exact Optimized CPU.
    // The versioned capability sets this bit natively, never wire args.
    bool keepBasicStrategy = false;

};

enum class PlanParseState { Other, Incomplete, Invalid, Complete };
struct PlanParseResult {
    PlanParseState state = PlanParseState::Other;
    std::optional<LocalSearchPlan> plan;
    QString problem;
};

PlanParseResult ParseLocalSearchPlan(QStringView text);
// The unrestricted transcript must independently name the same safe engine.
bool ConfirmLocalSearchSpeech(QStringView curved, QStringView independent);
// Interim facts are only for a reversible display. Lookahead belongs to
// the following clause; a word cutoff can never close a number or range.
struct LocalSearchPrefix {
    PlanCheckpoint checkpoint;
    std::optional<int> modificationStartMs;
    bool maximumSpeed = false;
    std::optional<double> minimumWorldY;
    bool optimizedCpu = false;
    bool operator==(const LocalSearchPrefix &other) const {
        return checkpoint == other.checkpoint && modificationStartMs == other.modificationStartMs &&
               maximumSpeed == other.maximumSpeed && minimumWorldY == other.minimumWorldY &&
               optimizedCpu == other.optimizedCpu;
    }
    bool operator!=(const LocalSearchPrefix &other) const { return !(*this == other); }
};
std::optional<LocalSearchPrefix> ClosedLocalSearchPrefix(QStringView text);

QStringList LocalSearchVoiceFragments();
// An early view move is eligible only after words from the next recognized
// clause establish that the checkpoint reference is closed. No mutation.
std::optional<PlanCheckpoint> ClosedPlanCheckpointPrefix(QStringView text);

enum class LocalSearchPing { None, Faster, Attempts };
class LocalSearchWatch {
public:
    explicit LocalSearchWatch(double baseMps, double improvementKph, std::uint64_t attemptLimit);
    LocalSearchPing observe(std::uint64_t completedAttempts, std::optional<double> candidateMps);
    double baseMps() const { return baseMps_; }
    double requiredMps() const { return requiredMps_; }
private:
    double baseMps_, requiredMps_;
    std::uint64_t attempts_;
    bool fired_ = false;
};

}  // namespace forevertas::app
#endif
