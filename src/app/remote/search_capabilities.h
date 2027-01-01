#ifndef FOREVERTAS_SEARCH_CAPABILITIES_H
#define FOREVERTAS_SEARCH_CAPABILITIES_H

#include "app/remote/remote_codec.h"
#include "evaluators/scripted_target_evaluator.h"
#include "forevertas_compute_abi.h"
#include "searches/release_search_features.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QStringList>


namespace forevertas::app::remote {

inline constexpr int kSearchProtocol = 2;

inline QString SearchProtocolAbi() {
    return QCoreApplication::applicationVersion() + QLatin1Char(':') + QString::fromLatin1(kComputeAbi);
}

inline QJsonObject SearchCapabilities() {
    using namespace release_search;
    QJsonArray features{"bodyAngularVelocityV1", "conditionWindowState", "attemptWindowOrdinalV1", "attemptWindowClockV1",
                        "turnedBoxesV1", "pitchAndLapsV2"};
    if constexpr (kLastImprovementCar) features.append("lastImprovementCar");
    if constexpr (kCarTriggerDistance) features.append("carTriggerDistance");
    if constexpr (kStuntExpressions) features.append("stuntsExpressions");
    if constexpr (kTemporalTickPredicates) features.append("temporalTickPredicatesV1");
    return {{"protocol", kSearchProtocol}, {"abi", SearchProtocolAbi()}, {"features", features}};
}

inline QJsonObject SearchRequirements(const SearchRequest &r) {
    QJsonArray list;
    if (r.condition && r.condition->UsesLastImprovementState()) list.append("lastImprovementCar");
    if (r.condition && r.condition->WindowsUseAttemptContext())
        list.append(AttemptWindowNeedsClock(r) ? "attemptWindowClockV1" : "attemptWindowOrdinalV1");
    if (r.condition && r.condition->cuda.windowsMetBefore != 0u) list.append("conditionWindowState");
    if ((r.condition && r.condition->UsesCarTriggerDistance()) ||
        (r.evaluationTarget.id == kScriptedTargetEvaluationId &&
         ScriptedTargetUsesCarTriggerDistance(r.evaluationTarget.settings, kSearchTickDurationMs)))
        list.append("carTriggerDistance");
    if (RequestUsesStuntPoints(r)) list.append("stuntsExpressions");
    if (RequestUsesBodyAngularVelocity(r)) list.append("bodyAngularVelocityV1");
    // (entry_time and entry_speed came with first(), in the same version)
    if (RequestTemporalPredicateCount(r) != 0u ||
        (r.evaluationTarget.id == kScriptedTargetEvaluationId &&
         ScriptedTargetUsesTriggerZones(r.evaluationTarget.settings, kSearchTickDurationMs, true)))
        list.append("temporalTickPredicatesV1");
    if (RequestUsesTurnedBox(r)) list.append("turnedBoxesV1");
    if (RequestUsesPitchAndLapsOf052(r)) list.append("pitchAndLapsV2");
    if (list.isEmpty()) return {};
    return {{"protocol", kSearchProtocol}, {"abi", SearchProtocolAbi()}, {"features", list}};
}

inline QStringList MissingSearchCapabilities(const QJsonObject &offer, const QJsonObject &need) {
    QStringList missing;
    const auto offered = offer.value("features").toArray();
    const bool matchingBuild = offer.value("protocol") == need.value("protocol") &&
                               offer.value("abi") == need.value("abi");
    for (const QJsonValue required : need.value("features").toArray()) {
        if (!matchingBuild || !offered.contains(required)) missing << required.toString();
    }
    return missing;
}

} // namespace forevertas::app::remote

#endif
