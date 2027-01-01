#include "conditions/condition_program.h"
#include "ascii_case.h"
#include "searches/release_search_features.h"
#include "conditions/condition_catalog.h"
#include "evaluators/distance_target_evaluator.h"
#include "evaluators/box_axes.h"

#include <type_traits>
#include <new>
#include <forevervalidator/experimental/search_angle.h>
#include <forevervalidator/experimental/body_angular_velocity.h>
#include <forevervalidator/experimental/ellipsoid_distance.h>
#include <forevervalidator/experimental/trigger_zone.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace forevertas {

std::string_view StripScriptComment(std::string_view line) {
    bool quoted = false;
    bool escaped = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (escaped) { escaped = false; continue; }
        if (quoted && c == '\\') { escaped = true; continue; }
        if (c == '"') { quoted = !quoted; continue; }
        if (!quoted && (c == '#' || (c == '/' && i + 1 < line.size() && line[i + 1] == '/')))
            return line.substr(0, i);
    }
    return line;
}

std::string BlankBlockComments(std::string_view source) {
    std::string out(source);
    bool quoted = false;
    bool escaped = false;
    bool lineComment = false;
    bool blockComment = false;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const char c = out[i];
        if (c == '\n') {
            lineComment = false;
            quoted = false;
            continue;
        }
        if (blockComment) {
            if (c == '*' && i + 1 < out.size() && out[i + 1] == '/') {
                blockComment = false;
                out[i + 1] = ' ';
            }
            out[i] = ' ';
            if (!blockComment) ++i;
            continue;
        }
        if (lineComment) continue;
        if (escaped) { escaped = false; continue; }
        if (quoted && c == '\\') { escaped = true; continue; }
        if (c == '"') { quoted = !quoted; continue; }
        if (quoted) continue;
        if (c == '#' || (c == '/' && i + 1 < out.size() && out[i + 1] == '/')) {
            lineComment = true;
        } else if (c == '/' && i + 1 < out.size() && out[i + 1] == '*') {
            blockComment = true;
            out[i] = ' ';
            out[++i] = ' ';
        }
    }
    return out;
}

namespace {

using namespace forevervalidator::experimental;

constexpr std::size_t kMaximumSourceBytes = 16384u;
// What a script's let lines may add when they are read as their values.
constexpr std::size_t kMaximumExpandedBytes = 1u << 20;
constexpr std::size_t kMaximumNesting = 64u;
// a shape's distance takes about 90 per corner
constexpr std::size_t kMaximumInstructions = 2048u;

struct ParseDepth {
    explicit ParseDepth(std::size_t &value) : depth(value) { ++depth; }
    ~ParseDepth() { --depth; }
    std::size_t &depth;
};

struct Value {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    bool vector = false;
};

std::string Lower(std::string_view value) { return AsciiLower(value); }

// A trigger's name as the conditions match it: no case, no spaces.
std::string TriggerKey(std::string_view name) {
    std::string key;
    for (const char c : name) {
        if (!std::isspace(static_cast<unsigned char>(c))) key.push_back(AsciiToLower(c));
    }
    return key;
}

using Corner = std::pair<double, double>;

double Turn(const Corner &a, const Corner &b, const Corner &c) {
    return (b.first - a.first) * (c.second - a.second) - (b.second - a.second) * (c.first - a.first);
}

// The corners counterclockwise (a shape may be drawn either way).
std::vector<Corner> Counterclockwise(std::vector<Corner> polygon) {
    double area = 0.0;
    for (std::size_t i = 0, j = polygon.size() - 1u; i < polygon.size(); j = i++)
        area += polygon[j].first * polygon[i].second - polygon[i].first * polygon[j].second;
    if (area < 0.0) std::reverse(polygon.begin(), polygon.end());
    return polygon;
}

bool Convex(const std::vector<Corner> &polygon) {
    for (std::size_t i = 0; i < polygon.size(); ++i) {
        if (Turn(polygon[i], polygon[(i + 1u) % polygon.size()], polygon[(i + 2u) % polygon.size()]) < 0.0) return false;
    }
    return true;
}

// A simple counterclockwise polygon cut into triangles (ear clipping), each
// counterclockwise.
std::vector<std::array<Corner, 3>> Triangles(const std::vector<Corner> &polygon) {
    std::vector<std::size_t> left(polygon.size());
    for (std::size_t i = 0; i < left.size(); ++i) left[i] = i;
    std::vector<std::array<Corner, 3>> result;
    while (left.size() > 3u) {
        bool cut = false;
        for (std::size_t i = 0; i < left.size() && !cut; ++i) {
            const Corner &a = polygon[left[(i + left.size() - 1u) % left.size()]];
            const Corner &b = polygon[left[i]];
            const Corner &c = polygon[left[(i + 1u) % left.size()]];
            if (Turn(a, b, c) <= 0.0) continue;
            const bool empty = std::none_of(left.begin(), left.end(), [&](std::size_t k) {
                const Corner &p = polygon[k];
                if (&p == &a || &p == &b || &p == &c) return false;
                return Turn(a, b, p) >= 0.0 && Turn(b, c, p) >= 0.0 && Turn(c, a, p) >= 0.0;
            });
            if (!empty) continue;
            result.push_back({a, b, c});
            left.erase(left.begin() + static_cast<std::ptrdiff_t>(i));
            cut = true;
        }
        if (!cut) break;  // not simple: what is left stays one piece
    }
    if (left.size() >= 3u) result.push_back({polygon[left[0]], polygon[left[1]], polygon[left[2]]});
    return result;
}

// The same polygon as few convex pieces, each counterclockwise: its triangles,
// joined along a shared side while the result stays convex.
std::vector<std::vector<Corner>> ConvexPieces(const std::vector<Corner> &polygon) {
    if (Convex(polygon)) return {polygon};
    std::vector<std::vector<Corner>> pieces;
    for (const std::array<Corner, 3> &triangle : Triangles(polygon))
        pieces.push_back({triangle[0], triangle[1], triangle[2]});
    const auto join = [](const std::vector<Corner> &a, const std::vector<Corner> &b) -> std::vector<Corner> {
        for (std::size_t i = 0u; i < a.size(); ++i) {
            for (std::size_t j = 0u; j < b.size(); ++j) {
                // a's side i to i + 1 is b's side j to j + 1 the other way
                if (a[i] != b[(j + 1u) % b.size()] || a[(i + 1u) % a.size()] != b[j]) continue;
                std::vector<Corner> joined;
                for (std::size_t k = 1u; k <= a.size(); ++k) joined.push_back(a[(i + k) % a.size()]);
                for (std::size_t k = 2u; k < b.size(); ++k) joined.push_back(b[(j + k) % b.size()]);
                return Convex(joined) ? joined : std::vector<Corner>{};
            }
        }
        return {};
    };
    for (std::size_t i = 0u; i < pieces.size(); ++i) {
        for (std::size_t j = i + 1u; j < pieces.size();) {
            std::vector<Corner> joined = join(pieces[i], pieces[j]);
            if (joined.empty()) {
                ++j;
                continue;
            }
            pieces[i] = std::move(joined);
            pieces.erase(pieces.begin() + static_cast<std::ptrdiff_t>(j));
            j = i + 1u;  // (a piece passed over may fit now)
        }
    }
    return pieces;
}

// Host-only opcodes, deliberately outside the compute module's bytecode
// range. Never reinterpret these as an ordinary source on a device/peer.
using ConditionOpcode = PhysicsSandboxCudaConditionOpcode;
namespace trigger_zone = forevervalidator::experimental::trigger_zone;
constexpr auto kLastImprovementScalar = static_cast<ConditionOpcode>(0xfffffff0u);
constexpr auto kLastImprovementVector = static_cast<ConditionOpcode>(0xfffffff1u);
constexpr auto kLastImprovementRule = static_cast<ConditionOpcode>(0xfffffff2u);
constexpr auto kStuntPoints = ConditionOpcode::StuntPoints;
constexpr auto kCarTriggerDistance = ConditionOpcode::CarTriggerDistance;

constexpr std::uint32_t kTemporalPhysicsTickMs = 10u;
using ConditionInstruction = PhysicsSandboxCudaConditionInstruction;

bool TemporalOperand(double value, double minimum, double maximum) {
    return value >= minimum && value <= maximum && std::floor(value) == value;
}

constexpr bool IsTemporalScalar(ConditionOpcode op) {
    return op == ConditionOpcode::TickAgo || op == ConditionOpcode::SumTicks || op == ConditionOpcode::MaxTicks;
}

constexpr bool IsTemporal(ConditionOpcode op) {
    return op == ConditionOpcode::TicksAtLeast || op == ConditionOpcode::FirstTick || IsTemporalScalar(op);
}

// What only a Custom target's lines can use: first(), and a box or shape of
// the map (experimental/trigger_zone.h).
constexpr bool IsTriggerZone(ConditionOpcode op) {
    return op == ConditionOpcode::TriggerEntryTime || op == ConditionOpcode::TriggerEntrySpeed ||
           op == ConditionOpcode::TriggerDistance;
}

// The places of a program's reads in the history: answers and values apart, in
// the order the reads are written, so an outer one comes before those in it.
struct TemporalSlots {
    std::uint32_t count = 0u;
    std::uint32_t scalar = 0u;
    void Skip(ConditionOpcode op) {
        count += op == ConditionOpcode::TicksAtLeast || op == ConditionOpcode::FirstTick;
        scalar += IsTemporalScalar(op);
    }
    void SkipBack(ConditionOpcode op) {
        count -= op == ConditionOpcode::TicksAtLeast || op == ConditionOpcode::FirstTick;
        scalar -= IsTemporalScalar(op);
    }
};

bool ValidTemporalOperands(const ConditionInstruction &i, std::size_t remaining) {
    if (!TemporalOperand(i.y, 1, kMaximumTemporalTicks) ||
        !TemporalOperand(i.z, 1, static_cast<double>(remaining))) return false;
    if (i.opcode == ConditionOpcode::TickAgo)
        return TemporalOperand(i.x, 0, kMaximumTemporalTicks - 1) && i.y == i.x + 1;
    if (i.opcode == ConditionOpcode::FirstTick) return i.x == 1 && i.y == 1;
    return TemporalOperand(i.x, 1, i.y) && (i.opcode == ConditionOpcode::TicksAtLeast || i.y == i.x);
}

bool ValidTemporalBodyInstruction(const ConditionInstruction &i) {
    using Source = PhysicsSandboxCudaConditionValue;
    if (i.opcode == kLastImprovementRule ||
        i.opcode == kLastImprovementScalar || i.opcode == kLastImprovementVector) return false;
    if (i.opcode == ConditionOpcode::Previous || i.opcode == ConditionOpcode::Scalar ||
        i.opcode == ConditionOpcode::Vector) {
        return i.value != Source::Iterations && i.value != Source::LastImprovementTime &&
               i.value != Source::LastRestartTime && i.value != Source::CurrentTime;
    }
    return true;
}

bool IsCarTriggerDistance(const PhysicsSandboxCudaConditionInstruction &instruction) {
    return instruction.opcode == kCarTriggerDistance;
}

void CheckCarTriggerDistances(
        const std::vector<PhysicsSandboxCudaConditionInstruction> &instructions,
        const CarTriggerDistances *geometry) {
    for (const auto &instruction : instructions) {
        if (!IsCarTriggerDistance(instruction)) continue;
        const int slot = static_cast<int>(instruction.x);
        if (geometry != nullptr && geometry->Has(slot)) continue;
        const auto target = slot == CarTriggerDistances::kFinish ? std::string("finish")
                : slot == CarTriggerDistances::kAnyCheckpoint ? std::string("checkpoint")
                : "checkpoint(" + std::to_string(slot) + ")";
        throw std::invalid_argument("No collision geometry for distance(car, " + target + ") on this map.");
    }
}

bool IsLastImprovementSource(ConditionOpcode op) {
    return op == kLastImprovementScalar || op == kLastImprovementVector;
}

bool HasLastImprovementSource(const std::vector<PhysicsSandboxCudaConditionInstruction> &instructions) {
    return std::any_of(instructions.begin(), instructions.end(), [](const auto &instruction) {
        return IsLastImprovementSource(instruction.opcode);
    });
}

class Parser {
public:
    // `telemetry`: the telemetry's values of its own names (camera.x...);
    // without it, those names are refused (conditions, custom targets).
    // `customTarget`: a Custom target's line, with the functions of its own.
    Parser(std::string_view source,
           const ConditionVariables &variables,
           std::vector<PhysicsSandboxCudaConditionInstruction> *output,
           const ConditionVariables *telemetry = nullptr,
           const ConditionTriggers *triggers = nullptr,
           bool allowLastImprovement = false,
           bool customTarget = false)
        : source_(source), variables_(variables), output_(output), telemetry_(telemetry),
          triggers_(triggers), allowLastImprovement_(allowLastImprovement), customTarget_(customTarget) {}

    bool ParseComparison(std::string *error) {
        if (!ParseOr(error)) return false;
        SkipSpaces();
        return position_ == source_.size() ||
                Fail(error, "unexpected text after condition");
    }

    bool ParseExpression(std::string *error) {
        SkipSpaces();
        if (!ParseScalar(error)) return false;
        SkipSpaces();
        return position_ == source_.size() ||
                Fail(error, "unexpected text after expression");
    }

private:
    bool ParseOr(std::string *error) {
        if (!ParseAnd(error)) return false;
        while (true) {
            SkipSpaces();
            if (!Consume("||") && !ConsumeKeyword("or")) return true;
            if (!ParseAnd(error)) return false;
            Emit(PhysicsSandboxCudaConditionOpcode::LogicalOr);
        }
    }

    bool ParseAnd(std::string *error) {
        if (!ParseBooleanAtom(error)) return false;
        while (true) {
            SkipSpaces();
            if (!Consume("&&") && !ConsumeKeyword("and")) return true;
            if (!ParseBooleanAtom(error)) return false;
            Emit(PhysicsSandboxCudaConditionOpcode::LogicalAnd);
        }
    }

    bool ParseBooleanAtom(std::string *error) {
        ParseDepth nesting(depth_);
        if (depth_ > kMaximumNesting) return Fail(error, "expression nesting exceeds 64 levels");
        SkipSpaces();
        const std::size_t start = position_;
        const std::size_t instructionCount = output_->size();
        std::string comparisonError;
        // Position/segment predicates over the map's named triggers.
        std::string word;
        if (ParseIdentifier(&word)) {
            const std::string predicate = Lower(word);
            if (predicate == "inside" || predicate == "outside" || predicate == "avoids") {
                SkipSpaces();
                if (Consume("(")) {
                    const ConditionTrigger *trigger = nullptr;
                    if (!ParseTriggerName(&trigger, true, error, predicate != "inside")) return false;
                    SkipSpaces();
                    if (!Consume(")")) return Fail(error, "expected ')' after the trigger's name");
                    return predicate == "inside" ? EmitInside(*trigger, error)
                                                 : EmitUntouched(*trigger, predicate == "avoids", error);
                }
            }
        }
        position_ = start;
        // A leading parenthesis may group arithmetic or boolean expressions.
        // Try a scalar comparison first, rolling back both cursor and bytecode.
        if (ParseRelation(&comparisonError)) return true;
        position_ = start;
        output_->resize(instructionCount);
        if (!Consume("(")) { *error = std::move(comparisonError); return false; }
        if (!ParseOr(error)) return false;
        SkipSpaces();
        return Consume(")") || Fail(error, "expected ')' after condition");
    }

    bool ParseRelation(std::string *error) {
        std::size_t first = output_->size();
        if (!ParseScalar(error)) return false;
        SkipSpaces();
        PhysicsSandboxCudaConditionOpcode opcode;
        if (Consume(">=")) opcode = PhysicsSandboxCudaConditionOpcode::GreaterOrEqual;
        else if (Consume("<=")) opcode = PhysicsSandboxCudaConditionOpcode::LessOrEqual;
        else if (Consume("==")) opcode = PhysicsSandboxCudaConditionOpcode::Equal;
        else if (Consume("!=")) opcode = PhysicsSandboxCudaConditionOpcode::NotEqual;
        else if (Consume(">")) opcode = PhysicsSandboxCudaConditionOpcode::Greater;
        else if (Consume("<")) opcode = PhysicsSandboxCudaConditionOpcode::Less;
        else if (Consume("=")) opcode = PhysicsSandboxCudaConditionOpcode::Equal;
        else {
            // ticks_at_least(...) is a yes or no by itself, and so is what it was some ticks ago
            const auto &rule = *output_;
            while (rule[first].opcode == ConditionOpcode::TickAgo &&
                   rule[first].z == static_cast<double>(rule.size() - first - 1u)) ++first;
            if (rule[first].opcode == ConditionOpcode::TicksAtLeast &&
                rule[first].z == static_cast<double>(rule.size() - first - 1u)) return true;
            return Fail(error, "expected comparison operator");
        }
        if (!ParseScalar(error)) return false;
        Emit(opcode);
        return true;
    }
    bool ParseScalar(std::string *error) {
        if (!ParseTerm(error)) return false;
        while (true) {
            SkipSpaces();
            if (Consume("+")) {
                if (!ParseTerm(error)) return false;
                Emit(PhysicsSandboxCudaConditionOpcode::Add);
            } else if (Consume("-")) {
                if (!ParseTerm(error)) return false;
                Emit(PhysicsSandboxCudaConditionOpcode::Subtract);
            } else break;
        }
        return true;
    }

    bool ParseTerm(std::string *error) {
        if (!ParseFactor(error)) return false;
        while (true) {
            SkipSpaces();
            if (Consume("*")) {
                if (!ParseFactor(error)) return false;
                Emit(PhysicsSandboxCudaConditionOpcode::Multiply);
            } else if (Consume("/")) {
                if (!ParseFactor(error)) return false;
                Emit(PhysicsSandboxCudaConditionOpcode::Divide);
            } else break;
        }
        return true;
    }

