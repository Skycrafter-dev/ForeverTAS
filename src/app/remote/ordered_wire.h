#ifndef FOREVERTAS_REMOTE_ORDERED_WIRE_H
#define FOREVERTAS_REMOTE_ORDERED_WIRE_H

#include "app/remote/remote_codec.h"

#include <QJsonArray>
#include <QString>

#include <cmath>
#include <limits>
#include <stdexcept>

namespace forevertas::app::remote {

// Per-job ordered protocol, used only inside a negotiated family-v2 room
// request. Ordinals and epochs do not go through JSON double arithmetic.
inline std::uint64_t OrderedInteger(const QJsonValue &value) {
    const QString text = value.toString();
    bool okay = false;
    const auto number = text.toULongLong(&okay);
    if (!okay || QString::number(number) != text)
        throw std::runtime_error("remote: malformed ordered integer");
    return number;
}

inline double OrderedNumber(const QJsonValue &value) {
    if (!value.isDouble() || !std::isfinite(value.toDouble()))
        throw std::runtime_error("remote: malformed ordered number");
    return value.toDouble();
}

inline QJsonObject EncodeOrderedSample(const SearchLiveUpdate &sample) {
    if (!sample.orderedReadings)
        throw std::logic_error("ordered device did not capture scoring readings");
    QJsonObject value = EncodeLive(sample);
    value.insert("stateTimeMs", QString::number(sample.bestState.timeMs));
    QJsonArray fields;
    for (const auto &read : *sample.orderedReadings)
        fields.append(QJsonArray{static_cast<double>(read.source), read.value.vector,
                                 read.value.x, read.value.y, read.value.z});
    value.insert("reads", fields);
    return value;
}

inline void CheckOrderedInputs(const QJsonValue &value) {
    using namespace forevervalidator::experimental;
    const auto invalid = [] { return std::runtime_error("remote: malformed ordered inputs"); };
    if (!value.isArray()) throw invalid();
    const auto inputs = value.toArray();
    if (inputs.size() > 200000) throw invalid();
    for (const QJsonValue item : inputs) {
        const auto event = item.toArray();
        if (!item.isArray() || event.size() != 5) throw invalid();
        for (const QJsonValue field : event) {
            const double n = OrderedNumber(field);
            if (n != std::trunc(n) || n < std::numeric_limits<std::int32_t>::min() ||
                n > std::numeric_limits<std::int32_t>::max()) throw invalid();
        }
        if (event.at(1).toInt() < 0 ||
            event.at(1).toInt() > static_cast<int>(PhysicsSandboxInputAction::TMUnlimiterKey2) ||
            event.at(2).toInt() < 0 ||
            event.at(2).toInt() > static_cast<int>(PhysicsSandboxInputValueKind::Analog) ||
            event.at(3).toInt() < 0 ||
            event.at(3).toInt() > static_cast<int>(PhysicsSandboxSwitchState::NonCanonicalActive))
            throw invalid();
    }
}

inline SearchLiveUpdate DecodeOrderedSample(const QJsonValue &value, const SearchRequest &request) {
    using namespace forevervalidator::experimental;
    const QJsonObject data = value.toObject();
    const auto invalid = [] { return std::runtime_error("remote: malformed ordered scoring sample"); };
    if (!value.isObject() || !request.condition || !data.value("inputs").isArray() ||
        !data.value("reads").isArray() || !data.value("description").isString())
        throw invalid();
    const auto source = OrderedNumber(data.value("source"));
    const auto scoreTime = OrderedNumber(data.value("timeMs"));
    OrderedNumber(data.value("score"));
    const auto tick = OrderedInteger(data.value("stateTimeMs"));
    if ((source != static_cast<int>(SearchWinnerSource::Baseline) &&
         source != static_cast<int>(SearchWinnerSource::Mutation)) ||
        scoreTime < 0.0 || scoreTime > request.simulationHorizonMs ||
        tick > request.simulationHorizonMs || tick % 10u != 0u)
        throw invalid();
    const bool mutation = source == static_cast<int>(SearchWinnerSource::Mutation);
    if (mutation != data.contains("iteration")) throw invalid();
    if (mutation && OrderedInteger(data.value("iteration")) == std::numeric_limits<std::uint64_t>::max())
        throw invalid();
    for (const auto key : {"objectives", "metrics"}) {
        const auto array = data.value(key).toArray();
        if (!data.value(key).isArray() || array.size() > 64) throw invalid();
        for (const QJsonValue item : array) OrderedNumber(item);
    }
    CheckOrderedInputs(data.value("inputs"));
    const auto sources = request.condition->LastImprovementReads();
    const auto fields = data.value("reads").toArray();
    if (static_cast<std::size_t>(fields.size()) != sources.size()) throw invalid();
    auto readings = std::make_shared<std::vector<NativeConditionReading>>();
    readings->reserve(sources.size());
    for (qsizetype i = 0; i < fields.size(); ++i) {
        const auto row = fields.at(i).toArray();
        const auto field = sources[static_cast<std::size_t>(i)];
        if (row.size() != 5 || OrderedNumber(row.at(0)) != static_cast<double>(field) ||
            !row.at(1).isBool()) throw invalid();
        // These are the vector sources permitted by the last-improvement
        // language; component selection still reads the full source vector.
        using Field = PhysicsSandboxCudaConditionValue;
        const bool vector = field == Field::Position || field == Field::Velocity ||
                            field == Field::LocalVelocity || field == Field::AngularVelocity ||
                            field == Field::BodyAngularVelocity;
        if (row.at(1).toBool() != vector) throw invalid();
        readings->push_back({field, {OrderedNumber(row.at(2)), OrderedNumber(row.at(3)),
                                     OrderedNumber(row.at(4)), vector}});
    }
    auto sample = DecodeLive(data);
    sample.bestState.timeMs = tick;
    sample.orderedReadings = std::move(readings);
    return sample;
}

inline QJsonObject EncodeOrderedLease(const OrderedCpuAttempt &lease) {
    QJsonObject value{{"id", QString::number(lease.id)}, {"epoch", QString::number(lease.epoch)},
                      {"acceptedAt", lease.acceptedAtSeconds}, {"accepted", EncodeOrderedSample(*lease.accepted)}};
    // (while improvements are collected: an earlier run than the accepted one)
    if (lease.collectedBase) {
        value.insert("base", EncodeEvents(*lease.collectedBase));
        value.insert("baseEpoch", QString::number(lease.baseEpoch));
    }
    return value;
}

inline OrderedCpuAttempt DecodeOrderedLease(const QJsonObject &value, const SearchRequest &request) {
    OrderedCpuAttempt lease{OrderedInteger(value.value("id")), OrderedInteger(value.value("epoch")),
                           std::make_shared<const SearchLiveUpdate>(DecodeOrderedSample(value.value("accepted"), request)),
                           OrderedNumber(value.value("acceptedAt"))};
    if (lease.id == std::numeric_limits<std::uint64_t>::max() || lease.acceptedAtSeconds < 0.0 ||
        (lease.accepted->winningIterationIndex && *lease.accepted->winningIterationIndex >= lease.id) ||
        (lease.epoch == 0u) != (lease.accepted->winnerSource == SearchWinnerSource::Baseline))
        throw std::runtime_error("remote: invalid accepted state in an ordered lease");
    if (value.contains("base")) {
        CheckOrderedInputs(value.value("base"));
        lease.collectedBase = std::make_shared<const std::vector<SandboxInputEvent>>(
                DecodeEvents(value.value("base").toArray()));
        lease.baseEpoch = OrderedInteger(value.value("baseEpoch"));
        if (lease.baseEpoch >= lease.epoch) throw std::runtime_error("remote: invalid base in an ordered lease");
    }
    return lease;
}

} // namespace forevertas::app::remote

#endif
