#include "conditions/condition_program.h"
#include "conditions/condition_catalog.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <sstream>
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

namespace {

using namespace forevervalidator::experimental;

constexpr std::size_t kMaximumSourceBytes = 16384u;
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

std::string Lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

// A trigger's name as the conditions match it: no case, no spaces.
std::string TriggerKey(std::string_view name) {
    std::string key;
    for (const char c : name) {
        if (!std::isspace(static_cast<unsigned char>(c))) key.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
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

class Parser {
public:
    // `telemetry`: the telemetry's values of its own names (camera.x...);
    // without it, those names are refused (conditions, custom targets).
    Parser(std::string_view source,
           const ConditionVariables &variables,
           std::vector<PhysicsSandboxCudaConditionInstruction> *output,
           const ConditionVariables *telemetry = nullptr,
           const ConditionTriggers *triggers = nullptr)
        : source_(source), variables_(variables), output_(output), telemetry_(telemetry), triggers_(triggers) {}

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
        // inside(box1): the car's position in that trigger
        std::string word;
        if (ParseIdentifier(&word) && Lower(word) == "inside") {
            SkipSpaces();
            if (Consume("(")) {
                const ConditionTrigger *trigger = nullptr;
                if (!ParseTriggerName(&trigger, true, error)) return false;
                SkipSpaces();
                if (!Consume(")")) return Fail(error, "expected ')' after the trigger's name");
                return EmitInside(*trigger, error);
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
        else return Fail(error, "expected comparison operator");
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
            const std::size_t first = output_->size();
            if (!ParseVector(error) || !ConsumeComma()) return false;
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

    bool ParseVector(std::string *error) {
        SkipSpaces();
        if (Consume("(")) {
            double x = 0.0, y = 0.0, z = 0.0;
            if (!ParseNumber(&x) || !ConsumeComma() || !ParseNumber(&y) ||
                !ConsumeComma() || !ParseNumber(&z)) {
                return Fail(error, "vector literal must contain three numbers");
            }
            SkipSpaces();
            if (!Consume(")")) return Fail(error, "expected ')' after vector");
            EmitConstantVector(x, y, z);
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
    bool ParseTriggerName(const ConditionTrigger **trigger, bool required, std::string *error) {
        SkipSpaces();
        const std::size_t start = position_;
        std::string name;
        bool quoted = false;
        if (Consume("\"")) {
            quoted = true;
            while (position_ < source_.size() && source_[position_] != '"') name.push_back(source_[position_++]);
            if (!Consume("\"")) return Fail(error, "unterminated trigger name");
        } else if (!ParseIdentifier(&name)) {
            if (required) return Fail(error, "expected a trigger's name, like box1");
            return true;
        }
        const std::string key = TriggerKey(name);
        if (triggers_ != nullptr) {
            for (const ConditionTrigger &candidate : *triggers_) {
                if (TriggerKey(candidate.name) == key) {
                    *trigger = &candidate;
                    return true;
                }
            }
        }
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
        if (only.opcode != PhysicsSandboxCudaConditionOpcode::Vector ||
            (only.value != PhysicsSandboxCudaConditionValue::Position &&
             only.value != PhysicsSandboxCudaConditionValue::PreviousPosition)) return false;
        EmitSource(PhysicsSandboxCudaConditionOpcode::Scalar, only.value, axis + 1);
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

    bool EmitInside(const ConditionTrigger &trigger, std::string *error) {
        const std::vector<PhysicsSandboxCudaConditionInstruction> car{
                {PhysicsSandboxCudaConditionOpcode::Vector, PhysicsSandboxCudaConditionValue::Position}};
        if (trigger.kind == ConditionTrigger::Kind::Pose)
            return Fail(error, "inside() takes a box or a shape; '" + trigger.name + "' is a car pose");
        if (trigger.kind == ConditionTrigger::Kind::Box) {
            const double half[3] = {trigger.sizeX / 2.0, trigger.sizeY / 2.0, trigger.sizeZ / 2.0};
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
        // squared distance along each axis outside the trigger, added up
        const auto squared = [&](int axis, double lower, double upper) {
            EmitOutside(point, axis, lower, upper);
            EmitOutside(point, axis, lower, upper);
            Emit(PhysicsSandboxCudaConditionOpcode::Multiply);
        };
        if (trigger.kind == ConditionTrigger::Kind::Box) {
            const double half[3] = {trigger.sizeX / 2.0, trigger.sizeY / 2.0, trigger.sizeZ / 2.0};
            for (int axis = 0; axis < 3; ++axis) {
                squared(axis, Origin(trigger, axis) - half[axis], Origin(trigger, axis) + half[axis]);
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

    bool EmitKnownVariable(const std::string &name, bool vector) {
        contextError_.clear();
        for (const ConditionSymbol &entry : ConditionSymbols()) {
            if ((entry.type == "vector") != vector) continue;
            if (name != entry.name &&
                std::find(entry.aliases.begin(), entry.aliases.end(), name) == entry.aliases.end()) continue;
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

    bool ParseIdentifier(std::string *value) {
        SkipSpaces();
        const std::size_t start = position_;
        while (position_ < source_.size()) {
            const char c = source_[position_];
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '.') break;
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

    bool ConsumeComma() { SkipSpaces(); return Consume(","); }
    bool ConsumeKeyword(std::string_view keyword) {
        const auto identifier = [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.';
        };
        if ((position_ != 0 && identifier(source_[position_ - 1])) ||
            position_ + keyword.size() > source_.size()) return false;
        for (std::size_t i = 0; i < keyword.size(); ++i)
            if (std::tolower(static_cast<unsigned char>(source_[position_ + i])) != keyword[i]) return false;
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
    std::string contextError_;
    std::size_t position_ = 0u;
    std::size_t depth_ = 0u;
};

std::optional<std::string> ValidateInstructionTypes(
        const std::vector<PhysicsSandboxCudaConditionInstruction> &instructions) {
    using Opcode = PhysicsSandboxCudaConditionOpcode;
    std::vector<bool> vectors;
    for (const auto &instruction : instructions) {
        const auto opcode = instruction.opcode;
        if (opcode == Opcode::Constant || opcode == Opcode::Scalar ||
            opcode == Opcode::ConstantVector || opcode == Opcode::Vector) {
            vectors.push_back(opcode == Opcode::ConstantVector || opcode == Opcode::Vector);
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

Value Angles(float x, float y, float z, float w) {
    const ConditionCarAngles angles = CarAnglesFromRotation(x, y, z, w);
    return {angles.yaw, angles.pitch, angles.roll, true};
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
    case PhysicsSandboxCudaConditionValue::Yaw: return {Angles(current.car.rotationX,current.car.rotationY,current.car.rotationZ,current.car.rotationW).x};
    case PhysicsSandboxCudaConditionValue::Pitch: return {Angles(current.car.rotationX,current.car.rotationY,current.car.rotationZ,current.car.rotationW).y};
    case PhysicsSandboxCudaConditionValue::Roll: return {Angles(current.car.rotationX,current.car.rotationY,current.car.rotationZ,current.car.rotationW).z};
    case PhysicsSandboxCudaConditionValue::PreviousYaw: return {Angles(previous.car.rotationX,previous.car.rotationY,previous.car.rotationZ,previous.car.rotationW).x};
    case PhysicsSandboxCudaConditionValue::PreviousPitch: return {Angles(previous.car.rotationX,previous.car.rotationY,previous.car.rotationZ,previous.car.rotationW).y};
    case PhysicsSandboxCudaConditionValue::PreviousRoll: return {Angles(previous.car.rotationX,previous.car.rotationY,previous.car.rotationZ,previous.car.rotationW).z};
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
    case PhysicsSandboxCudaConditionValue::CheckpointCount: return {static_cast<double>(current.checkpointsCollected)};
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

std::optional<Value> EvaluateInstructions(
        const std::vector<PhysicsSandboxCudaConditionInstruction> &instructions,
        const PhysicsSandboxStateView &previous,
        const PhysicsSandboxStateView &current,
        const ConditionExecutionContext &context) {
    std::vector<Value> stack;
    stack.reserve(32u);
    for (const auto &instruction : instructions) {
        if (instruction.opcode == PhysicsSandboxCudaConditionOpcode::Constant) stack.push_back({instruction.x});
        else if (instruction.opcode == PhysicsSandboxCudaConditionOpcode::ConstantVector) stack.push_back({instruction.x,instruction.y,instruction.z,true});
        else if (instruction.opcode == PhysicsSandboxCudaConditionOpcode::Scalar || instruction.opcode == PhysicsSandboxCudaConditionOpcode::Vector) {
            Value value = Source(instruction.value, previous, current, context);
            if (instruction.opcode == PhysicsSandboxCudaConditionOpcode::Scalar && value.vector) {
                const int component = static_cast<int>(instruction.x);
                value = {component == 1 ? value.x : component == 2 ? value.y : component == 3 ? value.z : 0.0};
            }
            stack.push_back(value);
        } else if (instruction.opcode == PhysicsSandboxCudaConditionOpcode::KilometersPerHour || instruction.opcode == PhysicsSandboxCudaConditionOpcode::Degrees) {
            if (stack.empty() || stack.back().vector) return std::nullopt;
            stack.back().x *= instruction.opcode == PhysicsSandboxCudaConditionOpcode::KilometersPerHour ? 3.6 : 57.29577951308232;
        } else if (instruction.opcode == PhysicsSandboxCudaConditionOpcode::Absolute ||
                   instruction.opcode == PhysicsSandboxCudaConditionOpcode::SquareRoot ||
                   instruction.opcode == PhysicsSandboxCudaConditionOpcode::Round) {
            if (stack.empty() || stack.back().vector) return std::nullopt;
            double &x = stack.back().x;
            x = instruction.opcode == PhysicsSandboxCudaConditionOpcode::Absolute ? std::fabs(x)
                : instruction.opcode == PhysicsSandboxCudaConditionOpcode::SquareRoot ? std::sqrt(x)
                                                                                      : std::round(x);
        } else {
            if (stack.size() < 2u) return std::nullopt;
            Value right = stack.back(); stack.pop_back(); Value &left = stack.back();
            switch (instruction.opcode) {
            case PhysicsSandboxCudaConditionOpcode::Distance: left = {std::sqrt((left.x-right.x)*(left.x-right.x)+(left.y-right.y)*(left.y-right.y)+(left.z-right.z)*(left.z-right.z))}; break;
            case PhysicsSandboxCudaConditionOpcode::Add: left.x += right.x; break;
            case PhysicsSandboxCudaConditionOpcode::Subtract: left.x -= right.x; break;
            case PhysicsSandboxCudaConditionOpcode::Multiply: left.x *= right.x; break;
            case PhysicsSandboxCudaConditionOpcode::Divide: left.x = right.x == 0.0 ? 0.0 : left.x/right.x; break;
            case PhysicsSandboxCudaConditionOpcode::Greater: left={left.x>right.x?1.0:0.0}; break;
            case PhysicsSandboxCudaConditionOpcode::Less: left={left.x<right.x?1.0:0.0}; break;
            case PhysicsSandboxCudaConditionOpcode::GreaterOrEqual: left={left.x>=right.x?1.0:0.0}; break;
            case PhysicsSandboxCudaConditionOpcode::LessOrEqual: left={left.x<=right.x?1.0:0.0}; break;
            case PhysicsSandboxCudaConditionOpcode::Equal: left={left.x==right.x?1.0:0.0}; break;
            case PhysicsSandboxCudaConditionOpcode::NotEqual: left={left.x!=right.x?1.0:0.0}; break;
            case PhysicsSandboxCudaConditionOpcode::LogicalAnd: left={left.x!=0.0&&right.x!=0.0?1.0:0.0}; break;
            case PhysicsSandboxCudaConditionOpcode::LogicalOr: left={left.x!=0.0||right.x!=0.0?1.0:0.0}; break;
            case PhysicsSandboxCudaConditionOpcode::Minimum: left={right.x<left.x?right.x:left.x}; break;
            case PhysicsSandboxCudaConditionOpcode::Maximum: left={right.x>left.x?right.x:left.x}; break;
            default: return std::nullopt;
            }
        }
        if (stack.size() > 32u) return std::nullopt;
    }
    if (stack.size() != 1u || stack[0].vector ||
        !std::isfinite(stack[0].x)) {
        return std::nullopt;
    }
    return stack[0];
}

bool ConditionProgram::Evaluate(
        const PhysicsSandboxStateView &previous,
        const PhysicsSandboxStateView &current,
        const ConditionExecutionContext &context) const {
    const auto value = EvaluateInstructions(
            cuda.instructions, previous, current, context);
    return value && value->x != 0.0;
}

std::optional<double> ScalarExpressionProgram::Evaluate(
        const PhysicsSandboxStateView &previous,
        const PhysicsSandboxStateView &current,
        const ConditionExecutionContext &context) const {
    const auto value = EvaluateInstructions(
            instructions, previous, current, context);
    return value ? std::optional<double>(value->x) : std::nullopt;
}

ScalarExpressionCompileResult CompileScalarExpression(
        const std::string &source,
        const ConditionVariables &variables,
        const ConditionTriggers &triggers) {
    if (source.size() > kMaximumSourceBytes) return {{}, "expression exceeds the 16384-byte source limit"};
    ScalarExpressionProgram program;
    std::string error;
    Parser parser(StripScriptComment(source), variables, &program.instructions, nullptr, &triggers);
    if (!parser.ParseExpression(&error)) return {{}, error};
    if (program.instructions.size() > kMaximumInstructions) {
        return {{}, "expression exceeds the 2048-instruction limit"};
    }
    if (const auto typeError = ValidateInstructionTypes(program.instructions)) return {{}, typeError};
    const PhysicsSandboxStateView emptyState;
    if (!program.Evaluate(emptyState, emptyState, {})) {
        return {{}, "expression must produce a finite scalar"};
    }
    return {std::move(program), std::nullopt};
}

ScalarExpressionCompileResult CompileTelemetryExpression(
        const std::string &source,
        const ConditionVariables &telemetry,
        const ConditionTriggers &triggers) {
    if (source.size() > kMaximumSourceBytes) return {{}, "expression exceeds the 16384-byte source limit"};
    const ConditionVariables noVariables;
    const auto compile = [&](bool comparison, ScalarExpressionProgram *program, std::string *error) {
        Parser parser(StripScriptComment(source), noVariables, &program->instructions, &telemetry, &triggers);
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

ConditionCompileResult CompileConditionScript(
        const std::string &source,
        const ConditionVariables &variables,
        const ConditionTriggers &triggers) {
    if (source.size() > kMaximumSourceBytes) return {{}, "Condition script exceeds the 16384-byte source limit"};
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
        Parser parser(expression, variables, &result.cuda.instructions, nullptr, &triggers);
        if (!parser.ParseComparison(&error)) return {{}, "Condition line " + std::to_string(lineNumber) + ": " + error};
        if (count++ != 0u) result.cuda.instructions.push_back({PhysicsSandboxCudaConditionOpcode::LogicalAnd});
        if (result.cuda.instructions.size() > kMaximumInstructions)
            return {{}, "Condition script exceeds the 2048-instruction limit"};
        if (const auto typeError = ValidateInstructionTypes(result.cuda.instructions))
            return {{}, "Condition line " + std::to_string(lineNumber) + ": " + *typeError};
    }
    if (count == 0u) return {std::nullopt, std::nullopt};
    return {std::move(result), std::nullopt};
}

// One line per trigger: its kind, its name and its numbers, tab-separated.
std::string EncodeConditionTriggers(const ConditionTriggers &triggers) {
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text.precision(17);
    for (const ConditionTrigger &trigger : triggers) {
        std::string name = trigger.name;
        std::replace_if(name.begin(), name.end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
        text << (trigger.kind == ConditionTrigger::Kind::Box ? "box" : trigger.kind == ConditionTrigger::Kind::Shape ? "shape" : "pose")
             << '\t' << name << '\t' << trigger.x << ' ' << trigger.y << ' ' << trigger.z;
        if (trigger.kind == ConditionTrigger::Kind::Box) text << ' ' << trigger.sizeX << ' ' << trigger.sizeY << ' ' << trigger.sizeZ;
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

ConditionCarAngles CarAnglesFromRotation(float x, float y, float z, float w) {
    const double sinPitch = 2.0 * (w * x - y * z);
    const double sinYaw = 2.0 * (w * y + x * z);
    const double cosYaw = 1.0 - 2.0 * (x * x + y * y);
    const double sinRoll = 2.0 * (w * z + x * y);
    const double cosRoll = 1.0 - 2.0 * (x * x + z * z);
    return {std::atan2(sinYaw, cosYaw),
            std::abs(sinPitch) >= 1.0
                    ? std::copysign(1.5707963267948966, sinPitch)
                    : std::asin(sinPitch),
            std::atan2(sinRoll, cosRoll)};
}

}  // namespace forevertas