    bool ParseFactor(std::string *error) {
        ParseDepth nesting(depth_);
        if (depth_ > kMaximumNesting) return Fail(error, "expression nesting exceeds 64 levels");
        SkipSpaces();
        if (Consume("(")) {
            const std::size_t saved = position_;
            double x = 0.0, y = 0.0, z = 0.0;
            if (ParseNumber(&x) && ConsumeComma() && ParseNumber(&y) &&
                ConsumeComma() && ParseNumber(&z)) {
                SkipSpaces();
                if (!Consume(")")) return Fail(error, "expected ')' after vector");
                EmitConstantVector(x, y, z);
                return true;
            }
            position_ = saved;
            if (!ParseScalar(error)) return false;
            SkipSpaces();
            if (!Consume(")")) return Fail(error, "expected ')'");
            return true;
        }
        double value = 0.0;
        if (ParseNumber(&value)) {
            EmitConstant(value);
            return true;
        }
        const std::size_t start = position_;
        std::string identifier;
        if (ParseIdentifier(&identifier)) {
            const std::string lower = Lower(identifier);
            SkipSpaces();
            if (Consume("(")) return ParseFunction(lower, error);
            if (EmitScalarVariable(lower)) return true;
            if (!contextError_.empty()) return FailAt(error, start, "'" + identifier + "' " + contextError_);
            return FailAt(error, start, "unknown condition variable '" + identifier + "'");
        }
        return Fail(error, "expected number, variable, or function");
    }

    bool ParseFunction(const std::string &name, std::string *error) {
        if (name == "ticks_at_least") {
            if (telemetry_ != nullptr)
                return Fail(error, "ticks_at_least reads a run's earlier ticks: not in the telemetry");
            std::uint32_t k = 0u, n = 0u;
            if (!ParseTemporalCount(&k) || !ConsumeComma() || !ParseTemporalCount(&n) || !ConsumeComma() ||
                k == 0u || k > n || n > kMaximumTemporalTicks)
                return Fail(error, "write it as ticks_at_least(K, N, condition): K of the last N ticks, from 1 to 32");
            const auto start = output_->size();
            output_->push_back({ConditionOpcode::TicksAtLeast, {}, static_cast<double>(k), static_cast<double>(n)});
            if (!ParseOr(error)) return false;
            SkipSpaces();
            if (!Consume(")"))
                return Fail(error, "expected a condition and ')' after ticks_at_least(K, N,");
            (*output_)[start].z = static_cast<double>(output_->size() - start - 1u);
            return true;
        }
        if (name == "ticks_ago" || name == "sum_ticks" || name == "max_ticks") {
            if (telemetry_ != nullptr)
                return Fail(error, name + " reads a run's earlier ticks: not in the telemetry");
            const auto op = name == "ticks_ago" ? ConditionOpcode::TickAgo
                      : name == "sum_ticks" ? ConditionOpcode::SumTicks : ConditionOpcode::MaxTicks;
            const bool delay = op == ConditionOpcode::TickAgo;
            std::uint32_t bound = 0u;
            if (!ParseTemporalCount(&bound) || !ConsumeComma() ||
                (delay ? bound >= kMaximumTemporalTicks : bound == 0u || bound > kMaximumTemporalTicks))
                return Fail(error, "write it as " + name + "(N, value), N " + (delay ? "from 0 to 31 ticks" : "from 1 to 32 ticks"));
            const auto start = output_->size();
            output_->push_back({op, {}, static_cast<double>(bound), static_cast<double>(bound + (delay ? 1u : 0u))});
            if (!ParseScalar(error)) return false;
            SkipSpaces();
            if (!Consume(")"))
                return Fail(error, "expected a value and ')' after " + name + "(N,");
            (*output_)[start].z = static_cast<double>(output_->size() - start - 1u);
            return true;
        }
        if (name == "first" || name == "entry_time" || name == "entry_speed") {
            if (!customTarget_) return Fail(error, name + " is only for Custom targets");
            if (name != "first") {
                const ConditionTrigger *trigger = nullptr;
                const std::size_t start = position_;
                if (!ParseTriggerName(&trigger, true, error)) return false;
                if (trigger->kind == ConditionTrigger::Kind::Pose)
                    return FailAt(error, start, name + " takes a box or a shape, and '" + trigger->name + "' is a pose");
                SkipSpaces();
                if (!Consume(")")) return Fail(error, "expected ')' after the trigger's name");
                return EmitZone(name == "entry_time" ? ConditionOpcode::TriggerEntryTime
                                                     : ConditionOpcode::TriggerEntrySpeed, *trigger, error);
            }
            const auto start = output_->size();
            output_->push_back({ConditionOpcode::FirstTick, {}, 1.0, 1.0});
            if (!ParseOr(error)) return false;
            SkipSpaces();
            if (!Consume(")")) return Fail(error, "expected a condition and ')' after first(");
            (*output_)[start].z = static_cast<double>(output_->size() - start - 1u);
            return true;
        }
        if (telemetry_ != nullptr && name == "time_since")
            return Fail(error, "time_since is the search's clock, not the run's: not in the telemetry");
        if (name == "kmh" || name == "deg" || name == "time_since") {
            if (name == "time_since") {
                EmitSource(PhysicsSandboxCudaConditionOpcode::Scalar,
                           PhysicsSandboxCudaConditionValue::CurrentTime);
            }
            if (!ParseScalar(error)) return false;
            SkipSpaces();
            if (!Consume(")")) return Fail(error, "expected ')' after function argument");
            Emit(name == "kmh" ? PhysicsSandboxCudaConditionOpcode::KilometersPerHour
                 : name == "deg" ? PhysicsSandboxCudaConditionOpcode::Degrees
                 : PhysicsSandboxCudaConditionOpcode::Subtract);
            return true;
        }
        if (name == "abs" || name == "sqrt" || name == "round") {
            if (!ParseScalar(error)) return false;
            SkipSpaces();
            if (!Consume(")")) return Fail(error, "expected ')' after function argument");
            Emit(name == "abs" ? PhysicsSandboxCudaConditionOpcode::Absolute
                 : name == "sqrt" ? PhysicsSandboxCudaConditionOpcode::SquareRoot
                                  : PhysicsSandboxCudaConditionOpcode::Round);
            return true;
        }
        if (name == "min" || name == "max") {
            if (!ParseScalar(error)) return false;
            if (!ConsumeComma()) return Fail(error, "write it as " + name + "(a, b)");
            if (!ParseScalar(error)) return false;
            SkipSpaces();
            if (!Consume(")")) return Fail(error, "expected ')' after " + name + " arguments");
            Emit(name == "min" ? PhysicsSandboxCudaConditionOpcode::Minimum : PhysicsSandboxCudaConditionOpcode::Maximum);
            return true;
        }
        if (name == "distance") {
            const std::size_t saved = position_;
            std::string subject;
            if (ParseIdentifier(&subject) && Lower(subject) == "car")
                return ParseCarTriggerDistance(error);
            position_ = saved;
            // distance(car.wheels.frontleft.geometry, point), either way
            // round: to a wheel's collision shape
            int wheel = -1;
            if (ParseWheelGeometry(&wheel)) {
                if (!ConsumeComma()) return Fail(error, "write it as distance(car.wheels.frontleft.geometry, (x, y, z))");
                return ParseWheelDistancePoint(wheel, error);
            }
            const std::size_t first = output_->size();
            if (!ParseVector(error) || !ConsumeComma()) return false;
            if (ParseWheelGeometry(&wheel)) {
                SkipSpaces();
                if (!Consume(")")) return Fail(error, "expected ')' after distance arguments");
                EmitWheelShapeDistance(wheel);
                return true;
            }
            // distance(car.position, box1): to a trigger of the map
            const ConditionTrigger *trigger = nullptr;
            if (!ParseTriggerName(&trigger, false, error)) return false;
            if (trigger != nullptr) {
                SkipSpaces();
                if (!Consume(")")) return Fail(error, "expected ')' after distance arguments");
                const std::vector<PhysicsSandboxCudaConditionInstruction> point(
                        output_->begin() + static_cast<std::ptrdiff_t>(first), output_->end());
                output_->resize(first);
                return EmitDistance(point, *trigger, error);
            }
            if (!ParseVector(error)) return false;
            SkipSpaces();
            if (!Consume(")")) return Fail(error, "expected ')' after distance arguments");
            Emit(PhysicsSandboxCudaConditionOpcode::Distance);
            return true;
        }
        if (name == "variable" || name == "var") {
            SkipSpaces();
            bool quoted = Consume("\"");
            std::string variable;
            while (position_ < source_.size() &&
                   (quoted ? source_[position_] != '"' : source_[position_] != ')')) {
                char c = source_[position_++];
                if (quoted && c == '\\' && position_ < source_.size() &&
                    (source_[position_] == '"' || source_[position_] == '\\')) {
                    c = source_[position_++];
                }
                variable.push_back(c);
            }
            if (quoted && !Consume("\"")) return Fail(error, "unterminated variable name");
            SkipSpaces();
            if (!Consume(")")) return Fail(error, "expected ')' after variable name");
            const auto found = variables_.find(Lower(variable));
            if (found == variables_.end()) {
                return Fail(error, "unknown external variable '" + variable + "'");
            }
            if (found->second.vector) {
                EmitConstantVector(found->second.x, found->second.y, found->second.z);
            } else {
                EmitConstant(found->second.x);
            }
            return true;
        }
        return Fail(error, "unknown condition function '" + name + "'");
    }

    // car.wheels.frontleft.geometry (any of the four): the wheel's collision
    // shape, which only distance() takes; nothing read when it's not one.
    bool ParseWheelGeometry(int *wheel) {
        SkipSpaces();
        const std::size_t start = position_;
        std::string identifier;
        if (ParseIdentifier(&identifier)) {
            const std::string lower = Lower(identifier);
            const std::array<const char *, 4> names{"frontleft", "frontright", "backleft", "backright"};
            for (std::size_t i = 0; i < names.size(); ++i) {
                if (lower == std::string("car.wheels.") + names[i] + ".geometry") {
                    *wheel = static_cast<int>(i);
                    return true;
                }
            }
        }
        position_ = start;
        return false;
    }

    // distance(a wheel's geometry, ...)'s point and its closing ')'
    bool ParseCarTriggerDistance(std::string *error) {
        std::string name;
        if (!ConsumeComma() || !ParseIdentifier(&name))
            return Fail(error, "write distance(car, finish), distance(car, checkpoint), or distance(car, checkpoint(0))");
        name = Lower(name);
        int target = CarTriggerDistances::kFinish;
        if (name == "checkpoint") {
            target = CarTriggerDistances::kAnyCheckpoint;
            SkipSpaces();
            if (Consume("(")) {
                SkipSpaces();
                const char *const begin = source_.data() + position_;
                const char *const end = source_.data() + source_.size();
                int number = 0;
                const auto parsed = std::from_chars(begin, end, number);
                if (parsed.ec != std::errc{} || number < 0 || number > 1023)
                    return Fail(error, "checkpoint number must be a map slot: a whole number from 0 to 1023, as the race view shows it");
                position_ += static_cast<std::size_t>(parsed.ptr - begin);
                SkipSpaces();
                if (!Consume(")")) return Fail(error, "expected ')' after the checkpoint number");
                target = number;
            }
        } else if (name != "finish") {
            return Fail(error, "expected finish, checkpoint, or checkpoint(number) after car");
        }
        SkipSpaces();
        if (!Consume(")")) return Fail(error, "expected ')' after car-to-trigger distance arguments");
        output_->push_back({kCarTriggerDistance, {}, static_cast<double>(target)});
        return true;
    }

    bool ParseWheelDistancePoint(int wheel, std::string *error) {
        const ConditionTrigger *trigger = nullptr;
        const std::size_t start = position_;
        if (!ParseTriggerName(&trigger, false, error)) return false;
        if (trigger != nullptr) return FailAt(error, start, "a wheel's geometry measures to a point (x, y, z), not to a trigger");
        if (!ParseVector(error)) return false;
        SkipSpaces();
        if (!Consume(")")) return Fail(error, "expected ')' after distance arguments");
        EmitWheelShapeDistance(wheel);
        return true;
    }

    void EmitWheelShapeDistance(int wheel) {
        PhysicsSandboxCudaConditionInstruction instruction;
        instruction.opcode = PhysicsSandboxCudaConditionOpcode::WheelShapeDistance;
        instruction.value = static_cast<PhysicsSandboxCudaConditionValue>(
                static_cast<std::uint32_t>(PhysicsSandboxCudaConditionValue::WheelShape0) + static_cast<std::uint32_t>(wheel));
        output_->push_back(instruction);
    }

    bool ParseVector(std::string *error) {
        ParseDepth nesting(depth_);
        if (depth_ > kMaximumNesting) return Fail(error, "expression nesting exceeds 64 levels");
        SkipSpaces();
        if (Consume("(")) {
            const std::size_t inside = position_;
            double x = 0.0, y = 0.0, z = 0.0;
            if (ParseVectorNumber(&x) && ConsumeComma()) {
                if (!ParseVectorNumber(&y) || !ConsumeComma() || !ParseVectorNumber(&z))
                    return Fail(error, "vector literal must contain three numbers");
                SkipSpaces();
                if (!Consume(")")) return Fail(error, "expected ')' after vector");
                EmitConstantVector(x, y, z);
                return true;
            }
            // a vector in parentheses, as a let's value is read
            position_ = inside;
            SkipSpaces();
            const char next = position_ < source_.size() ? source_[position_] : '\0';
            if (next != '(' && next != '_' && !std::isalpha(static_cast<unsigned char>(next)))
                return Fail(error, "vector literal must contain three numbers");
            if (!ParseVector(error)) return false;
            SkipSpaces();
            if (!Consume(")")) return Fail(error, "expected ')' after vector");
            return true;
        }
        std::string identifier;
        if (!ParseIdentifier(&identifier)) return Fail(error, "expected vector expression");
        const std::string lower = Lower(identifier);
        SkipSpaces();
        if ((lower == "variable" || lower == "var") && Consume("(")) {
            return ParseFunction(lower, error);
        }
        if (EmitVectorVariable(lower)) return true;
        if (!contextError_.empty()) return Fail(error, "'" + identifier + "' " + contextError_);
        return Fail(error, "unknown vector variable '" + identifier + "'");
    }

    // A trigger's name (box1, or "Exact name"): `required`, or else nothing
    // read (and *trigger null) when the text is not one of the map's.
    // In parentheses it is the same name, as a let's value is read.
    bool ParseTriggerName(const ConditionTrigger **trigger, bool required, std::string *error,
                          bool unique = false) {
        SkipSpaces();
        const std::size_t open = position_;
        std::size_t depth = 0u;
        while (Consume("(")) {
            ++depth;
            SkipSpaces();
        }
        if (!ParseBareTriggerName(trigger, required, error, unique)) return false;
        if (*trigger == nullptr) {
            position_ = open;
            return true;
        }
        for (; depth != 0u; --depth) {
            SkipSpaces();
            if (!Consume(")")) return Fail(error, "expected ')' after the trigger's name");
        }
        return true;
    }

    bool ParseBareTriggerName(const ConditionTrigger **trigger, bool required, std::string *error, bool unique) {
        const std::size_t start = position_;
        std::string name;
        bool quoted = false;
        if (Consume("\"")) {
            quoted = true;
            while (position_ < source_.size() && source_[position_] != '"') {
                char next = source_[position_++];
                // New anti-trigger predicates require an unambiguous exact
                // name, with escapes for quotes/backslashes. Older predicates
                // keep their original literal quoting semantics.
                if (unique && next == '\\') {
                    if (position_ == source_.size() ||
                        (source_[position_] != '\\' && source_[position_] != '"'))
                        return Fail(error, "escape only quotes or backslashes in a trigger name");
                    next = source_[position_++];
                }
                name.push_back(next);
            }
            if (!Consume("\"")) return Fail(error, "unterminated trigger name");
        } else if (!ParseIdentifier(&name, true)) {
            if (required) return Fail(error, "expected a trigger's name, like box1");
            return true;
        }
        const std::string key = TriggerKey(name);
        if (triggers_ != nullptr) {
            for (const ConditionTrigger &candidate : *triggers_) {
                if (TriggerKey(candidate.name) == key) {
                    if (!unique) {
                        *trigger = &candidate;
                        return true;
                    }
                    if (*trigger)
                        return FailAt(error, start, "more than one trigger is named '" + name + "'");
                    *trigger = &candidate;
                }
            }
        }
        if (*trigger) return true;
        if (required || quoted) return FailAt(error, start, "no trigger called '" + name + "' on this map");
        position_ = start;
        return true;
    }

    // The car's position (or a point) component, as `point` (one Vector or
    // ConstantVector instruction) gives it.
    bool EmitComponent(const std::vector<PhysicsSandboxCudaConditionInstruction> &point, int axis) {
        if (point.size() != 1u) return false;
        const PhysicsSandboxCudaConditionInstruction &only = point.front();
        if (only.opcode == PhysicsSandboxCudaConditionOpcode::ConstantVector) {
            EmitConstant(axis == 0 ? only.x : axis == 1 ? only.y : only.z);
            return true;
        }
        if ((only.opcode != PhysicsSandboxCudaConditionOpcode::Vector && only.opcode != kLastImprovementVector) ||
            (only.value != PhysicsSandboxCudaConditionValue::Position &&
             only.value != PhysicsSandboxCudaConditionValue::PreviousPosition)) return false;
        EmitSource(only.opcode == kLastImprovementVector ? kLastImprovementScalar
                                                         : PhysicsSandboxCudaConditionOpcode::Scalar,
                   only.value, axis + 1);
        return true;
    }

