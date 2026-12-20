#pragma once

// Lossless JSON for what today's grammar produces (a catalog intent, a composed search plan, a
// program step), used as the arguments of `voice.*` program steps (voice module interface 1).
// Every field is always written, so two values are equal exactly when their JSON is equal;
// decoding refuses anything missing, of the wrong type or out of range.

#include "app/local_intent.h"
#include "app/local_pass_window.h"
#include "app/local_program.h"
#include "app/local_search_plan.h"

#include <QJsonObject>
#include <QString>

#include <optional>

namespace forevertas::app {

std::optional<LocalAction> LocalActionFromId(const QString &id);

QJsonObject EncodeLocalIntent(const LocalIntent &intent);
std::optional<LocalIntent> DecodeLocalIntent(const QJsonObject &json, QString *error);

QJsonObject EncodeLocalSearchPlan(const LocalSearchPlan &plan);
std::optional<LocalSearchPlan> DecodeLocalSearchPlan(const QJsonObject &json, QString *error);

QJsonObject EncodeLocalSearchPrefix(const LocalSearchPrefix &prefix);
std::optional<LocalSearchPrefix> DecodeLocalSearchPrefix(const QJsonObject &json, QString *error);

// A program step as a module step: {"capability", "args"}. Commands are "<action id>" with
// EncodeLocalIntent args; setup steps are "setup.box_target" (no args), "setup.box_place",
// "setup.box_size" (height_m only when there is one), "setup.input_window" (from_ms/to_ms: the
// step's seconds rounded to ms exactly as the program runner rounds them) and "setup.condition",
// with the step's own fields: what the program runner reads.
QJsonObject EncodeLocalProgramStep(const LocalProgramStep &step);
std::optional<LocalProgramStep> DecodeLocalProgramStep(const QJsonObject &step, QString *error);
// The capability of a catalog action (its id, e.g. "viewer.seek") and back.
QString VoiceCapabilityName(LocalAction action);
std::optional<LocalAction> VoiceCapabilityAction(const QString &capability);
// Registers this codec as the answer check's decoder of "local_voice_codec/1" arguments
// (catalog actions and search.apply_plan): every program that checks answers calls it once.
void RegisterLocalVoiceCodec();

}  // namespace forevertas::app