    // A shape's axes: along its plane (u, v) and its normal.
    static std::array<int, 3> ShapeAxes(const ConditionTrigger &shape) {
        return shape.plane == 0 ? std::array<int, 3>{0, 1, 2}
             : shape.plane == 1 ? std::array<int, 3>{0, 2, 1}
                                : std::array<int, 3>{1, 2, 0};
    }

    static double Origin(const ConditionTrigger &trigger, int axis) {
        return axis == 0 ? trigger.x : axis == 1 ? trigger.y : trigger.z;
    }

    // 1 when the point is on the left of corner a to corner b (or on it), the
    // corners from the shape's origin.
    void EmitLeftOf(const std::vector<PhysicsSandboxCudaConditionInstruction> &point, const ConditionTrigger &shape,
                    const Corner &a, const Corner &b) {
        const std::array<int, 3> axes = ShapeAxes(shape);
        const double ex = b.first - a.first;
        const double ey = b.second - a.second;
        EmitComponent(point, axes[1]);
        EmitConstant(ex);
        Emit(PhysicsSandboxCudaConditionOpcode::Multiply);
        EmitComponent(point, axes[0]);
        EmitConstant(ey);
        Emit(PhysicsSandboxCudaConditionOpcode::Multiply);
        Emit(PhysicsSandboxCudaConditionOpcode::Subtract);
        EmitConstant(ex * (a.second + Origin(shape, axes[1])) - ey * (a.first + Origin(shape, axes[0])));
        Emit(PhysicsSandboxCudaConditionOpcode::GreaterOrEqual);
    }

    // 1 when the point is in the shape's polygon (its plane only)
    void EmitInPolygon(const std::vector<PhysicsSandboxCudaConditionInstruction> &point, const ConditionTrigger &shape) {
        const std::vector<Corner> polygon = Counterclockwise(shape.polygon);
        const auto all = [&](const std::vector<Corner> &corners) {
            for (std::size_t i = 0; i < corners.size(); ++i) {
                EmitLeftOf(point, shape, corners[i], corners[(i + 1u) % corners.size()]);
                if (i != 0u) Emit(PhysicsSandboxCudaConditionOpcode::LogicalAnd);
            }
        };
        if (Convex(polygon)) {
            all(polygon);
            return;
        }
        const std::vector<std::array<Corner, 3>> triangles = Triangles(polygon);
        for (std::size_t i = 0; i < triangles.size(); ++i) {
            all({triangles[i][0], triangles[i][1], triangles[i][2]});
            if (i != 0u) Emit(PhysicsSandboxCudaConditionOpcode::LogicalOr);
        }
    }

    // lower <= component <= upper, for one axis
    void EmitBetween(const std::vector<PhysicsSandboxCudaConditionInstruction> &point, int axis, double lower,
                     double upper) {
        EmitComponent(point, axis);
        EmitConstant(lower);
        Emit(PhysicsSandboxCudaConditionOpcode::GreaterOrEqual);
        EmitComponent(point, axis);
        EmitConstant(upper);
        Emit(PhysicsSandboxCudaConditionOpcode::LessOrEqual);
        Emit(PhysicsSandboxCudaConditionOpcode::LogicalAnd);
    }

    static bool Turned(const ConditionTrigger &box) {
        return box.yawDegrees != 0.0 || box.pitchDegrees != 0.0 || box.rollDegrees != 0.0;
    }

    // How far the point is from a turned box's center along one of its sides
    void EmitFromCenter(const std::vector<PhysicsSandboxCudaConditionInstruction> &point, const ConditionTrigger &box,
                        const std::array<double, 3> &side) {
        bool first = true;
        for (int axis = 0; axis < 3; ++axis) {
            if (side[static_cast<std::size_t>(axis)] == 0.0) continue;
            EmitComponent(point, axis);
            EmitConstant(side[static_cast<std::size_t>(axis)]);
            Emit(PhysicsSandboxCudaConditionOpcode::Multiply);
            if (!first) Emit(PhysicsSandboxCudaConditionOpcode::Add);
            first = false;
        }
        EmitConstant(AlongAxis(side, box.x, box.y, box.z));
        Emit(PhysicsSandboxCudaConditionOpcode::Subtract);
        Emit(PhysicsSandboxCudaConditionOpcode::Absolute);
    }

    bool EmitInside(const ConditionTrigger &trigger, std::string *error) {
        const std::vector<PhysicsSandboxCudaConditionInstruction> car{
                {PhysicsSandboxCudaConditionOpcode::Vector, PhysicsSandboxCudaConditionValue::Position}};
        if (trigger.kind == ConditionTrigger::Kind::Pose)
            return Fail(error, "inside() takes a box or a shape; '" + trigger.name + "' is a car pose");
        if (trigger.kind == ConditionTrigger::Kind::Box) {
            const double half[3] = {trigger.sizeX / 2.0, trigger.sizeY / 2.0, trigger.sizeZ / 2.0};
            if (Turned(trigger)) {
                const BoxAxes sides = BoxAxesFromDegrees(trigger.yawDegrees, trigger.pitchDegrees, trigger.rollDegrees);
                for (std::size_t side = 0u; side < 3u; ++side) {
                    EmitFromCenter(car, trigger, sides[side]);
                    EmitConstant(half[side]);
                    Emit(PhysicsSandboxCudaConditionOpcode::LessOrEqual);
                    if (side != 0u) Emit(PhysicsSandboxCudaConditionOpcode::LogicalAnd);
                }
                return true;
            }
            for (int axis = 0; axis < 3; ++axis) {
                EmitBetween(car, axis, Origin(trigger, axis) - half[axis], Origin(trigger, axis) + half[axis]);
                if (axis != 0) Emit(PhysicsSandboxCudaConditionOpcode::LogicalAnd);
            }
            return true;
        }
        const int normal = ShapeAxes(trigger)[2];
        EmitBetween(car, normal, Origin(trigger, normal), Origin(trigger, normal) + trigger.depth);
        EmitInPolygon(car, trigger);
        Emit(PhysicsSandboxCudaConditionOpcode::LogicalAnd);
        return true;
    }

    // outside(): the car's position is not in the trigger. avoids(): nor did
    // its step from the previous tick touch it.
    bool EmitUntouched(const ConditionTrigger &trigger, bool swept, std::string *error) {
        if (trigger.kind == ConditionTrigger::Kind::Pose)
            return Fail(error, "outside() and avoids() take a box or a shape; '" + trigger.name + "' is a car pose");
        if (trigger.kind == ConditionTrigger::Kind::Box) return EmitOutsideBox(trigger, swept, error);
        if (trigger.polygon.size() < 3u) return Fail(error, "the shape '" + trigger.name + "' has no outline yet");
        return EmitOutsideShape(trigger, swept, error);
    }

    // The car's step stays out of a shape (a polygon with a depth) when it
    // stays out of each convex piece of it. Along the step, t from 0 (the
    // previous tick) to 1 (this one), each side of a piece allows one interval
    // of t: from its -min(a, 0) / d to its 1 + min(c, 0) / d, where a and c are
    // how far inside that side the step starts and ends, and d = |c - a|. The
    // step is out when the last start comes after the first end.
    bool EmitOutsideShape(const ConditionTrigger &shape, bool swept, std::string *error) {
        using Op = PhysicsSandboxCudaConditionOpcode;
        using Source = PhysicsSandboxCudaConditionValue;
        const std::string tooLong = "the shape '" + shape.name + "' has too many corners for an anti-trigger: use fewer";
        // (each side takes over 50 instructions: more corners never fit)
        if (swept && shape.polygon.size() > 64u) return Fail(error, tooLong);
        if (!swept) {
            if (!EmitInside(shape, error)) return false;
            EmitConstant(0.0);
            Emit(Op::Equal);
            return output_->size() <= kMaximumInstructions || Fail(error, tooLong);
        }
        const std::array<int, 3> axes = ShapeAxes(shape);
        const auto position = [&](bool now, int axis) {
            EmitSource(Op::Scalar, now ? Source::Position : Source::PreviousPosition, axis + 1);
        };
        // u * x + v * y + n * z + offset, inside when 0 or more
        struct Side { double u, v, n, offset; };
        const auto weighted = [&](const Side &side, const auto &component) {
            const double weights[3] = {side.u, side.v, side.n};
            bool any = false;
            for (std::size_t i = 0u; i < 3u; ++i) {
                if (weights[i] == 0.0) continue;
                component(axes[i]);
                if (weights[i] != 1.0) {
                    EmitConstant(weights[i]);
                    Emit(Op::Multiply);
                }
                if (any) Emit(Op::Add);
                any = true;
            }
        };
        // min(how far inside the step starts or ends, 0) / d
        const auto missed = [&](const Side &side, bool end) {
            weighted(side, [&](int axis) { position(end, axis); });
            EmitConstant(side.offset);
            Emit(Op::Add);
            EmitConstant(0.0);
            Emit(Op::Minimum);
            weighted(side, [&](int axis) {
                position(true, axis);
                position(false, axis);
                Emit(Op::Subtract);
            });
            Emit(Op::Absolute);
            EmitConstant(1e-30);  // (a step along the side)
            Emit(Op::Maximum);
            Emit(Op::Divide);
        };
        const double low = Origin(shape, axes[2]);
        const double high = low + shape.depth;
        bool firstPiece = true;
        for (const std::vector<Corner> &piece : ConvexPieces(Counterclockwise(shape.polygon))) {
            std::vector<Side> sides{{0.0, 0.0, 1.0, -low}, {0.0, 0.0, -1.0, high}};
            for (std::size_t i = 0u; i < piece.size(); ++i) {
                const Corner &a = piece[i];
                const Corner &b = piece[(i + 1u) % piece.size()];
                const double eu = b.first - a.first;
                const double ev = b.second - a.second;
                if (eu == 0.0 && ev == 0.0) continue;
                sides.push_back({-ev, eu, 0.0,
                                 ev * (a.first + Origin(shape, axes[0])) - eu * (a.second + Origin(shape, axes[1]))});
            }
            for (const Side &side : sides) {
                for (const double value : {side.u, side.v, side.offset})
                    if (!(std::abs(value) <= 1e30)) return Fail(error, "anti-trigger shape has invalid bounds");
            }
            for (int end = 0; end < 2; ++end) {
                bool firstSide = true;
                for (const Side &side : sides) {
                    missed(side, end != 0);
                    if (!firstSide) Emit(Op::Minimum);
                    firstSide = false;
                }
            }
            Emit(Op::Add);
            // (touching counts as a hit, rounding included)
            EmitConstant(-1.0 - 1e-12);
            Emit(Op::Less);
            if (!firstPiece) Emit(Op::LogicalAnd);
            firstPiece = false;
            if (output_->size() > kMaximumInstructions) return Fail(error, tooLong);
        }
        return true;
    }

    bool EmitOutsideBox(const ConditionTrigger &box, bool swept, std::string *error) {
        using Op = PhysicsSandboxCudaConditionOpcode;
        using Source = PhysicsSandboxCudaConditionValue;
        const double half[3] = {box.sizeX / 2.0, box.sizeY / 2.0, box.sizeZ / 2.0};
        double center[3] = {box.x, box.y, box.z};
        for (int i = 0; i < 3; ++i) {
            if (!(half[i] >= 0.0 && half[i] <= 1e30) || !(std::abs(center[i]) <= 1e30))
                return Fail(error, "anti-trigger box has invalid bounds");
        }
        // (a turned box is straight along its own sides)
        const bool turned = Turned(box);
        const BoxAxes sides = BoxAxesFromDegrees(box.yawDegrees, box.pitchDegrees, box.rollDegrees);
        const auto place = [&](Source source, int axis) {
            if (!turned) return EmitSource(Op::Scalar, source, axis + 1);
            for (int i = 0, terms = 0; i < 3; ++i) {
                const double part = sides[static_cast<std::size_t>(axis)][static_cast<std::size_t>(i)];
                if (part == 0.0) continue;
                EmitSource(Op::Scalar, source, i + 1);
                EmitConstant(part);
                Emit(Op::Multiply);
                if (terms++ != 0) Emit(Op::Add);
            }
        };
        const auto now = [&](int axis) { place(Source::Position, axis); };
        const auto before = [&](int axis) { place(Source::PreviousPosition, axis); };
        if (turned) {
            for (int axis = 0; axis < 3; ++axis) center[axis] = AlongAxis(sides[static_cast<std::size_t>(axis)], box.x, box.y, box.z);
        }
        const auto direction = [&](int axis) {
            now(axis);
            before(axis);
            Emit(Op::Subtract);
        };
        const auto relative = [&](int axis) {
            before(axis);
            EmitConstant(center[axis]);
            Emit(Op::Subtract);
        };
        // Any separating axis makes the segment completely outside. First
        // the three box normals, followed by their cross products with the
        // car's step. Strict inequalities keep touching faces/corners inside.
        for (int axis = 0; axis < 3; ++axis) {
            now(axis);
            if (swept) { before(axis); Emit(Op::Minimum); }
            EmitConstant(center[axis] + half[axis]);
            Emit(Op::Greater);
            now(axis);
            if (swept) { before(axis); Emit(Op::Maximum); }
            EmitConstant(center[axis] - half[axis]);
            Emit(Op::Less);
            Emit(Op::LogicalOr);
            if (axis != 0) Emit(Op::LogicalOr);
        }
        if (swept) {
            for (int i = 0; i < 3; ++i) {
                const int j = (i + 1) % 3;
                relative(i);
                direction(j);
                Emit(Op::Multiply);
                relative(j);
                direction(i);
                Emit(Op::Multiply);
                Emit(Op::Subtract);
                Emit(Op::Absolute);
                EmitConstant(half[i]);
                direction(j);
                Emit(Op::Absolute);
                Emit(Op::Multiply);
                EmitConstant(half[j]);
                direction(i);
                Emit(Op::Absolute);
                Emit(Op::Multiply);
                Emit(Op::Add);
                Emit(Op::Greater);
                Emit(Op::LogicalOr);
            }
        }
        return true;
    }

    // max(lower - c, 0, c - upper): how far outside [lower, upper] along one axis
    void EmitOutside(const std::vector<PhysicsSandboxCudaConditionInstruction> &point, int axis, double lower,
                     double upper) {
        EmitConstant(lower);
        EmitComponent(point, axis);
        Emit(PhysicsSandboxCudaConditionOpcode::Subtract);
        EmitConstant(0.0);
        Emit(PhysicsSandboxCudaConditionOpcode::Maximum);
        EmitComponent(point, axis);
        EmitConstant(upper);
        Emit(PhysicsSandboxCudaConditionOpcode::Subtract);
        Emit(PhysicsSandboxCudaConditionOpcode::Maximum);
    }

    // (u - a) along the edge a to b, from 0 to 1: where the edge is nearest
    void EmitEdgeFraction(const std::vector<PhysicsSandboxCudaConditionInstruction> &point,
                          const ConditionTrigger &shape, const Corner &a, const Corner &b) {
        const std::array<int, 3> axes = ShapeAxes(shape);
        const double ex = b.first - a.first;
        const double ey = b.second - a.second;
        EmitComponent(point, axes[0]);
        EmitConstant(a.first + Origin(shape, axes[0]));
        Emit(PhysicsSandboxCudaConditionOpcode::Subtract);
        EmitConstant(ex);
        Emit(PhysicsSandboxCudaConditionOpcode::Multiply);
        EmitComponent(point, axes[1]);
        EmitConstant(a.second + Origin(shape, axes[1]));
        Emit(PhysicsSandboxCudaConditionOpcode::Subtract);
        EmitConstant(ey);
        Emit(PhysicsSandboxCudaConditionOpcode::Multiply);
        Emit(PhysicsSandboxCudaConditionOpcode::Add);
        EmitConstant(ex * ex + ey * ey);
        Emit(PhysicsSandboxCudaConditionOpcode::Divide);
        EmitConstant(0.0);
        Emit(PhysicsSandboxCudaConditionOpcode::Maximum);
        EmitConstant(1.0);
        Emit(PhysicsSandboxCudaConditionOpcode::Minimum);
    }

    // the squared distance from the point to the edge a to b (in the plane)
    void EmitEdgeDistanceSquared(const std::vector<PhysicsSandboxCudaConditionInstruction> &point,
                                 const ConditionTrigger &shape, const Corner &a, const Corner &b) {
        const std::array<int, 3> axes = ShapeAxes(shape);
        for (int side = 0; side < 2; ++side) {
            const double start = side == 0 ? a.first : a.second;
            const double along = side == 0 ? b.first - a.first : b.second - a.second;
            for (int twice = 0; twice < 2; ++twice) {
                EmitComponent(point, axes[side]);
                EmitConstant(start + Origin(shape, axes[side]));
                Emit(PhysicsSandboxCudaConditionOpcode::Subtract);
                EmitEdgeFraction(point, shape, a, b);
                EmitConstant(along);
                Emit(PhysicsSandboxCudaConditionOpcode::Multiply);
                Emit(PhysicsSandboxCudaConditionOpcode::Subtract);
            }
            Emit(PhysicsSandboxCudaConditionOpcode::Multiply);
            if (side == 1) Emit(PhysicsSandboxCudaConditionOpcode::Add);
        }
    }

    bool EmitDistance(const std::vector<PhysicsSandboxCudaConditionInstruction> &point, const ConditionTrigger &trigger,
                      std::string *error) {
        if (trigger.kind == ConditionTrigger::Kind::Pose) {
            output_->insert(output_->end(), point.begin(), point.end());
            EmitConstantVector(trigger.x, trigger.y, trigger.z);
            Emit(PhysicsSandboxCudaConditionOpcode::Distance);
            return true;
        }
        const std::size_t start = output_->size();
        if (!EmitComponent(point, 0)) {
            return Fail(error, "distance to a box or shape takes car.position, car.prev.position or a point (x, y, z)");
        }
        output_->resize(start);
        // (one step for a Custom target: a graphics card runs at most 256)
        if (customTarget_ && (trigger.kind == ConditionTrigger::Kind::Shape || Turned(trigger))) {
            output_->insert(output_->end(), point.begin(), point.end());
            return EmitZone(ConditionOpcode::TriggerDistance, trigger, error);
        }
        // squared distance along each axis outside the trigger, added up
        const auto squared = [&](int axis, double lower, double upper) {
            EmitOutside(point, axis, lower, upper);
            EmitOutside(point, axis, lower, upper);
            Emit(PhysicsSandboxCudaConditionOpcode::Multiply);
        };
        if (trigger.kind == ConditionTrigger::Kind::Box) {
            const double half[3] = {trigger.sizeX / 2.0, trigger.sizeY / 2.0, trigger.sizeZ / 2.0};
            const bool turned = Turned(trigger);
            const BoxAxes sides = BoxAxesFromDegrees(trigger.yawDegrees, trigger.pitchDegrees, trigger.rollDegrees);
            for (int axis = 0; axis < 3; ++axis) {
                if (turned) {
                    for (int twice = 0; twice < 2; ++twice) {
                        EmitFromCenter(point, trigger, sides[static_cast<std::size_t>(axis)]);
                        EmitConstant(half[axis]);
                        Emit(PhysicsSandboxCudaConditionOpcode::Subtract);
                        EmitConstant(0.0);
                        Emit(PhysicsSandboxCudaConditionOpcode::Maximum);
                    }
                    Emit(PhysicsSandboxCudaConditionOpcode::Multiply);
                } else {
                    squared(axis, Origin(trigger, axis) - half[axis], Origin(trigger, axis) + half[axis]);
                }
                if (axis != 0) Emit(PhysicsSandboxCudaConditionOpcode::Add);
            }
        } else {
            // in the plane: the nearest edge, 0 in the polygon; along the normal: outside the depth
            const std::vector<Corner> &corners = trigger.polygon;
            for (std::size_t i = 0; i < corners.size(); ++i) {
                EmitEdgeDistanceSquared(point, trigger, corners[i], corners[(i + 1u) % corners.size()]);
                if (i != 0u) Emit(PhysicsSandboxCudaConditionOpcode::Minimum);
            }
            EmitConstant(1.0);
            EmitInPolygon(point, trigger);
            Emit(PhysicsSandboxCudaConditionOpcode::Subtract);
            Emit(PhysicsSandboxCudaConditionOpcode::Multiply);
            const int normal = ShapeAxes(trigger)[2];
            squared(normal, Origin(trigger, normal), Origin(trigger, normal) + trigger.depth);
            Emit(PhysicsSandboxCudaConditionOpcode::Add);
        }
        Emit(PhysicsSandboxCudaConditionOpcode::SquareRoot);
        return true;
    }

    // A use of a box or a shape: with its numbers after it the first time the
    // line names it, and pointing back to them from then on.
    bool EmitZone(ConditionOpcode opcode, const ConditionTrigger &trigger, std::string *error) {
        const bool box = trigger.kind == ConditionTrigger::Kind::Box;
        const std::size_t corners = box ? 0u : trigger.polygon.size();
        if (!box && (corners < 3u || corners > trigger_zone::kMaximumCorners))
            return Fail(error, "'" + trigger.name + "' needs 3 to 256 corners");
        std::vector<ConditionInstruction> numbers;
        const auto row = [&numbers](double x, double y, double z) {
            numbers.push_back({ConditionOpcode::ConstantVector, {}, x, y, z});
        };
        const bool turned = box && Turned(trigger);
        if (turned) {
            row(-trigger.sizeX / 2.0, -trigger.sizeY / 2.0, -trigger.sizeZ / 2.0);
            row(trigger.sizeX / 2.0, trigger.sizeY / 2.0, trigger.sizeZ / 2.0);
            row(trigger.x, trigger.y, trigger.z);
            for (const auto &side : BoxAxesFromDegrees(trigger.yawDegrees, trigger.pitchDegrees, trigger.rollDegrees))
                row(side[0], side[1], side[2]);
        } else if (box) {
            row(trigger.x - trigger.sizeX / 2.0, trigger.y - trigger.sizeY / 2.0, trigger.z - trigger.sizeZ / 2.0);
            row(trigger.x + trigger.sizeX / 2.0, trigger.y + trigger.sizeY / 2.0, trigger.z + trigger.sizeZ / 2.0);
        } else {
            row(trigger.x, trigger.y, trigger.z);
            row(trigger.depth, 0.0, 0.0);
            std::vector<double> flat;
            for (const auto &corner : trigger.polygon) {
                flat.push_back(corner.first);
                flat.push_back(corner.second);
            }
            flat.resize((flat.size() + 2u) / 3u * 3u, 0.0);
            for (std::size_t i = 0u; i < flat.size(); i += 3u) row(flat[i], flat[i + 1u], flat[i + 2u]);
        }
        ConditionInstruction use{opcode, {},
                static_cast<double>(turned ? trigger_zone::kTurnedBox : box ? trigger_zone::kBox : trigger_zone::kShape + static_cast<std::uint32_t>(trigger.plane)),
                static_cast<double>(corners), static_cast<double>(numbers.size())};
        const auto same = [](const ConditionInstruction &a, const ConditionInstruction &b) {
            return a.x == b.x && a.y == b.y && a.z == b.z;
        };
        for (std::size_t i = 0u; i + numbers.size() < output_->size(); ++i) {
            const ConditionInstruction &earlier = (*output_)[i];
            if (!IsTriggerZone(earlier.opcode) || static_cast<std::uint32_t>(earlier.value) != 0u || !same(earlier, use) ||
                !std::equal(numbers.begin(), numbers.end(), output_->begin() + static_cast<std::ptrdiff_t>(i) + 1, same)) continue;
            use.value = static_cast<PhysicsSandboxCudaConditionValue>(output_->size() - i);
            use.z = 0.0;
            output_->push_back(use);
            return true;
        }
        output_->push_back(use);
        output_->insert(output_->end(), numbers.begin(), numbers.end());
        return true;
    }

    bool EmitKnownVariable(const std::string &name, bool vector) {
        contextError_.clear();
        for (const ConditionSymbol &entry : ConditionSymbols()) {
            if ((entry.type == "vector") != vector) continue;
            if (name != entry.name &&
                std::find(entry.aliases.begin(), entry.aliases.end(), name) == entry.aliases.end()) continue;
            if (entry.constant) {
                EmitConstant(*entry.constant);
                return true;
            }
            if (entry.type == "geometry") {
                contextError_ = "is a wheel's shape: measure to it with distance(" + entry.name + ", (x, y, z))";
                return false;
            }
            if (entry.telemetryOnly) {
                const auto value = telemetry_ != nullptr ? telemetry_->find(entry.name) : ConditionVariables::const_iterator{};
                if (telemetry_ == nullptr || entry.type == "text") {
                    contextError_ = telemetry_ == nullptr ? "is only for the telemetry"
                                                          : "is text: write it alone in its braces";
                    return false;
                }
                // no value now (no score yet): shown as unavailable
                const double nan = std::numeric_limits<double>::quiet_NaN();
                if (vector) {
                    value == telemetry_->end() ? EmitConstantVector(nan, nan, nan)
                                               : EmitConstantVector(value->second.x, value->second.y, value->second.z);
                } else {
                    EmitConstant(value == telemetry_->end() ? nan : value->second.x);
                }
                return true;
            }
            if (telemetry_ != nullptr && entry.conditionsOnly) {
                contextError_ = "is the search's, not the run's: not in the telemetry";
                return false;
            }
            if (entry.stuntPoints) {
                Emit(kStuntPoints);
                return true;
            }
            if (entry.lastImprovement) {
                if (!allowLastImprovement_) {
                    contextError_ = "is only for ordinary Conditions lines, not always/once windows or custom targets";
                    return false;
                }
                EmitSource(vector ? kLastImprovementVector : kLastImprovementScalar, entry.value, entry.component);
                return true;
            }
            if (entry.previous) {
                EmitSource(PhysicsSandboxCudaConditionOpcode::Previous, entry.value);
                return true;
            }
            EmitSource(vector ? PhysicsSandboxCudaConditionOpcode::Vector
                              : PhysicsSandboxCudaConditionOpcode::Scalar,
                       entry.value, entry.component);
            return true;
        }
        return false;
    }

    bool EmitScalarVariable(const std::string &name) {
        return EmitKnownVariable(name, false);
    }

    bool EmitVectorVariable(const std::string &name) {
        return EmitKnownVariable(name, true);
    }

    // `letters`: also those beyond a to z (é, я), as a trigger's name can have
    bool ParseIdentifier(std::string *value, bool letters = false) {
        SkipSpaces();
        const std::size_t start = position_;
        while (position_ < source_.size()) {
            const char c = source_[position_];
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '.' &&
                !(letters && static_cast<unsigned char>(c) >= 0x80u)) break;
            ++position_;
        }
        if (position_ == start) return false;
        *value = std::string(source_.substr(start, position_ - start));
        return true;
    }

    // A number as C's strtod reads it in the "C" locale (sign, decimal
    // point, exponent, 0x hexadecimal), whatever the process's locale: a
    // decimal comma would make "(264,9.8,26)" read 264.9 (see
    // docs/CONDITIONS.md, vector literals).
    bool ParseNumber(double *value) {
        SkipSpaces();
        const char *const first = source_.data() + position_;
        const char *const last = source_.data() + source_.size();
        const char *at = first;
        bool negative = false;
        if (at != last && (*at == '+' || *at == '-')) negative = *at++ == '-';
        std::chars_format format = std::chars_format::general;
        if (last - at > 2 && at[0] == '0' && (at[1] == 'x' || at[1] == 'X') &&
            std::isxdigit(static_cast<unsigned char>(at[2]))) {
            at += 2;
            format = std::chars_format::hex;
        }
        // (from_chars takes no sign of its own: "+-1" is not a number.)
        if (at == last || *at == '+' || *at == '-') return false;
        double parsed = 0.0;
        const std::from_chars_result result = std::from_chars(at, last, parsed, format);
        if (result.ec != std::errc() || !std::isfinite(parsed)) return false;
        *value = negative ? -parsed : parsed;
        position_ += static_cast<std::size_t>(result.ptr - first);
        return true;
    }

    // One of a vector literal's numbers, also in parentheses (a let's value).
    bool ParseVectorNumber(double *value) {
        std::size_t open = 0u;
        for (SkipSpaces(); Consume("("); SkipSpaces()) ++open;
        if (!ParseNumber(value)) return false;
        for (; open != 0u; --open) {
            SkipSpaces();
            if (!Consume(")")) return false;
        }
        return true;
    }

    // A whole number, in parentheses when a let names it (ExpandNames).
    bool ParseTemporalCount(std::uint32_t *value) {
        std::size_t open = 0u;
        for (SkipSpaces(); Consume("("); SkipSpaces()) ++open;
        const auto *const first = source_.data() + position_;
        const auto result = std::from_chars(first, source_.data() + source_.size(), *value, 10);
        if (result.ec != std::errc{}) return false;
        position_ += static_cast<std::size_t>(result.ptr - first);
        for (; open != 0u; --open) {
            SkipSpaces();
            if (!Consume(")")) return false;
        }
        return true;
    }

    bool ConsumeComma() { SkipSpaces(); return Consume(","); }
    bool ConsumeKeyword(std::string_view keyword) {
        const auto identifier = [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.';
        };
        if ((position_ != 0 && identifier(source_[position_ - 1])) ||
            position_ + keyword.size() > source_.size()) return false;
        for (std::size_t i = 0; i < keyword.size(); ++i)
            if (AsciiToLower(source_[position_ + i]) != keyword[i]) return false;
        const std::size_t end = position_ + keyword.size();
        if (end < source_.size() && identifier(source_[end])) return false;
        position_ = end;
        return true;
    }
    bool Consume(std::string_view token) {
        if (source_.substr(position_, token.size()) != token) return false;
        position_ += token.size(); return true;
    }
    void SkipSpaces() { while (position_ < source_.size() && std::isspace(static_cast<unsigned char>(source_[position_]))) ++position_; }
    void Emit(PhysicsSandboxCudaConditionOpcode opcode) { output_->push_back({opcode}); }
    void EmitConstant(double value) { output_->push_back({PhysicsSandboxCudaConditionOpcode::Constant, {}, value}); }
    void EmitConstantVector(double x, double y, double z) { output_->push_back({PhysicsSandboxCudaConditionOpcode::ConstantVector, {}, x, y, z}); }
    void EmitSource(PhysicsSandboxCudaConditionOpcode opcode, PhysicsSandboxCudaConditionValue value, int component = 0) { output_->push_back({opcode, value, static_cast<double>(component)}); }
    bool Fail(std::string *error, std::string message) const { return FailAt(error, position_, std::move(message)); }
    bool FailAt(std::string *error, std::size_t position, std::string message) const { *error = std::move(message) + " at column " + std::to_string(position + 1u); return false; }

    std::string_view source_;
    const ConditionVariables &variables_;
    std::vector<PhysicsSandboxCudaConditionInstruction> *output_;
    const ConditionVariables *telemetry_ = nullptr;
    const ConditionTriggers *triggers_ = nullptr;
    const bool allowLastImprovement_;
    const bool customTarget_;
    std::string contextError_;
    std::size_t position_ = 0u;
    std::size_t depth_ = 0u;
};

std::optional<std::string> ValidateInstructionTypes(
        const ConditionInstruction *instructions, std::size_t count) {
    using Opcode = PhysicsSandboxCudaConditionOpcode;
    std::vector<bool> vectors;
    if (std::count_if(instructions, instructions + count, [](const auto &i) { return IsTemporal(i.opcode); }) >
        static_cast<std::ptrdiff_t>(kMaximumTemporalPredicates))
        return "at most eight readings of the latest ticks (ticks_at_least, ticks_ago, sum_ticks, max_ticks, first), those inside another one included";
    for (std::size_t index = 0u; index < count; ++index) {
        const auto &instruction = instructions[index];
        const auto opcode = instruction.opcode;
        if (opcode == kLastImprovementRule) continue;
        if (IsTemporal(opcode)) {
            if (!ValidTemporalOperands(instruction, count - index - 1u))
                return "invalid reading of the latest ticks";
            const auto span = static_cast<std::size_t>(instruction.z);
            const auto *body = instructions + index + 1u;
            if (!std::all_of(body, body + span, ValidTemporalBodyInstruction))
                return "ticks_at_least, ticks_ago, sum_ticks, max_ticks and first take values of the run: not last_improvement values or the search's own time and attempt number";
            // first() is about the window's first tick: never inside another reading or with one inside it
            const auto isFirst = [](const ConditionInstruction &i) { return i.opcode == Opcode::FirstTick; };
            const auto reads = [](const ConditionInstruction &i) { return IsTemporal(i.opcode); };
            if (std::any_of(body, body + span, isFirst) || (opcode == Opcode::FirstTick && std::any_of(body, body + span, reads)))
                return "first() cannot be inside ticks_at_least, ticks_ago, sum_ticks, max_ticks or first, or have one inside it";
            if (const auto error = ValidateInstructionTypes(body, span)) return error;
            vectors.push_back(false);
            index += span;
        } else if (opcode == Opcode::Constant || opcode == Opcode::Scalar || opcode == Opcode::Previous ||
            opcode == Opcode::ConstantVector || opcode == Opcode::Vector || opcode == kStuntPoints ||
            opcode == kCarTriggerDistance || IsLastImprovementSource(opcode)) {
            vectors.push_back(opcode == Opcode::ConstantVector || opcode == Opcode::Vector || opcode == kLastImprovementVector);
        } else if (IsTriggerZone(opcode)) {
            if (opcode != Opcode::TriggerDistance) vectors.push_back(false);
            else if (vectors.empty() || !vectors.back()) return "distance to a shape requires a point";
            vectors.back() = false;
            index += static_cast<std::size_t>(instruction.z);
        } else if (opcode == Opcode::WheelShapeDistance) {
            if (vectors.empty() || !vectors.back()) return "distance to a wheel's geometry requires a point";
            vectors.back() = false;
        } else if (opcode == Opcode::KilometersPerHour || opcode == Opcode::Degrees ||
                   opcode == Opcode::Absolute || opcode == Opcode::SquareRoot || opcode == Opcode::Round) {
            if (vectors.empty() || vectors.back()) return "function requires a finite scalar argument";
        } else {
            if (vectors.size() < 2u) return "operator is missing an operand";
            const bool right = vectors.back();
            vectors.pop_back();
            const bool needsVectors = opcode == Opcode::Distance;
            if (vectors.back() != needsVectors || right != needsVectors)
                return needsVectors ? "distance requires two vectors" : "operator requires scalar operands";
            vectors.back() = false;
        }
        if (vectors.size() > 32u) return "expression exceeds the 32-value stack limit";
    }
    if (vectors.size() != 1u || vectors.front()) return "expression must produce a finite scalar";
    return std::nullopt;
}

std::optional<std::string> ValidateInstructionTypes(
        const std::vector<ConditionInstruction> &instructions) {
    // (first: the reads below rely on it)
    if (!trigger_zone::Whole(instructions.data(), static_cast<std::uint32_t>(instructions.size()),
                [](const ConditionInstruction &i) { return IsTriggerZone(i.opcode); },
                [](const ConditionInstruction &i) { return i.opcode == ConditionOpcode::ConstantVector; }))
        return "invalid box or shape";
    return ValidateInstructionTypes(instructions.data(), instructions.size());
}

double AngleOf(double (*angle)(float, float, float, float), const PhysicsSandboxStateView &state) {
    return angle(state.car.rotationX, state.car.rotationY, state.car.rotationZ, state.car.rotationW);
}

Value Source(PhysicsSandboxCudaConditionValue source,
             const PhysicsSandboxStateView &previous,
             const PhysicsSandboxStateView &current,
             const ConditionExecutionContext &context) {
    const auto vec = [](const forevervalidator::Vector3 &v) { return Value{v.x, v.y, v.z, true}; };
    const auto length = [](const forevervalidator::Vector3 &v) { return std::sqrt(static_cast<double>(v.x)*v.x + static_cast<double>(v.y)*v.y + static_cast<double>(v.z)*v.z); };
    switch (source) {
    case PhysicsSandboxCudaConditionValue::Position: return vec(current.car.position);
    case PhysicsSandboxCudaConditionValue::PreviousPosition: return vec(previous.car.position);
    case PhysicsSandboxCudaConditionValue::Velocity: return vec(current.car.linearSpeed);
    case PhysicsSandboxCudaConditionValue::PreviousVelocity: return vec(previous.car.linearSpeed);
    case PhysicsSandboxCudaConditionValue::LocalVelocity: return vec(current.car.localSpeed);
    case PhysicsSandboxCudaConditionValue::PreviousLocalVelocity: return vec(previous.car.localSpeed);
    case PhysicsSandboxCudaConditionValue::AngularVelocity: return vec(current.car.angularSpeed);
    case PhysicsSandboxCudaConditionValue::PreviousAngularVelocity: return vec(previous.car.angularSpeed);
    case PhysicsSandboxCudaConditionValue::BodyAngularVelocity:
    case PhysicsSandboxCudaConditionValue::PreviousBodyAngularVelocity: {
        const auto &sample = source == PhysicsSandboxCudaConditionValue::BodyAngularVelocity ? current : previous;
        const auto b = forevervalidator::experimental::ProjectBodyAngularVelocity(sample.body, sample.car.angularSpeed);
        return {b.pitch, b.yaw, b.roll, true};
    }
    case PhysicsSandboxCudaConditionValue::Yaw: return {AngleOf(CarYawFromRotation, current)};
    case PhysicsSandboxCudaConditionValue::Pitch: return {AngleOf(CarPitchFromRotation, current)};
    case PhysicsSandboxCudaConditionValue::Roll: return {AngleOf(CarRollFromRotation, current)};
    case PhysicsSandboxCudaConditionValue::PreviousYaw: return {AngleOf(CarYawFromRotation, previous)};
    case PhysicsSandboxCudaConditionValue::PreviousPitch: return {AngleOf(CarPitchFromRotation, previous)};
    case PhysicsSandboxCudaConditionValue::PreviousRoll: return {AngleOf(CarRollFromRotation, previous)};
    case PhysicsSandboxCudaConditionValue::Speed: return {length(current.car.linearSpeed)};
    case PhysicsSandboxCudaConditionValue::PreviousSpeed: return {length(previous.car.linearSpeed)};
    case PhysicsSandboxCudaConditionValue::LocalSpeed: return {length(current.car.localSpeed)};
    case PhysicsSandboxCudaConditionValue::PreviousLocalSpeed: return {length(previous.car.localSpeed)};
    case PhysicsSandboxCudaConditionValue::FreeWheeling: return {current.car.freeWheeling ? 1.0 : 0.0};
    case PhysicsSandboxCudaConditionValue::LateralContact: return {current.car.lateralContact ? 1.0 : 0.0};
    case PhysicsSandboxCudaConditionValue::Sliding: return {current.car.sliding ? 1.0 : 0.0};
    case PhysicsSandboxCudaConditionValue::Gear: return {static_cast<double>(current.car.gear)};
    case PhysicsSandboxCudaConditionValue::Rpm: return {current.car.rpm};
    case PhysicsSandboxCudaConditionValue::TurningRate: return {current.car.turningRate};
    case PhysicsSandboxCudaConditionValue::TurboType: return {static_cast<double>(current.car.turboType)};
    case PhysicsSandboxCudaConditionValue::TurboBoostFactor: return {current.car.turboBoostFactor};
    case PhysicsSandboxCudaConditionValue::Iterations: return {static_cast<double>(context.iterations)};
    case PhysicsSandboxCudaConditionValue::LastImprovementTime: return {context.lastImprovementTimeSeconds};
    case PhysicsSandboxCudaConditionValue::LastRestartTime: return {context.lastRestartTimeSeconds};
    case PhysicsSandboxCudaConditionValue::CurrentTime: return {context.currentTimeSeconds};
    case PhysicsSandboxCudaConditionValue::CompletedLaps: return {static_cast<double>(current.completedLaps)};
    case PhysicsSandboxCudaConditionValue::CheckpointCount:
        // with every pass of the lap line and the finish
        return {static_cast<double>(current.checkpointsCollected) + static_cast<double>(current.completedLaps)};
    case PhysicsSandboxCudaConditionValue::InputSteer: return {static_cast<double>(current.steering) * 65536.0};
    case PhysicsSandboxCudaConditionValue::InputAccelerate: return {current.accelerate};
    case PhysicsSandboxCudaConditionValue::InputBrake: return {current.brake};
    case PhysicsSandboxCudaConditionValue::RaceTime: return {static_cast<double>(current.timeMs) / 1000.0};
    case PhysicsSandboxCudaConditionValue::MapCheckpoints: return {static_cast<double>(current.checkpointsTotal)};
    case PhysicsSandboxCudaConditionValue::MapLaps: return {static_cast<double>(current.totalLaps)};
    case PhysicsSandboxCudaConditionValue::Burnout: return {current.car.burnoutPhase != 0u ? 1.0 : 0.0};
    case PhysicsSandboxCudaConditionValue::BurnoutPhase: return {static_cast<double>(current.car.burnoutPhase)};
    default: break;
    }
    const std::uint32_t raw = static_cast<std::uint32_t>(source);
    const std::uint32_t ground = static_cast<std::uint32_t>(PhysicsSandboxCudaConditionValue::WheelGroundContact0);
    const std::uint32_t sliding = static_cast<std::uint32_t>(PhysicsSandboxCudaConditionValue::WheelSliding0);
    const std::uint32_t surface = static_cast<std::uint32_t>(PhysicsSandboxCudaConditionValue::WheelSurface0);
    if (raw >= ground && raw < ground + 4u) return {current.car.wheelContact[raw-ground] ? 1.0 : 0.0};
    if (raw >= sliding && raw < sliding + 4u) return {current.car.wheelSliding[raw-sliding] ? 1.0 : 0.0};
    if (raw >= surface && raw < surface + 4u) return {static_cast<double>(current.car.wheelSurface[raw-surface])};
    return {};
}

}  // namespace

std::optional<std::string> ValidateConditionInstructionTypes(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions) {
    for (const auto &i : instructions) {
        if (IsTriggerZone(i.opcode) || i.opcode == ConditionOpcode::FirstTick)
            return "first, entry_time and entry_speed are only for Custom targets";
        if (!IsLastImprovementSource(i.opcode)) continue;
        // The evaluator's generic source enum includes map and engine clock
        // values; those are not accepted-car reads in the source language.
        const auto &symbols = ConditionSymbols();
        if (std::none_of(symbols.begin(), symbols.end(), [&](const auto &symbol) {
                return symbol.lastImprovement && symbol.value == i.value &&
                       (symbol.type == "vector") == (i.opcode == kLastImprovementVector) &&
                       i.x == static_cast<double>(symbol.component);
            })) return "invalid accepted-car source or component";
    }
    return ValidateInstructionTypes(instructions);
}

// The values an evaluation holds: an instruction adds one at most, and more
// than 32 end it. Judged every tick, so without memory of its own.
class ValueStack {
public:
    ValueStack() noexcept {}
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0u; }
    Value &back() { return values_[size_ - 1u]; }
    const Value &operator[](std::size_t index) const { return values_[index]; }
    void push_back(const Value &value) { ::new (static_cast<void *>(&values_[size_++])) Value(value); }
    // A number alone, written where it stays: one made elsewhere and copied
    // from there as a whole is read before its parts have arrived.
    void push_number(double number) {
        Value &value = *::new (static_cast<void *>(&values_[size_++])) Value;
        value.x = number;
    }
    void pop_back() { --size_; }

private:
    std::size_t size_ = 0u;
    union {
        Value values_[33];
    };
};
static_assert(std::is_trivially_copyable<Value>::value && std::is_trivially_destructible<Value>::value,
              "ValueStack drops its values");

std::optional<bool> Compare(PhysicsSandboxCudaConditionOpcode opcode, double left, double right) {
    switch (opcode) {
    case PhysicsSandboxCudaConditionOpcode::Greater: return left > right;
    case PhysicsSandboxCudaConditionOpcode::Less: return left < right;
    case PhysicsSandboxCudaConditionOpcode::GreaterOrEqual: return left >= right;
    case PhysicsSandboxCudaConditionOpcode::LessOrEqual: return left <= right;
    case PhysicsSandboxCudaConditionOpcode::Equal: return left == right;
    case PhysicsSandboxCudaConditionOpcode::NotEqual: return left != right;
    default: return std::nullopt;
    }
}

// The last two values into one. (Number by number: a whole value cannot be
// read quickly right after its numbers were written.)
inline void Operate(PhysicsSandboxCudaConditionOpcode opcode, ValueStack &stack) {
    const double right = stack.back().x;
    stack.pop_back();
    Value &value = stack.back();
    const double left = value.x;
    const auto answers = [&value](bool holds) {
        value.x = holds ? 1.0 : 0.0;
        value.y = value.z = 0.0;
        value.vector = false;
    };
    const auto becomes = [&value](double number) {
        value.x = number;
        value.y = value.z = 0.0;
        value.vector = false;
    };
    switch (opcode) {
    case PhysicsSandboxCudaConditionOpcode::Add: value.x = left + right; break;
    case PhysicsSandboxCudaConditionOpcode::Subtract: value.x = left - right; break;
    case PhysicsSandboxCudaConditionOpcode::Multiply: value.x = left * right; break;
    case PhysicsSandboxCudaConditionOpcode::Divide: value.x = right == 0.0 ? 0.0 : left / right; break;
    case PhysicsSandboxCudaConditionOpcode::Greater: answers(left > right); break;
    case PhysicsSandboxCudaConditionOpcode::Less: answers(left < right); break;
    case PhysicsSandboxCudaConditionOpcode::GreaterOrEqual: answers(left >= right); break;
    case PhysicsSandboxCudaConditionOpcode::LessOrEqual: answers(left <= right); break;
    case PhysicsSandboxCudaConditionOpcode::Equal: answers(left == right); break;
    case PhysicsSandboxCudaConditionOpcode::NotEqual: answers(left != right); break;
    case PhysicsSandboxCudaConditionOpcode::LogicalAnd: answers(left != 0.0 && right != 0.0); break;
    case PhysicsSandboxCudaConditionOpcode::LogicalOr: answers(left != 0.0 || right != 0.0); break;
    case PhysicsSandboxCudaConditionOpcode::Minimum: becomes(right < left ? right : left); break;
    case PhysicsSandboxCudaConditionOpcode::Maximum: becomes(right > left ? right : left); break;
    default: break;
    }
}

std::optional<Value> EvaluateRange(
        const ConditionInstruction *instructions, std::size_t instructionCount,
        const PhysicsSandboxStateView &previous,
        const PhysicsSandboxStateView &current,
        const ConditionExecutionContext &context,
        const CarTriggerDistances *carTriggerDistances,
        const TemporalHistory *history = nullptr, TemporalSlots slots = {}) {
    ValueStack stack;
    for (std::size_t index = 0u; index < instructionCount; ++index) {
        const auto &instruction = instructions[index];
        // Most instructions are one of these.
        switch (instruction.opcode) {
        case PhysicsSandboxCudaConditionOpcode::Constant:
            stack.push_number(instruction.x);
            if (stack.size() > 32u) return std::nullopt;
            continue;
        case PhysicsSandboxCudaConditionOpcode::Scalar: {
            const Value value = Source(instruction.value, previous, current, context);
            const int component = value.vector ? static_cast<int>(instruction.x) : 1;
            double number = component == 1 ? value.x : component == 2 ? value.y : component == 3 ? value.z : 0.0;
            if (stack.size() > 30u) {
                stack.push_number(number);
                if (stack.size() > 32u) return std::nullopt;
                continue;
            }
            // Mostly it is compared with a constant at once, and that is one
            // of several that all have to hold.
            const auto next = [&](std::size_t ahead) {
                return index + ahead < instructionCount ? instructions[index + ahead].opcode
                                                        : PhysicsSandboxCudaConditionOpcode::Scalar;
            };
            if (next(1u) == PhysicsSandboxCudaConditionOpcode::KilometersPerHour) {
                number *= 3.6;
                ++index;
            }
            if (next(1u) == PhysicsSandboxCudaConditionOpcode::Constant) {
                if (const std::optional<bool> holds = Compare(next(2u), number, instructions[index + 1u].x)) {
                    number = *holds ? 1.0 : 0.0;
                    index += 2u;
                    if (next(1u) == PhysicsSandboxCudaConditionOpcode::LogicalAnd && !stack.empty()) {
                        Value &before = stack.back();
                        before.x = before.x != 0.0 && *holds ? 1.0 : 0.0;
                        before.y = before.z = 0.0;
                        before.vector = false;
                        ++index;
                        continue;
                    }
                }
            }
            stack.push_number(number);
            continue;
        }
        case PhysicsSandboxCudaConditionOpcode::Add:
        case PhysicsSandboxCudaConditionOpcode::Subtract:
        case PhysicsSandboxCudaConditionOpcode::Multiply:
        case PhysicsSandboxCudaConditionOpcode::Divide:
        case PhysicsSandboxCudaConditionOpcode::Greater:
        case PhysicsSandboxCudaConditionOpcode::Less:
        case PhysicsSandboxCudaConditionOpcode::GreaterOrEqual:
        case PhysicsSandboxCudaConditionOpcode::LessOrEqual:
        case PhysicsSandboxCudaConditionOpcode::Equal:
        case PhysicsSandboxCudaConditionOpcode::NotEqual:
        case PhysicsSandboxCudaConditionOpcode::LogicalAnd:
        case PhysicsSandboxCudaConditionOpcode::LogicalOr:
        case PhysicsSandboxCudaConditionOpcode::Minimum:
        case PhysicsSandboxCudaConditionOpcode::Maximum:
            if (stack.size() < 2u) return std::nullopt;
            Operate(instruction.opcode, stack);
            continue;
        default: break;
        }
        if (IsTemporal(instruction.opcode)) {
            if (!ValidTemporalOperands(instruction, instructionCount - index - 1u) || stack.size() >= 32u)
                return std::nullopt;
            if (history == nullptr) return std::nullopt;
            const auto width = static_cast<std::uint32_t>(instruction.x);
            if (instruction.opcode == ConditionOpcode::TicksAtLeast) {
                const auto answer = history->ticks.AtLeast(slots.count++, width, static_cast<std::uint32_t>(instruction.y));
                if (!answer.known) return std::nullopt;
                stack.push_back({answer.holds ? 1.0 : 0.0});
            } else if (instruction.opcode == ConditionOpcode::FirstTick) {
                stack.push_back({history->ticks.First(slots.count++) ? 1.0 : 0.0});
            } else {
                const auto &values = history->scalars;
                const auto channel = slots.scalar++;
                const auto answer = instruction.opcode == ConditionOpcode::TickAgo ? values.Ago(channel, width)
                                  : instruction.opcode == ConditionOpcode::SumTicks ? values.Sum(channel, width)
                                                                                   : values.Maximum(channel, width);
                if (!answer.known) return std::nullopt;
                stack.push_back({answer.value});
            }
            // (its body was judged when the tick was recorded)
            for (const auto end = index + static_cast<std::size_t>(instruction.z); index < end;)
                slots.Skip(instructions[++index].opcode);
            continue;
        }
        if (instruction.opcode == kLastImprovementRule) {
            // The whole line depends on a reference. There isn't one until
            // the independent target/rules have picked the base's score.
            if (context.seedLastImprovement) {
                if (!TemporalOperand(instruction.x, 1, static_cast<double>(instructionCount - index - 1u)))
                    return std::nullopt;
                stack.push_back({1.0});
                const auto end = index + static_cast<std::size_t>(instruction.x);
                while (index < end) slots.Skip(instructions[++index].opcode);
            }
            continue;
        }
        if (IsTriggerZone(instruction.opcode)) {
            // (the GPU's TriggerZoneValue; ValidateInstructionTypes checked its numbers)
            const auto *const zone = trigger_zone::Zone(&instruction);
            if (instruction.opcode == ConditionOpcode::TriggerDistance) {
                if (stack.empty() || !stack.back().vector) return std::nullopt;
                const Value point = stack.back();
                stack.back() = {trigger_zone::Distance(zone, {point.x, point.y, point.z})};
            } else {
                const auto point = [](const forevervalidator::Vector3 &value) {
                    return trigger_zone::Point{value.x, value.y, value.z};
                };
                double fraction = 0.0, value = 0.0;
                if (trigger_zone::Enters(zone, point(previous.car.position), point(current.car.position), &fraction))
                    value = instruction.opcode == ConditionOpcode::TriggerEntryTime
                            ? trigger_zone::EntrySeconds(static_cast<double>(current.timeMs), fraction)
                            : trigger_zone::EntrySpeed(point(previous.car.linearSpeed), point(current.car.linearSpeed), fraction);
                stack.push_back({value});
            }
            index += static_cast<std::size_t>(instruction.z);
        } else if (IsCarTriggerDistance(instruction)) {
            if (carTriggerDistances == nullptr) return std::nullopt;
            // Mostly it is compared with a number at once: how far above that
            // it is says nothing then.
            const auto next = [&](std::size_t ahead) {
                return index + ahead < instructionCount ? instructions[index + ahead].opcode : ConditionOpcode::Scalar;
            };
            double enough = std::numeric_limits<double>::infinity();
            if (next(1u) == ConditionOpcode::Constant && Compare(next(2u), 0.0, 0.0)) enough = instructions[index + 1u].x;
            else if (!stack.empty() && !stack.back().vector && Compare(next(1u), 0.0, 0.0)) enough = stack.back().x;
            const auto distance = carTriggerDistances->Measure(static_cast<int>(instruction.x), current, enough);
            if (!distance) return std::nullopt;
            stack.push_back({*distance});
        } else if (instruction.opcode == kStuntPoints) {
            // An ordinary track has no points, distinct from a real Stunts
            // score of zero. Don't let !=, negation, or arithmetic turn an
            // unavailable score into a valid tick.
            if (!current.stuntsScore) return std::nullopt;
            stack.push_back({static_cast<double>(*current.stuntsScore)});
        } else if (instruction.opcode == PhysicsSandboxCudaConditionOpcode::ConstantVector) stack.push_back({instruction.x,instruction.y,instruction.z,true});
        else if (instruction.opcode == PhysicsSandboxCudaConditionOpcode::Vector ||
                 IsLastImprovementSource(instruction.opcode)) {
            const bool accepted = IsLastImprovementSource(instruction.opcode);
            Value value;
            if (accepted && context.lastImprovementNativeReadings) {
                const auto &readings = *context.lastImprovementNativeReadings;
                const auto it = std::find_if(readings.begin(), readings.end(), [&](const auto &reading) {
                    return reading.source == instruction.value;
                });
                if (it == readings.end()) return std::nullopt;
                const auto &native = it->value;
                if ((instruction.opcode == kLastImprovementVector && !native.vector) ||
                    !std::isfinite(native.x) ||
                    (native.vector && (!std::isfinite(native.y) || !std::isfinite(native.z))))
                    return std::nullopt;
                value = {native.x, native.y, native.z, native.vector};
            } else if (accepted) {
                if (!context.lastImprovementState) return std::nullopt;
                value = Source(instruction.value, *context.lastImprovementState,
                               *context.lastImprovementState, context);
            } else {
                value = Source(instruction.value, previous, current, context);
            }
            if (instruction.opcode == kLastImprovementScalar && value.vector) {
                const int component = static_cast<int>(instruction.x);
                value = {component == 1 ? value.x : component == 2 ? value.y : component == 3 ? value.z : 0.0};
            }
            stack.push_back(value);
        } else if (instruction.opcode == PhysicsSandboxCudaConditionOpcode::Previous) {
            // (the value as the previous tick left it: the GPU reads it before the tick's step)
            const Value value = Source(instruction.value, previous, previous, context);
            if (value.vector) return std::nullopt;
            stack.push_back(value);
        } else if (instruction.opcode == PhysicsSandboxCudaConditionOpcode::KilometersPerHour || instruction.opcode == PhysicsSandboxCudaConditionOpcode::Degrees) {
            if (stack.empty() || stack.back().vector) return std::nullopt;
            stack.back().x *= instruction.opcode == PhysicsSandboxCudaConditionOpcode::KilometersPerHour ? 3.6 : 57.29577951308232;
        } else if (instruction.opcode == PhysicsSandboxCudaConditionOpcode::WheelShapeDistance) {
            // (the GPU's WheelShapeDistance: the shape where the tick left it)
            const auto wheel = static_cast<std::uint32_t>(instruction.value) -
                    static_cast<std::uint32_t>(PhysicsSandboxCudaConditionValue::WheelShape0);
            if (stack.empty() || !stack.back().vector || wheel >= current.wheelShapes.size()) return std::nullopt;
            const auto &shape = current.wheelShapes[wheel];
            if (!(shape.radii.x > 0.0f) || !(shape.radii.y > 0.0f) || !(shape.radii.z > 0.0f)) return std::nullopt;
            const auto flat = [](const forevervalidator::experimental::PhysicsSandboxTransform &transform, float *out) {
                const forevervalidator::Vector3 parts[4] = {transform.basisX, transform.basisY, transform.basisZ,
                                                            transform.translation};
                for (int i = 0; i < 4; ++i) {
                    out[3 * i] = parts[i].x;
                    out[3 * i + 1] = parts[i].y;
                    out[3 * i + 2] = parts[i].z;
                }
            };
            float body[12], onBody[12];
            flat(current.body, body);
            flat(shape.onBody, onBody);
            const Value point = stack.back();
            stack.back() = {forevervalidator::experimental::WheelShapeDistance(
                    body, onBody, shape.radii.x, shape.radii.y, shape.radii.z, point.x, point.y, point.z)};
        } else if (instruction.opcode == PhysicsSandboxCudaConditionOpcode::Absolute ||
                   instruction.opcode == PhysicsSandboxCudaConditionOpcode::SquareRoot ||
                   instruction.opcode == PhysicsSandboxCudaConditionOpcode::Round) {
            if (stack.empty() || stack.back().vector) return std::nullopt;
            double &x = stack.back().x;
            x = instruction.opcode == PhysicsSandboxCudaConditionOpcode::Absolute ? std::fabs(x)
                : instruction.opcode == PhysicsSandboxCudaConditionOpcode::SquareRoot ? std::sqrt(x)
                                                                                      : std::round(x);
        } else {
            if (instruction.opcode != PhysicsSandboxCudaConditionOpcode::Distance || stack.size() < 2u) return std::nullopt;
            const Value right = stack.back(); stack.pop_back(); Value &left = stack.back();
            left = {std::sqrt((left.x-right.x)*(left.x-right.x)+(left.y-right.y)*(left.y-right.y)+(left.z-right.z)*(left.z-right.z))};
        }
        if (stack.size() > 32u) return std::nullopt;
    }
    if (stack.size() != 1u || stack[0].vector ||
        !std::isfinite(stack[0].x)) {
        return std::nullopt;
    }
    return stack[0];
}

namespace {
std::optional<Value> EvaluateInstructions(
        const std::vector<ConditionInstruction> &instructions,
        const PhysicsSandboxStateView &previous, const PhysicsSandboxStateView &current,
        const ConditionExecutionContext &context, const CarTriggerDistances *geometry,
        const TemporalHistory *history = nullptr, TemporalSlots slots = {}) {
    return EvaluateRange(instructions.data(), instructions.size(), previous, current, context,
                         geometry, history, slots);
}

// The tick's answers and values of a program's reads, from its last read to its
// first: one inside another is there when the outer one's body is judged.
// Returns the places after the program's.
TemporalSlots AdvanceTemporalRange(const std::vector<ConditionInstruction> &instructions,
        const PhysicsSandboxStateView &previous, const PhysicsSandboxStateView &current,
        const ConditionExecutionContext &context, const CarTriggerDistances *geometry,
        TemporalHistory &history, TemporalSlots slots = {}) {
    for (const auto &instruction : instructions) slots.Skip(instruction.opcode);
    const auto after = slots;
    for (std::size_t index = instructions.size(); index-- > 0u;) {
        const auto &instruction = instructions[index];
        if (!IsTemporal(instruction.opcode)) continue;
        const auto inside = slots;
        slots.SkipBack(instruction.opcode);
        std::optional<Value> value;
        if (ValidTemporalOperands(instruction, instructions.size() - index - 1u))
            value = EvaluateRange(instructions.data() + index + 1u, static_cast<std::size_t>(instruction.z), previous,
                                  current, context, geometry, &history, inside);
        if (instruction.opcode == ConditionOpcode::TicksAtLeast)
            history.ticks.Record(slots.count, value.has_value(), value && value->x != 0.0);
        else if (instruction.opcode == ConditionOpcode::FirstTick)
            history.ticks.RecordFirst(slots.count, value && value->x != 0.0);
        else
            history.scalars.Record(slots.scalar, value.has_value(), value ? value->x : 0.0);
    }
    return after;
}

// How many ticks a program looks at, the current one included (0: it has no
// read): a read inside another one looks that much further back.
std::uint32_t LookBackTicks(const ConditionInstruction *instructions, std::size_t count) {
    std::uint32_t longest = 0u;
    for (std::size_t index = 0u; index < count; ++index) {
        const auto &instruction = instructions[index];
        if (!IsTemporal(instruction.opcode)) continue;
        if (!ValidTemporalOperands(instruction, count - index - 1u)) return longest;
        const auto span = static_cast<std::size_t>(instruction.z);
        const auto inner = LookBackTicks(instructions + index + 1u, span);
        longest = std::max(longest, static_cast<std::uint32_t>(instruction.y) + (inner == 0u ? 0u : inner - 1u));
        index += span;
    }
    return longest;
}
}  // namespace

std::uint32_t CountTemporalPredicates(const std::vector<ConditionInstruction> &instructions) {
    return static_cast<std::uint32_t>(std::count_if(instructions.begin(), instructions.end(),
        [](const auto &i) { return IsTemporal(i.opcode); }));
}

std::uint32_t CountTemporalScalars(const std::vector<ConditionInstruction> &instructions) {
    return static_cast<std::uint32_t>(std::count_if(instructions.begin(), instructions.end(),
        [](const auto &i) { return IsTemporalScalar(i.opcode); }));
}

bool ConditionProgram::RefreshTemporalMetadata() {
    const auto longest = [](const std::vector<ConditionInstruction> &instructions) {
        return LookBackTicks(instructions.data(), instructions.size());
    };
    temporalCount_ = CountTemporalPredicates(cuda.instructions);
    temporalScalarCount_ = CountTemporalScalars(cuda.instructions);
    temporalPlainLength_ = longest(cuda.instructions);
    if (cuda.windows.size() > PhysicsSandboxCudaMaximumConditionWindows) return false;
    for (std::size_t index = 0; index < cuda.windows.size(); ++index) {
        const auto &window = cuda.windows[index];
        temporalCount_ += CountTemporalPredicates(window.instructions);
        temporalScalarCount_ += CountTemporalScalars(window.instructions);
        temporalWindowLengths_[index] = longest(window.instructions);
    }
    return temporalCount_ <= kMaximumTemporalPredicates;
}

std::int64_t ConditionProgram::FirstTemporalScoringTickMs(std::int64_t startMs, std::uint32_t tickDurationMs) const {
    if (temporalPlainLength_ == 0u) return startMs;
    return std::max<std::int64_t>(tickDurationMs,
            startMs - static_cast<std::int64_t>(temporalPlainLength_ - 1u) * tickDurationMs);
}

bool ConditionProgram::Evaluate(
        const PhysicsSandboxStateView &previous,
        const PhysicsSandboxStateView &current,
        const ConditionExecutionContext &context) const {
    if (cuda.instructions.empty()) return true;
    const auto value = EvaluateInstructions(
            cuda.instructions, previous, current, context, carTriggerDistances_.get());
    return value && value->x != 0.0;
}

bool ConditionProgram::UsesLastImprovementState() const {
    return HasLastImprovementSource(cuda.instructions) ||
           std::any_of(cuda.windows.begin(), cuda.windows.end(), [](const auto &window) {
               return HasLastImprovementSource(window.instructions);
           });
}

std::vector<PhysicsSandboxCudaConditionValue> ConditionProgram::LastImprovementReads() const {
    std::vector<PhysicsSandboxCudaConditionValue> result;
    for (const auto &instruction : cuda.instructions) {
        if (IsLastImprovementSource(instruction.opcode) &&
            std::find(result.begin(), result.end(), instruction.value) == result.end()) {
            result.push_back(instruction.value);
        }
    }
    return result;
}

std::vector<NativeConditionReading> ConditionProgram::ReadLastImprovementState(
        const PhysicsSandboxStateView &acceptedScoringTick) const {
    const auto fields = LastImprovementReads();
    std::vector<NativeConditionReading> result;
    result.reserve(fields.size());
    const ConditionExecutionContext context{};
    for (const auto field : fields) {
        // Use the CPU judge's existing current-tick reader without re-deriving
        // wheel, quaternion, burnout or velocity semantics in the transport.
        const auto v = Source(field, acceptedScoringTick, acceptedScoringTick, context);
        if (!std::isfinite(v.x) || (v.vector && (!std::isfinite(v.y) || !std::isfinite(v.z))))
            throw std::invalid_argument("The accepted CPU scoring tick has a non-finite car reading.");
        result.push_back({field, {v.x, v.y, v.z, v.vector}});
    }
    return result;
}

std::optional<PhysicsSandboxCudaConditionProgram> ConditionProgram::BakeLastImprovementReferences(
        const std::vector<NativeConditionReading> *accepted) const {
    // The grammar only permits accepted-car reads in ordinary rules. A
    // malformed saved/decoded program must not pass those opcodes to compute.
    if (std::any_of(cuda.windows.begin(), cuda.windows.end(), [](const auto &window) {
            return HasLastImprovementSource(window.instructions);
        })) return std::nullopt;
    const auto reads = LastImprovementReads();
    if (accepted && (accepted->size() != reads.size() ||
        !std::equal(reads.begin(), reads.end(), accepted->begin(),
                    [](auto wanted, const auto &received) { return wanted == received.source; })))
        return std::nullopt;

    auto bound = cuda;
    bound.instructions.clear();
    bound.instructions.reserve(cuda.instructions.size());
    std::size_t dependentThrough = 0u;  // exclusive
    for (std::size_t index = 0u; index < cuda.instructions.size(); ++index) {
        const auto &instruction = cuda.instructions[index];
        if (instruction.opcode == kLastImprovementRule) {
            const double n = instruction.x;
            const auto remaining = cuda.instructions.size() - index - 1u;
            if (index < dependentThrough || !(n >= 1.0 && n <= static_cast<double>(remaining)) ||
                n != std::trunc(n)) return std::nullopt;
            dependentThrough = index + 1u + static_cast<std::size_t>(n);
            const auto first = cuda.instructions.begin() + static_cast<std::ptrdiff_t>(index + 1u);
            const auto end = cuda.instructions.begin() + static_cast<std::ptrdiff_t>(dependentThrough);
            const auto read = [](const auto &op) { return IsLastImprovementSource(op.opcode); };
            const auto nested = [](const auto &op) { return op.opcode == kLastImprovementRule; };
            if (std::none_of(first, end, read) || std::any_of(first, end, nested)) return std::nullopt;
            if (!accepted) {
                bound.instructions.push_back({ConditionOpcode::Constant, {}, 1.0});
                index = dependentThrough - 1u;
            }
            continue;
        }
        if (!IsLastImprovementSource(instruction.opcode)) {
            bound.instructions.push_back(instruction);
            continue;
        }
        if (!accepted || index >= dependentThrough) return std::nullopt;
        const auto it = std::find(reads.begin(), reads.end(), instruction.value);
        if (it == reads.end()) return std::nullopt;
        ConditionVariable value = (*accepted)[static_cast<std::size_t>(it - reads.begin())].value;
        const bool vector = instruction.opcode == kLastImprovementVector;
        if (vector && !value.vector) return std::nullopt;
        if (!vector && value.vector) {
            if (instruction.x == 2.0) value.x = value.y;
            else if (instruction.x == 3.0) value.x = value.z;
            else if (instruction.x != 1.0) return std::nullopt;
        }
        if (!std::isfinite(value.x) ||
            (vector && (!std::isfinite(value.y) || !std::isfinite(value.z))))
            return std::nullopt;
        bound.instructions.push_back({vector ? ConditionOpcode::ConstantVector : ConditionOpcode::Constant,
                                      {}, value.x, vector ? value.y : 0.0, vector ? value.z : 0.0});
    }
    if (ValidateInstructionTypes(bound.instructions)) return std::nullopt;
    return bound;
}

bool UsesStuntPoints(const std::vector<PhysicsSandboxCudaConditionInstruction> &instructions) {
    return std::any_of(instructions.begin(), instructions.end(), [](const auto &instruction) {
        return instruction.opcode == kStuntPoints;
    });
}

bool ConditionProgram::UsesStuntPoints() const {
    return forevertas::UsesStuntPoints(cuda.instructions) ||
           std::any_of(cuda.windows.begin(), cuda.windows.end(), [](const auto &window) {
               return forevertas::UsesStuntPoints(window.instructions);
           });
}

bool UsesCarTriggerDistance(const std::vector<PhysicsSandboxCudaConditionInstruction> &instructions) {
    return std::any_of(instructions.begin(), instructions.end(), IsCarTriggerDistance);
}

std::optional<int> CarTriggerDistanceSlot(const PhysicsSandboxCudaConditionInstruction &instruction) {
    return IsCarTriggerDistance(instruction) ? std::optional<int>(static_cast<int>(instruction.x)) : std::nullopt;
}

bool ConditionProgram::UsesCarTriggerDistance() const {
    return forevertas::UsesCarTriggerDistance(cuda.instructions) ||
           std::any_of(cuda.windows.begin(), cuda.windows.end(), [](const auto &window) {
               return forevertas::UsesCarTriggerDistance(window.instructions);
           });
}

void ConditionProgram::BindCarTriggerDistances(
        std::shared_ptr<const CarTriggerDistances> geometry, bool strict) {
    if (strict) {
        CheckCarTriggerDistances(cuda.instructions, geometry.get());
        for (const auto &window : cuda.windows)
            CheckCarTriggerDistances(window.instructions, geometry.get());
    }
    carTriggerDistances_ = std::move(geometry);
}

bool UsesSearchClock(const std::vector<PhysicsSandboxCudaConditionInstruction>& instructions) {
    using Value = PhysicsSandboxCudaConditionValue;
    return std::any_of(instructions.begin(),instructions.end(),[](const auto &op){
        return (op.opcode == ConditionOpcode::Scalar || op.opcode == ConditionOpcode::Previous) &&
               (op.value == Value::CurrentTime || op.value == Value::LastImprovementTime || op.value == Value::LastRestartTime);
    });
}
bool ConditionProgram::UsesSearchClock() const {
    return forevertas::UsesSearchClock(cuda.instructions) ||
           std::any_of(cuda.windows.begin(),cuda.windows.end(),[](const auto &w){return forevertas::UsesSearchClock(w.instructions);});
}

bool UsesAttemptNumber(const std::vector<PhysicsSandboxCudaConditionInstruction> &instructions) {
    return std::any_of(instructions.begin(), instructions.end(), [](const auto &op) {
        return (op.opcode == ConditionOpcode::Scalar || op.opcode == ConditionOpcode::Previous) &&
               op.value == PhysicsSandboxCudaConditionValue::Iterations;
    });
}
bool ConditionProgram::UsesAttemptNumber() const {
    return forevertas::UsesAttemptNumber(cuda.instructions) ||
           std::any_of(cuda.windows.begin(), cuda.windows.end(),
                       [](const auto &window) { return forevertas::UsesAttemptNumber(window.instructions); });
}
// What PhysicsSandboxTicks::Read puts into a state after KeepCarCondition only.
static bool ReadsCarCondition(const PhysicsSandboxCudaConditionInstruction &op) {
    using Value = PhysicsSandboxCudaConditionValue;
    if (op.opcode == kStuntPoints) return true;
    if (op.opcode != ConditionOpcode::Scalar && op.opcode != ConditionOpcode::Vector &&
        op.opcode != ConditionOpcode::Previous) return false;
    switch (op.value) {
    case Value::FreeWheeling:
    case Value::LateralContact:
    case Value::Sliding:
    case Value::Gear:
    case Value::Rpm:
    case Value::TurningRate:
    case Value::TurboType:
    case Value::TurboBoostFactor:
    case Value::Burnout:
    case Value::BurnoutPhase:
        return true;
    default:
        break;
    }
    const auto isWheel = [&](Value first) {
        const auto raw = static_cast<std::uint32_t>(op.value), from = static_cast<std::uint32_t>(first);
        return raw >= from && raw < from + 4u;
    };
    return isWheel(Value::WheelGroundContact0) || isWheel(Value::WheelSliding0) || isWheel(Value::WheelSurface0);
}
// The same after KeepWheelShapes.
static bool ReadsWheelShapes(const PhysicsSandboxCudaConditionInstruction &op) {
    return op.opcode == ConditionOpcode::WheelShapeDistance || IsCarTriggerDistance(op);
}
bool ReadsDriveOnly(const std::vector<PhysicsSandboxCudaConditionInstruction> &instructions) {
    return std::all_of(instructions.begin(), instructions.end(), [](const auto &op) {
        using Value = PhysicsSandboxCudaConditionValue;
        if (ReadsWheelShapes(op)) return true;
        if (op.opcode != ConditionOpcode::Scalar && op.opcode != ConditionOpcode::Vector &&
            op.opcode != ConditionOpcode::Previous) return true;
        switch (op.value) {
        case Value::Position:
        case Value::PreviousPosition:
        case Value::Velocity:
        case Value::PreviousVelocity:
        case Value::LocalVelocity:
        case Value::PreviousLocalVelocity:
        case Value::AngularVelocity:
        case Value::PreviousAngularVelocity:
        case Value::BodyAngularVelocity:
        case Value::PreviousBodyAngularVelocity:
        case Value::Yaw:
        case Value::Pitch:
        case Value::Roll:
        case Value::PreviousYaw:
        case Value::PreviousPitch:
        case Value::PreviousRoll:
        case Value::Speed:
        case Value::PreviousSpeed:
        case Value::LocalSpeed:
        case Value::PreviousLocalSpeed:
        case Value::CompletedLaps:
        case Value::CheckpointCount:
        case Value::InputSteer:
        case Value::InputAccelerate:
        case Value::InputBrake:
        case Value::RaceTime:
        case Value::MapCheckpoints:
        case Value::MapLaps:
            return true;
        default:
            return ReadsCarCondition(op);
        }
    });
}
bool ReadsCarCondition(const std::vector<PhysicsSandboxCudaConditionInstruction> &instructions) {
    return std::any_of(instructions.begin(), instructions.end(), [](const auto &op) { return ReadsCarCondition(op); });
}
bool ConditionProgram::ReadsCarCondition() const {
    return forevertas::ReadsCarCondition(cuda.instructions) ||
           std::any_of(cuda.windows.begin(), cuda.windows.end(),
                       [](const auto &window) { return forevertas::ReadsCarCondition(window.instructions); });
}
bool ReadsWheelShapes(const std::vector<PhysicsSandboxCudaConditionInstruction> &instructions) {
    return std::any_of(instructions.begin(), instructions.end(), [](const auto &op) { return ReadsWheelShapes(op); });
}
bool ConditionProgram::ReadsWheelShapes() const {
    return forevertas::ReadsWheelShapes(cuda.instructions) ||
           std::any_of(cuda.windows.begin(), cuda.windows.end(),
                       [](const auto &window) { return forevertas::ReadsWheelShapes(window.instructions); });
}
bool ConditionProgram::ReadsDriveOnly() const {
    return forevertas::ReadsDriveOnly(cuda.instructions) &&
           std::all_of(cuda.windows.begin(), cuda.windows.end(),
                       [](const auto &window) { return forevertas::ReadsDriveOnly(window.instructions); });
}
bool ConditionProgram::WindowsUseAttemptContext() const {
    using Value = PhysicsSandboxCudaConditionValue;
    return std::any_of(cuda.windows.begin(), cuda.windows.end(), [](const auto &window) {
        return std::any_of(window.instructions.begin(), window.instructions.end(), [](const auto &instruction) {
            if (instruction.opcode != ConditionOpcode::Scalar &&
                instruction.opcode != ConditionOpcode::Previous) return false;
            switch (instruction.value) {
            case Value::Iterations:
            case Value::LastImprovementTime:
            case Value::LastRestartTime:
            case Value::CurrentTime:
                return true;
            default:
                return false;
            }
        });
    });
}

std::int64_t ConditionProgram::FirstWindowTickMs(std::uint32_t tickDurationMs) const {
    std::int64_t first = std::numeric_limits<std::int64_t>::max();
    for (std::size_t index = 0; index < cuda.windows.size(); ++index) {
        const auto &window = cuda.windows[index];
        auto start = ((window.fromMs + tickDurationMs - 1) / tickDurationMs) * tickDurationMs;
        if (index < PhysicsSandboxCudaMaximumConditionWindows && temporalWindowLengths_[index] != 0u)
            start -= static_cast<std::int64_t>(temporalWindowLengths_[index] - 1u) * tickDurationMs;
        first = std::min(first, std::max<std::int64_t>(tickDurationMs, start));
    }
    return first;
}

std::int64_t ConditionProgram::WindowsEndMs() const {
    std::int64_t end = 0;
    for (const auto &window : cuda.windows) end = std::max(end, window.toMs);
    return end;
}

bool ConditionProgram::Tick(const PhysicsSandboxStateView &previous, const PhysicsSandboxStateView &current,
                            const ConditionExecutionContext &context, ConditionWindowState &state) const {
    const auto time = static_cast<std::int64_t>(current.timeMs);
    TemporalSlots slots;
    const auto temporalCount = TemporalPredicateCount();
    TemporalHistory *history = nullptr;
    if (temporalCount > kMaximumTemporalPredicates) return false;
    if (temporalCount != 0u) {
        if (state.history.empty()) state.history.emplace_back();
        history = &state.history.front();
        history->Begin(time, kTemporalPhysicsTickMs, temporalCount - temporalScalarCount_, temporalScalarCount_);
        slots = AdvanceTemporalRange(cuda.instructions, previous, current, context,
                                    carTriggerDistances_.get(), *history);
        auto advanceSlots = slots;
        for (const auto &window : cuda.windows)
            advanceSlots = AdvanceTemporalRange(window.instructions, previous, current,
                       context, carTriggerDistances_.get(), *history, advanceSlots);
    }
    for (std::size_t index = 0; index < cuda.windows.size() && !state.failed; ++index) {
        const auto &window = cuda.windows[index];
        const std::uint32_t bit = 1u << index;
        const auto windowSlots = slots;
        if (temporalCount != 0u) {
            for (const auto &instruction : window.instructions) slots.Skip(instruction.opcode);
        }
        if (window.once && (state.met & bit) != 0u) continue;
        if (time >= window.fromMs && time <= window.toMs) {
            const auto value = EvaluateInstructions(
                    window.instructions, previous, current, context, carTriggerDistances_.get(),
                    history, windowSlots);
            const bool holds = value && value->x != 0.0;
            if (window.once && holds) state.met |= bit;
            if (!window.once && !holds) state.failed = true;
        } else if (window.once && time > window.toMs) {
            state.failed = true;   // (its window is over, unmet)
        }
    }
    if (state.failed) return false;
    if (temporalCount == 0u) return Evaluate(previous, current, context);
    if (cuda.instructions.empty()) return true;
    const auto value = EvaluateInstructions(cuda.instructions, previous, current, context,
                                             carTriggerDistances_.get(), history);
    return value && value->x != 0.0;
}

bool ConditionProgram::Met(const ConditionWindowState &state) const {
    if (state.failed) return false;
    for (std::size_t index = 0; index < cuda.windows.size(); ++index) {
        if (cuda.windows[index].once && (state.met & (1u << index)) == 0u) return false;
    }
    return true;
}

void ScalarExpressionProgram::BindCarTriggerDistances(
        std::shared_ptr<const CarTriggerDistances> geometry, bool strict) {
    if (strict) CheckCarTriggerDistances(instructions, geometry.get());
    carTriggerDistances_ = std::move(geometry);
}

std::optional<double> ScalarExpressionProgram::Evaluate(
        const PhysicsSandboxStateView &previous,
        const PhysicsSandboxStateView &current,
        const ConditionExecutionContext &context,
        double enough) const {
    if (instructions.size() == 1u && IsCarTriggerDistance(instructions.front())) {
        if (carTriggerDistances_ == nullptr) return std::nullopt;
        const auto distance =
                carTriggerDistances_->Measure(static_cast<int>(instructions.front().x), current, enough);
        return distance && std::isfinite(*distance) ? distance : std::nullopt;
    }
    const auto value = EvaluateInstructions(
            instructions, previous, current, context, carTriggerDistances_.get());
    return value ? std::optional<double>(value->x) : std::nullopt;
}

void ScalarExpressionProgram::AdvanceTemporal(
        const PhysicsSandboxStateView &previous, const PhysicsSandboxStateView &current,
        const ConditionExecutionContext &context, TemporalHistory &history) const {
    const auto count = CountTemporalPredicates(instructions);
    if (count == 0u || count > kMaximumTemporalPredicates) return;
    const auto numerics = CountTemporalScalars(instructions);
    history.Begin(current.timeMs, kTemporalPhysicsTickMs, count - numerics, numerics);
    AdvanceTemporalRange(instructions, previous, current, context, carTriggerDistances_.get(), history);
}

std::optional<double> ScalarExpressionProgram::ReadTemporal(
        const PhysicsSandboxStateView &previous, const PhysicsSandboxStateView &current,
        const ConditionExecutionContext &context, const TemporalHistory &history) const {
    const auto value = EvaluateInstructions(instructions, previous, current, context,
                                             carTriggerDistances_.get(), &history);
    return value ? std::optional<double>(value->x) : std::nullopt;
}

ScalarExpressionCompileResult CompileScalarExpression(
        const std::string &source,
        const ConditionVariables &variables,
        const ConditionTriggers &triggers,
        bool customTarget) {
    if (source.size() > kMaximumSourceBytes) return {{}, "expression exceeds the 16384-byte source limit"};
    ScalarExpressionProgram program;
    std::string error;
    const std::string text = BlankBlockComments(source);
    Parser parser(StripScriptComment(text), variables, &program.instructions, nullptr, &triggers, false, customTarget);
    if (!parser.ParseExpression(&error)) return {{}, error};
    if (program.instructions.size() > kMaximumInstructions) {
        return {{}, "expression exceeds the 2048-instruction limit"};
    }
    if (const auto typeError = ValidateInstructionTypes(program.instructions)) return {{}, typeError};
    // A constant without a value has none on any tick. One that reads the
    // car may have none on some (sqrt below 0): those ticks don't count.
    if (!ReadsState(program.instructions) && !program.Evaluate({}, {}, {})) {
        return {{}, "expression must produce a finite scalar"};
    }
    return {std::move(program), std::nullopt};
}

bool ReadsState(const std::vector<PhysicsSandboxCudaConditionInstruction> &instructions) {
    using Opcode = PhysicsSandboxCudaConditionOpcode;
    return std::any_of(instructions.begin(), instructions.end(), [](const auto &instruction) {
        return instruction.opcode == Opcode::Scalar || instruction.opcode == Opcode::Vector ||
               instruction.opcode > Opcode::Maximum;
    });
}

ScalarExpressionCompileResult CompileTelemetryExpression(
        const std::string &source,
        const ConditionVariables &telemetry,
        const ConditionTriggers &triggers) {
    if (source.size() > kMaximumSourceBytes) return {{}, "expression exceeds the 16384-byte source limit"};
    const ConditionVariables noVariables;
    const std::string text = BlankBlockComments(source);
    const auto compile = [&](bool comparison, ScalarExpressionProgram *program, std::string *error) {
        Parser parser(StripScriptComment(text), noVariables, &program->instructions, &telemetry, &triggers);
        if (!(comparison ? parser.ParseComparison(error) : parser.ParseExpression(error))) return false;
        if (program->instructions.size() > kMaximumInstructions) {
            *error = "expression exceeds the 2048-instruction limit";
            return false;
        }
        if (const auto typeError = ValidateInstructionTypes(program->instructions)) {
            *error = *typeError;
            return false;
        }
        return true;
    };
    // a value, or a comparison (1 when it holds, else 0)
    ScalarExpressionProgram program;
    std::string error;
    if (compile(false, &program, &error)) return {std::move(program), std::nullopt};
    ScalarExpressionProgram comparison;
    std::string comparisonError;
    if (compile(true, &comparison, &comparisonError)) return {std::move(comparison), std::nullopt};
    return {{}, error};
}

namespace {

struct WindowPrefix {
    bool once = false;
    std::int64_t fromMs = 0;
    std::int64_t toMs = 0;
    std::string_view rule;
};

// A line's `always A-B:` or `once A-B:` (A and B race seconds, `..` also
// between them); nothing for a plain line, *error for a broken prefix.
std::optional<WindowPrefix> ReadWindowPrefix(std::string_view line, std::string *error) {
    std::size_t at = 0u;
    const auto skip = [&] { while (at < line.size() && std::isspace(static_cast<unsigned char>(line[at]))) ++at; };
    skip();
    WindowPrefix prefix;
    const auto word = [&](std::string_view name) {
        if (line.size() - at <= name.size()) return false;
        for (std::size_t i = 0; i < name.size(); ++i)
            if (AsciiToLower(line[at + i]) != name[i]) return false;
        return std::isspace(static_cast<unsigned char>(line[at + name.size()])) != 0;
    };
    if (word("always")) at += 6;
    else if (word("once")) { at += 4; prefix.once = true; }
    else return std::nullopt;
    const auto seconds = [&](std::int64_t *ms) {
        skip();
        double value = 0.0;
        // ("2..4.5": the number ends before the dots, not after the first)
        const std::size_t stop = std::min(line.find("..", at), line.size());
        const auto [end, failure] = std::from_chars(line.data() + at, line.data() + stop, value);
        if (failure != std::errc{} || !std::isfinite(value) || value < 0.0) return false;
        at = static_cast<std::size_t>(end - line.data());
        *ms = std::llround(value * 1000.0);
        return true;
    };
    const char *const form = prefix.once ? "write it as once 2.0-4.5: rule (race seconds)"
                                         : "write it as always 2.0-4.5: rule (race seconds)";
    if (!seconds(&prefix.fromMs)) { *error = form; return std::nullopt; }
    skip();
    if (at < line.size() && line[at] == '-') ++at;
    else if (line.substr(at, 2) == "..") at += 2;
    else { *error = form; return std::nullopt; }
    if (!seconds(&prefix.toMs)) { *error = form; return std::nullopt; }
    skip();
    if (at >= line.size() || line[at] != ':') { *error = form; return std::nullopt; }
    ++at;
    if (prefix.toMs < prefix.fromMs) { *error = "the window ends before it starts"; return std::nullopt; }
    prefix.rule = line.substr(at);
    if (std::all_of(prefix.rule.begin(), prefix.rule.end(), [](unsigned char c) { return std::isspace(c); })) {
        *error = "a rule goes after the window's colon";
        return std::nullopt;
    }
    return prefix;
}

}  // namespace

namespace {

bool IdentifierStart(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
bool IdentifierChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

std::string_view TrimView(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return text;
}

// `let NAME = VALUE`: its name and value, or nullopt for another line;
// *error when it starts with let but isn't one.
struct LetLine {
    std::string_view name;
    std::string_view value;
};
std::optional<LetLine> ReadLet(std::string_view line, std::string *error) {
    const std::string_view text = TrimView(StripScriptComment(line));
    if (text.size() < 4 || Lower(text.substr(0, 3)) != "let" || !std::isspace(static_cast<unsigned char>(text[3])))
        return std::nullopt;
    std::string_view rest = TrimView(text.substr(4));
    std::size_t end = 0;
    while (end < rest.size() && IdentifierChar(rest[end])) ++end;
    const std::string_view name = rest.substr(0, end);
    rest = TrimView(rest.substr(end));
    if (name.empty() || !IdentifierStart(name.front()) || rest.empty() || rest.front() != '=' ||
        (rest.size() > 1 && rest[1] == '=')) {
        *error = "write it as let NAME = VALUE";
        return std::nullopt;
    }
    static const std::vector<std::string> reserved{"car", "race", "input", "map", "previous", "prev", "let", "and",
                                                   "or", "not", "min", "max", "target", "always", "once", "true",
                                                   "false", "var", "variable", "last_improvement"};
    if (std::find(reserved.begin(), reserved.end(), Lower(name)) != reserved.end()) {
        *error = std::string(name) + " is a word the scripts already use: pick another name";
        return std::nullopt;
    }
    const std::string_view value = TrimView(rest.substr(1));
    if (value.empty()) {
        *error = "there is no value after =";
        return std::nullopt;
    }
    return LetLine{name, value};
}

// The line with each name defined so far read as its value, outside quoted
// names and comments; a member (`.name`) or a function (`name(`) is left.
// Stops (and leaves *full true) before the line gets longer than `room`.
std::string ExpandNames(std::string_view line, const std::vector<std::pair<std::string, std::string>> &names,
                        std::size_t room, bool *full) {
    std::string out;
    out.reserve(line.size());
    for (std::size_t i = 0; i < line.size();) {
        const char c = line[i];
        if (c == '"') {
            const std::size_t start = i++;
            while (i < line.size() && line[i] != '"') i += line[i] == '\\' ? 2 : 1;
            i = std::min(line.size(), i + 1);
            out.append(line.substr(start, i - start));
            continue;
        }
        if (c == '#' || (c == '/' && i + 1 < line.size() && line[i + 1] == '/')) {
            out.append(line.substr(i));
            break;
        }
        if (IdentifierStart(c) && (i == 0 || !IdentifierChar(line[i - 1]))) {
            std::size_t end = i;
            while (end < line.size() && IdentifierChar(line[end])) ++end;
            const std::string_view word = line.substr(i, end - i);
            std::size_t before = i;
            while (before > 0 && std::isspace(static_cast<unsigned char>(line[before - 1]))) --before;
            std::size_t after = end;
            while (after < line.size() && std::isspace(static_cast<unsigned char>(line[after]))) ++after;
            const bool member = before > 0 && line[before - 1] == '.';
            const bool call = after < line.size() && line[after] == '(';
            const std::string key = Lower(word);
            const auto found = std::find_if(names.rbegin(), names.rend(),
                                            [&](const auto &entry) { return entry.first == key; });
            if (!member && !call && found != names.rend()) {
                if (found->second.size() > room - std::min(room, out.size())) {
                    *full = true;
                    return out;
                }
                out += '(';
                out += found->second;
                out += ')';
            } else {
                out.append(word);
            }
            i = end;
            continue;
        }
        out += c;
        ++i;
    }
    return out;
}

}  // namespace

ScriptLetsResult ExpandScriptLets(const std::string &written) {
    ScriptLetsResult result;
    std::vector<std::pair<std::string, std::string>> names;
    const std::string source = BlankBlockComments(written);
    std::istringstream lines(source);
    std::string line;
    std::size_t lineNumber = 0;
    bool first = true;
    // Each let may hold the ones above it several times: what they expand
    // to, together, is bounded (far above what the rules may hold).
    std::size_t room = source.size() + kMaximumExpandedBytes;
    const auto expand = [&](std::string_view text, bool *full) {
        std::string expanded = ExpandNames(text, names, room, full);
        *full = *full || expanded.size() > room;
        room -= std::min(room, expanded.size());
        return expanded;
    };
    while (std::getline(lines, line)) {
        ++lineNumber;
        if (!first) result.expanded += '\n';
        first = false;
        std::string error;
        bool full = false;
        const std::optional<LetLine> let = ReadLet(line, &error);
        if (!error.empty()) {
            result.error = "line " + std::to_string(lineNumber) + ": " + error;
            return result;
        }
        if (let) {
            names.emplace_back(Lower(let->name), expand(let->value, &full));
            result.lets.push_back({std::string(let->name), std::string(let->value), lineNumber});
        } else {   // (a let leaves an empty line in its place)
            result.expanded += names.empty() ? line : expand(line, &full);
        }
        if (full) {
            result.expanded.clear();
            result.error = "line " + std::to_string(lineNumber) +
                    ": the let values it uses are too long together";
            return result;
        }
    }
    if (!source.empty() && source.back() == '\n') result.expanded += '\n';
    return result;
}

std::string SetScriptLet(const std::string &source, const std::string &name, const std::string &value,
                         std::size_t fromLine, std::size_t toLine) {
    std::string out;
    std::istringstream lines(source);
    // (a let inside a /* */ comment is no let)
    std::istringstream blankedLines(BlankBlockComments(source));
    std::string line;
    std::string blanked;
    std::size_t lineNumber = 0;
    bool first = true;
    while (std::getline(lines, line)) {
        std::getline(blankedLines, blanked);
        ++lineNumber;
        if (!first) out += '\n';
        first = false;
        std::string error;
        const std::optional<LetLine> let = ReadLet(blanked, &error);
        if (let && Lower(let->name) == Lower(name) && lineNumber >= fromLine && (toLine == 0 || lineNumber <= toLine)) {
            // keep the line's indentation, name and any comment after the value
            const std::size_t valueAt = static_cast<std::size_t>(let->value.data() - blanked.data());
            out += line.substr(0, valueAt) + value + line.substr(valueAt + let->value.size());
            continue;
        }
        out += line;
    }
    if (!source.empty() && source.back() == '\n') out += '\n';
    return out;
}

bool UsesBodyAngularVelocity(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions) {
    using Source = forevervalidator::experimental::PhysicsSandboxCudaConditionValue;
    return std::any_of(instructions.begin(), instructions.end(), [](const auto &i) {
        return i.value == Source::BodyAngularVelocity || i.value == Source::PreviousBodyAngularVelocity;
    });
}

bool UsesPitchAndLapsOf052(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions) {
    using Source = forevervalidator::experimental::PhysicsSandboxCudaConditionValue;
    return std::any_of(instructions.begin(), instructions.end(), [](const auto &i) {
        return (i.value >= Source::Yaw && i.value <= Source::PreviousRoll) || i.value == Source::CheckpointCount;
    });
}

ConditionCompileResult CompileConditionScript(
        const std::string &written,
        const ConditionVariables &variables,
        const ConditionTriggers &triggers) {
    if (written.size() > kMaximumSourceBytes) return {{}, "Condition script exceeds the 16384-byte source limit"};
    // its let lines read as the values they name
    const ScriptLetsResult lets = ExpandScriptLets(written);
    if (lets.error) return {{}, "Condition " + *lets.error};
    const std::string &source = lets.expanded;
    ConditionProgram result;
    std::istringstream lines(source);
    std::string line;
    std::size_t lineNumber = 0u;
    std::size_t count = 0u;
    while (std::getline(lines, line)) {
        ++lineNumber;
        const std::string_view expression = StripScriptComment(line);
        if (std::all_of(expression.begin(), expression.end(), [](unsigned char c) { return std::isspace(c); })) continue;
        std::string error;
        // `always 2-4.5: rule` or `once 2-4.5: rule` (race seconds, both included)
        const std::optional<WindowPrefix> prefix = ReadWindowPrefix(expression, &error);
        if (!error.empty()) return {{}, "Condition line " + std::to_string(lineNumber) + ": " + error};
        if (prefix) {
            if (result.cuda.windows.size() == PhysicsSandboxCudaMaximumConditionWindows)
                return {{}, "Condition line " + std::to_string(lineNumber) + ": at most " +
                                    std::to_string(PhysicsSandboxCudaMaximumConditionWindows) + " always/once lines, anti-triggers included"};
            PhysicsSandboxCudaConditionWindow window;
            window.once = prefix->once;
            window.fromMs = prefix->fromMs;
            window.toMs = prefix->toMs;
            Parser windowParser(prefix->rule, variables, &window.instructions, nullptr, &triggers);
            if (!windowParser.ParseComparison(&error)) return {{}, "Condition line " + std::to_string(lineNumber) + ": " + error};
            if (window.instructions.size() > kMaximumInstructions)
                return {{}, "Condition script exceeds the 2048-instruction limit"};
            if (const auto typeError = ValidateInstructionTypes(window.instructions))
                return {{}, "Condition line " + std::to_string(lineNumber) + ": " + *typeError};
            result.cuda.windows.push_back(std::move(window));
            continue;
        }
        std::vector<PhysicsSandboxCudaConditionInstruction> rule;
        Parser parser(expression, variables, &rule, nullptr, &triggers, true);
        if (!parser.ParseComparison(&error)) return {{}, "Condition line " + std::to_string(lineNumber) + ": " + error};
        if (HasLastImprovementSource(rule))
            result.cuda.instructions.push_back({kLastImprovementRule, {}, static_cast<double>(rule.size())});
        result.cuda.instructions.insert(result.cuda.instructions.end(), rule.begin(), rule.end());
        if (count++ != 0u) result.cuda.instructions.push_back({PhysicsSandboxCudaConditionOpcode::LogicalAnd});
        if (result.cuda.instructions.size() > kMaximumInstructions)
            return {{}, "Condition script exceeds the 2048-instruction limit"};
        if (const auto typeError = ValidateInstructionTypes(result.cuda.instructions))
            return {{}, "Condition line " + std::to_string(lineNumber) + ": " + *typeError};
    }
    if (!result.RefreshTemporalMetadata())
        return {{}, "Conditions allow at most eight readings of the latest ticks (ticks_at_least, ticks_ago, sum_ticks, max_ticks), those inside another one included"};
    if (count == 0u && result.cuda.windows.empty()) return {std::nullopt, std::nullopt};
    return {std::move(result), std::nullopt};
}

// One line per trigger: its kind, its name and its numbers, tab-separated.
std::string ConditionTriggerName(std::string_view name) {
    std::string plain;
    for (const char c : name) {
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        const bool digit = c >= '0' && c <= '9';
        if (letter || (digit && !plain.empty())) {
            plain.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
        } else if (c != ' ') {
            std::string quoted = "\"";
            for (const char exact : name) {
                if (exact == '"' || exact == '\\') quoted.push_back('\\');
                quoted.push_back(exact);
            }
            return quoted + '"';
        }
    }
    return plain;
}

bool SameConditionTriggerName(std::string_view a, std::string_view b) { return TriggerKey(a) == TriggerKey(b); }

std::string EncodeConditionTriggers(const ConditionTriggers &triggers) {
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text.precision(17);
    for (const ConditionTrigger &trigger : triggers) {
        std::string name = trigger.name;
        std::replace_if(name.begin(), name.end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
        text << (trigger.kind == ConditionTrigger::Kind::Box ? "box" : trigger.kind == ConditionTrigger::Kind::Shape ? "shape" : "pose")
             << '\t' << name << '\t' << trigger.x << ' ' << trigger.y << ' ' << trigger.z;
        if (trigger.kind == ConditionTrigger::Kind::Box) {
            text << ' ' << trigger.sizeX << ' ' << trigger.sizeY << ' ' << trigger.sizeZ;
            // (only a turned box has angles)
            if (trigger.yawDegrees != 0.0 || trigger.pitchDegrees != 0.0 || trigger.rollDegrees != 0.0)
                text << ' ' << trigger.yawDegrees << ' ' << trigger.pitchDegrees << ' ' << trigger.rollDegrees;
        }
        if (trigger.kind == ConditionTrigger::Kind::Shape) {
            text << ' ' << trigger.plane << ' ' << trigger.depth;
            for (const auto &[u, v] : trigger.polygon) text << ' ' << u << ' ' << v;
        }
        text << '\n';
    }
    return text.str();
}

ConditionTriggers DecodeConditionTriggers(std::string_view text) {
    ConditionTriggers triggers;
    std::istringstream lines{std::string(text)};
    lines.imbue(std::locale::classic());
    std::string line;
    while (std::getline(lines, line)) {
        const std::size_t first = line.find('\t');
        const std::size_t second = first == std::string::npos ? first : line.find('\t', first + 1u);
        if (second == std::string::npos) continue;
        ConditionTrigger trigger;
        const std::string kind = line.substr(0, first);
        trigger.kind = kind == "box" ? ConditionTrigger::Kind::Box
                     : kind == "shape" ? ConditionTrigger::Kind::Shape : ConditionTrigger::Kind::Pose;
        trigger.name = line.substr(first + 1u, second - first - 1u);
        std::istringstream numbers(line.substr(second + 1u));
        numbers.imbue(std::locale::classic());
        if (!(numbers >> trigger.x >> trigger.y >> trigger.z)) continue;
        if (trigger.kind == ConditionTrigger::Kind::Box && !(numbers >> trigger.sizeX >> trigger.sizeY >> trigger.sizeZ)) continue;
        if (trigger.kind == ConditionTrigger::Kind::Box &&
            !(numbers >> trigger.yawDegrees >> trigger.pitchDegrees >> trigger.rollDegrees))
            trigger.yawDegrees = trigger.pitchDegrees = trigger.rollDegrees = 0.0;
        if (trigger.kind == ConditionTrigger::Kind::Shape) {
            if (!(numbers >> trigger.plane >> trigger.depth)) continue;
            double u = 0.0, v = 0.0;
            while (numbers >> u >> v) trigger.polygon.emplace_back(u, v);
            if (trigger.polygon.size() < 3u) continue;
        }
        triggers.push_back(std::move(trigger));
    }
    return triggers;
}

// In double from the start, as the GPU's ConditionAngles: near vertical a
// float product's rounding moves the angles by up to 4e-4. Each angle alone:
// a rule mostly reads one of the three.
// A turn has two sets of angles. The one whose roll is within 90 degrees is
// read: past vertical the pitch goes on to 180, and the yaw and the roll stay
// as they were. (The products are exact, so that every engine takes the same
// set.)
namespace {
constexpr double kHalfTurn = 3.14159265358979323846;
double RollCosine(double x, double z) { return 1.0 - 2.0 * (x * x + z * z); }
bool PastVertical(double x, double z) { return RollCosine(x, z) < 0.0; }
}  // namespace
double CarYawFromRotation(float qx, float qy, float qz, float qw) {
    const double x = qx, y = qy, z = qz, w = qw;
    const double yaw = forevervalidator::experimental::SearchAtan2(2.0 * (w * y + x * z), 1.0 - 2.0 * (x * x + y * y));
    return PastVertical(x, z) ? yaw - std::copysign(kHalfTurn, yaw) : yaw;
}
double CarPitchFromRotation(float qx, float qy, float qz, float qw) {
    const double x = qx, y = qy, z = qz, w = qw;
    const double sinPitch = 2.0 * (w * x - y * z);
    const double pitch = std::abs(sinPitch) >= 1.0 ? std::copysign(1.5707963267948966, sinPitch)
                                                   : forevervalidator::experimental::SearchAsin(sinPitch);
    return PastVertical(x, z) ? std::copysign(kHalfTurn, sinPitch) - pitch : pitch;
}
double CarRollFromRotation(float qx, float qy, float qz, float qw) {
    const double x = qx, y = qy, z = qz, w = qw;
    const double roll = forevervalidator::experimental::SearchAtan2(2.0 * (w * z + x * y), RollCosine(x, z));
    return PastVertical(x, z) ? roll - std::copysign(kHalfTurn, roll) : roll;
}

ConditionCarAngles CarAnglesFromRotation(float x, float y, float z, float w) {
    return {CarYawFromRotation(x, y, z, w), CarPitchFromRotation(x, y, z, w), CarRollFromRotation(x, y, z, w)};
}


const char *release_search::HeldConditionOpcode(std::uint32_t opcode) {
    const auto typed = static_cast<ConditionOpcode>(opcode);
    if (!kLastImprovementCar && (IsLastImprovementSource(typed) || typed == kLastImprovementRule))
        return kLastCarNotice;
    if (!kStuntExpressions && typed == kStuntPoints) return kStuntNotice;
    if (!kTemporalTickPredicates && IsTemporal(typed)) return kTemporalTickNotice;
    if (!kCarTriggerDistance && typed == forevertas::kCarTriggerDistance) return kCarTriggerNotice;
    return nullptr;
}

const char *release_search::HeldScriptFeature(std::string_view source) {
    if constexpr (kStuntExpressions && kCarTriggerDistance && kLastImprovementCar && kTemporalTickPredicates) return nullptr;
    const auto isIdentifierChar = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.';
    };
    const auto spaces = [](std::string_view &text) {
        while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    };
    const auto takeIdentifier = [&](std::string_view &text) {
        spaces(text);
        const auto start = text;
        while (!text.empty() && isIdentifierChar(text.front())) text.remove_prefix(1);
        return Lower(start.substr(0, start.size() - text.size()));
    };
    const auto take = [&](std::string_view &text, char expected) {
        spaces(text);
        if (text.empty() || text.front() != expected) return false;
        text.remove_prefix(1);
        return true;
    };
    const std::string blanked = BlankBlockComments(source);
    std::string_view lines = blanked;
    while (!lines.empty()) {
        const auto newline = lines.find('\n');
        std::string_view line = StripScriptComment(lines.substr(0, newline));
        lines.remove_prefix(newline == std::string_view::npos ? lines.size() : newline + 1);
        while (!line.empty()) {
            if (line.front() == '"') {
                line.remove_prefix(1);
                while (!line.empty()) {
                    const char c = line.front();
                    line.remove_prefix(1);
                    if (c == '"') break;
                    if (c == '\\' && !line.empty()) line.remove_prefix(1);
                }
            } else if (isIdentifierChar(line.front())) {
                const auto id = takeIdentifier(line);
                if (!kStuntExpressions && (id == "race.stunts" || id == "car.points")) return kStuntNotice;
                if (!kTemporalTickPredicates && (id == "ticks_at_least" || id == "ticks_ago" || id == "sum_ticks" || id == "max_ticks")) {
                    auto tail = line;
                    if (take(tail, '(')) return kTemporalTickNotice;
                }

                if (!kLastImprovementCar && id.rfind("last_improvement.", 0) == 0 && id != "last_improvement.time")
                    return kLastCarNotice;
                if (!kCarTriggerDistance && id == "distance") {
                    auto tail = line;
                    if (take(tail, '(') && takeIdentifier(tail) == "car" && take(tail, ',')) {
                        const auto gate = takeIdentifier(tail);
                        if (gate == "finish" || gate == "checkpoint") return kCarTriggerNotice;
                    }
                }
            } else {
                line.remove_prefix(1);
            }
        }
    }
    return nullptr;
}

}  // namespace forevertas
