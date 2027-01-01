#include "share/share_code.h"

#include "conditions/anti_trigger_rules.h"
#include "mutations/input_event_formatter.h"
#include "searches/algorithm_registry.h"
#include "share/share_coder.h"

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <iterator>
#include <unordered_map>
#include <utility>

namespace forevertas::share {

bool operator==(const ShareInput &a, const ShareInput &b) {
    return a.timeMs == b.timeMs && a.action == b.action && a.pressed == b.pressed &&
           a.analog == b.analog;
}

bool operator==(const RunResult &a, const RunResult &b) {
    return a.finished == b.finished && a.timeMs == b.timeMs &&
           a.checkpoints == b.checkpoints && a.stateHash == b.stateHash;
}

bool operator==(const RunCode &a, const RunCode &b) {
    return a.map == b.map && a.validationSeed == b.validationSeed && a.inputs == b.inputs &&
           a.result == b.result;
}

namespace {

bool SameChain(const std::optional<ShareWindowChain> &a, const std::optional<ShareWindowChain> &b) {
    if (a.has_value() != b.has_value()) return false;
    return !a.has_value() || (a->color == b->color && a->linked == b->linked);
}

bool SameOption(const std::optional<OptionConfiguration> &a,
                const std::optional<OptionConfiguration> &b) {
    if (a.has_value() != b.has_value()) return false;
    return !a.has_value() || (a->id == b->id && a->settings == b->settings);
}

}  // namespace

bool operator==(const ShareSettings &a, const ShareSettings &b) {
    if (!SameOption(a.search, b.search) || !SameOption(a.target, b.target) ||
        a.targetShapeName != b.targetShapeName || a.conditionScript != b.conditionScript ||
        a.simulationHorizonMs != b.simulationHorizonMs || a.mapKey != b.mapKey ||
        a.mapName != b.mapName || a.passes.has_value() != b.passes.has_value()) {
        return false;
    }
    if (!a.passes.has_value()) return true;
    if (a.passes->size() != b.passes->size()) return false;
    for (std::size_t index = 0u; index < a.passes->size(); ++index) {
        const SharePass &x = (*a.passes)[index];
        const SharePass &y = (*b.passes)[index];
        if (x.pass.id != y.pass.id || x.pass.settings != y.pass.settings ||
            x.enabled != y.enabled || !SameChain(x.chain, y.chain)) {
            return false;
        }
    }
    return true;
}

namespace {

using namespace detail;
namespace fvx = forevervalidator::experimental;

// ---------------------------------------------------------------------------
// Fixed tables.

#include "share/share_block_names.inc"

const std::vector<std::string_view> kCollections = {
        "Stadium", "Alpine", "Speed", "Rally", "Island", "Coast", "Bay"};
const std::vector<std::string_view> kVehicles = {
        "StadiumCar", "SnowCar", "DesertCar", "RallyCar",
        "IslandCar",  "CoastCar", "BayCar",   "American",
        "SportCar",   "Rally",    "Snow"};
const std::vector<std::string_view> kAuthors = {"Nadeo", ""};
const std::vector<std::string_view> kMoods = {
        "Day", "Sunrise", "Sunset", "Night", "48x48Day", "48x48Sunrise",
        "48x48Sunset", "48x48Night", "NoStadium48x48Day",
        "NoStadium48x48Sunrise", "NoStadium48x48Sunset",
        "NoStadium48x48Night", ""};

constexpr char kUidAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";

int UidSymbol(char character) {
    const char *found = std::strchr(kUidAlphabet, character);
    return (found == nullptr || character == '\0')
            ? -1
            : static_cast<int>(found - kUidAlphabet);
}

// Hard limits a code is held to both ways (copying refuses more, reading
// calls more malformed), so that no code, however crafted, makes the app
// allocate more than a few tens of megabytes or decode for long.
// The largest map met has some 59,000 blocks; building a world takes about
// 30 KB of memory per block.
constexpr std::uint32_t kMaximumBlocks = 0x10000u;
constexpr std::uint32_t kMaximumStock = 0x1000u;
constexpr std::uint32_t kMaximumInputs = 1u << 20;
constexpr std::uint32_t kMaximumPasses = 256u;
// Settings of one search, pass or target, and of the whole code.
constexpr std::uint32_t kMaximumSettings = 256u;
constexpr std::uint32_t kMaximumCodeSettings = 4096u;
// A name (map, author, UID, block, setting key, colour...), and a text (a
// condition script, a setting's value).
constexpr std::size_t kMaximumNameBytes = 4096u;
constexpr std::size_t kMaximumTextBytes = 256u * 1024u;
// Every string a code decodes to, together (copies included).
constexpr std::size_t kMaximumStringBytes = 1u << 20;
constexpr std::uint32_t kPlacementBits[4] = {
        fvx::kChallengeBlockGroundMobilFamily, fvx::kChallengeBlockCreatesMobil,
        fvx::kChallengeBlockCustomSize, fvx::kChallengeBlockSecondarySource};

// Base class of both payload models: shared plain-value helpers and the
// first problem met.
class ModelBase {
public:
    explicit ModelBase(Coder &coder) : coder_(coder) {}
    const ShareCodeProblem &Problem() const { return problem_; }

protected:
    bool Encoding() const { return coder_.Encoding(); }

    std::uint32_t U(UIntModel &model, std::uint32_t value) { return model.Code(coder_, value); }

    bool B(BitModel &model, bool value) { return coder_.Bit(model, value ? 1 : 0) != 0; }

    // Too much to put in a code (copying), or a code that names too much.
    bool TooLarge(const char *what) {
        return Fail(Encoding() ? ShareCodeError::Unsupported : ShareCodeError::Malformed, what);
    }

    // Counts a decoded string against the code's total.
    bool Charge(std::size_t bytes) {
        stringBytes_ += bytes;
        return stringBytes_ <= kMaximumStringBytes || TooLarge("too long");
    }

    // A string of at most `maximum` bytes; nothing once a problem is met.
    std::string Str(StringModel &model, const std::string &value, std::size_t maximum = kMaximumNameBytes) {
        if (problem_) return {};
        if (Encoding() && value.size() > maximum) {
            TooLarge("too long");
            return {};
        }
        bool tooLong = false;
        std::string result = model.Code(coder_, value, maximum, &tooLong);
        if (tooLong) {
            TooLarge("too long");
            return {};
        }
        if (!Charge(result.size())) return {};
        return result;
    }

    std::string Known(KnownStringModel &model, StringModel &spelled,
                      const std::vector<std::string_view> &known, const std::string &value) {
        if (problem_) return {};
        if (Encoding() && value.size() > kMaximumNameBytes) {
            TooLarge("too long");
            return {};
        }
        bool tooLong = false;
        std::string result = model.Code(coder_, spelled, known, value, kMaximumNameBytes, &tooLong);
        if (tooLong) {
            TooLarge("too long");
            return {};
        }
        if (!Charge(result.size())) return {};
        return result;
    }

    bool Fail(ShareCodeError error, std::string detail = {}) {
        if (!problem_) problem_ = {error, std::move(detail)};
        return false;
    }

    Coder &coder_;
    ShareCodeProblem problem_;
    std::size_t stringBytes_ = 0u;
};

// ---------------------------------------------------------------------------
// Run codes.

struct BlockModels {
    std::array<BitModel, 2> nameSameAsPrevious{};
    std::array<BitModel, 4> nameIsSuccessor{};
    BitModel nameIsNew;
    UIntModel nameRank;
    BitModel nameInTable;
    StringModel nameSpelled;

    std::array<UIntModel, 3> absolute{};
    // [same name as the previous block][axes moved so far][axis]
    std::array<std::array<std::array<SIntModel, 3>, 3>, 2> delta{};
    // [same name][how the previous position was coded]
    std::array<std::array<BitModel, 3>, 2> repeat{};
    std::array<std::array<BitModel, 3>, 2> unit{};
    std::array<std::array<TreeModel<3>, 8>, 2> unitDirection{};

    BitModel directionStandard;
    std::array<TreeModel<2>, 9> direction{};

    std::array<BitModel, 2> flagsSameAsName{};
    std::array<BitModel, 2> flagsSameAsPrevious{};
    std::array<SIntModel, 2> variantDelta{};
    std::array<BitModel, 2> mobilAutomatic{};
    UIntModel mobil;
    std::array<std::array<BitModel, 2>, 4> flagBits{};
};

// The actions the first codes had. Any later one is this symbol and its
// number behind it, which leaves the codes without one as they were.
constexpr std::uint32_t kFirstShareInputActionCount = 7u;

struct InputModels {
    std::array<TreeModel<3>, kFirstShareInputActionCount + 1u> action{};
    TreeModel<2> laterAction{};
    std::array<std::array<BitModel, 3>, kShareInputActionCount> pressed{};
    std::array<std::array<TreeModel<2>, 5>, kShareInputActionCount> analogClass{};
    std::array<SIntModel, kShareInputActionCount> analogDelta{};
    std::array<std::array<SIntModel, 2>, kShareInputActionCount> time{};
};

class RunModel : public ModelBase {
public:
    RunModel(Coder &coder, RunCodeCost *cost) : ModelBase(coder), cost_(cost) {}

    bool Code(RunCode &run) {
        Sink(&RunCodeCost::mapBits);
        if (!CodeMapHeader(run.map) || !CodeBlocks(run.map)) return false;
        Sink(&RunCodeCost::inputBits);
        if (!B(seedZero_, run.validationSeed == 0u)) {
            run.validationSeed = coder_.Direct(run.validationSeed, 32u);
        } else {
            run.validationSeed = 0u;
        }
        if (!CodeInputs(run.inputs)) return false;
        Sink(&RunCodeCost::resultBits);
        RunResult &result = run.result;
        result.finished = B(finished_, result.finished);
        result.timeMs = U(resultTime_, result.timeMs);
        if (result.timeMs > kMaximumRunCodeTimeMs) return TooLarge("a run of over 3 hours");
        result.checkpoints = U(checkpoints_, result.checkpoints);
        result.stateHash = coder_.Direct(result.stateHash, 32u);
        Sink(nullptr);
        return !problem_;
    }

    void Sink(double RunCodeCost::*field) {
        coder_.SetCostSink(cost_ != nullptr && field != nullptr ? &(cost_->*field) : nullptr);
    }

private:
    std::string S(const std::string &value) { return Str(text_, value); }

    std::string K(KnownStringModel &model, const std::vector<std::string_view> &known,
                  const std::string &value) {
        return Known(model, text_, known, value);
    }

    void CodeUid(std::string &uid) {
        bool standard = uid.size() == 27u;
        for (const char character : uid) {
            standard = standard && UidSymbol(character) >= 0;
        }
        standard = B(uidStandard_, Encoding() && standard);
        if (!standard) {
            uid = S(uid);
            return;
        }
        std::string result;
        for (std::size_t index = 0u; index < 27u; ++index) {
            const int symbol = Encoding() ? UidSymbol(uid[index]) : 0;
            result.push_back(kUidAlphabet[coder_.Direct(static_cast<std::uint32_t>(symbol), 6u)]);
        }
        uid = std::move(result);
    }

    void CodeIdentifierTriple(fvx::ChallengeIdentifier &value,
                              KnownStringModel &idModel,
                              const std::vector<std::string_view> &known,
                              KnownStringModel &collectionModel, BitModel &sameCollection,
                              const std::string &mapCollection) {
        value.id = K(idModel, known, value.id);
        if (B(sameCollection, Encoding() && value.collection == mapCollection)) {
            value.collection = mapCollection;
        } else {
            value.collection = K(collectionModel, kCollections, value.collection);
        }
        value.author = K(author_, kAuthors, value.author);
    }

    bool CodeMapHeader(ShareMap &map) {
        map.map.collection = K(collection_, kCollections, map.map.collection);
        collectionNames_ = &ShareBlockNames(map.map.collection);
        if (collectionNames_->empty()) {
            return Fail(Encoding() ? ShareCodeError::Unsupported : ShareCodeError::UnknownEnvironment,
                        map.map.collection);
        }
        CodeUid(map.map.id);
        map.map.author = S(map.map.author);
        map.name = S(map.name);
        CodeIdentifierTriple(map.vehicle, vehicleId_, kVehicles, vehicleCollection_,
                             vehicleSameCollection_, map.map.collection);
        CodeIdentifierTriple(map.decoration, mood_, kMoods, decorationCollection_,
                             decorationSameCollection_, map.map.collection);
        for (std::uint32_t &value : map.size) {
            value = U(size_, value);
        }
        if (B(hasPlayMode_, map.playMode.has_value())) {
            map.playMode = U(playMode_, map.playMode.value_or(0u));
        } else {
            map.playMode.reset();
        }
        map.isLapRace = B(isLapRace_, map.isLapRace);
        map.lapCount = U(lapCount_, map.lapCount);
        if (B(hasStuntsLimit_, map.stuntsTimeLimitMs.has_value())) {
            map.stuntsTimeLimitMs = U(stuntsLimit_, map.stuntsTimeLimitMs.value_or(0u));
        } else {
            map.stuntsTimeLimitMs.reset();
        }
        const std::uint32_t stockCount =
                U(stockCount_, static_cast<std::uint32_t>(map.stock.size()));
        if (stockCount > kMaximumStock) {
            return Fail(Encoding() ? ShareCodeError::Unsupported : ShareCodeError::Malformed,
                        "block stock");
        }
        map.stock.resize(stockCount);
        for (fvx::ChallengeStockEntry &entry : map.stock) {
            const std::uint32_t name = CodeBlockName(entry.block.id, true);
            if (problem_ || !Charge(names_[name].size())) return false;
            entry.block.id = names_[name];
            entry.block.collection = S(entry.block.collection);
            entry.block.author = K(author_, kAuthors, entry.block.author);
            entry.count = U(stockEntryCount_, entry.count);
            if (problem_) return false;
        }
        return !problem_;
    }

    // Block names: the previous block's, the name that last followed the
    // previous name, a recently used name (by rank), or a new one (an index
    // into the fixed table; stock entries may also spell one out). Names are
    // kept once each (names_) and the recent list holds their indices, so a
    // block costs a few passes over integers at most.
    static constexpr std::uint32_t kNoName = 0xffffffffu;

    std::uint32_t NameId(const std::string &name) {
        const auto found = nameIds_.find(name);
        if (found != nameIds_.end()) return found->second;
        const auto id = static_cast<std::uint32_t>(names_.size());
        const std::vector<std::string_view> &table = *collectionNames_;
        names_.push_back(name);
        nameInTable_.push_back(std::binary_search(table.begin(), table.end(), std::string_view(name)));
        successor_.push_back(kNoName);
        flagsOfName_.push_back(std::nullopt);
        nameIds_.emplace(name, id);
        return id;
    }

    std::size_t RecentPosition(std::uint32_t id) const {
        return static_cast<std::size_t>(std::find(recent_.begin(), recent_.end(), id) - recent_.begin());
    }

    // The name's index in names_ (an empty name when the code is refused).
    std::uint32_t CodeBlockName(const std::string &value, bool allowSpelled) {
        BlockModels &m = blocks_;
        const bool encoding = Encoding();
        std::uint32_t valueId = kNoName;
        if (encoding) {
            const auto found = nameIds_.find(value);
            if (found != nameIds_.end()) valueId = found->second;
        }
        const std::uint32_t front = recent_.empty() ? kNoName : recent_.front();
        std::uint32_t follower = front != kNoName ? successor_[front] : kNoName;
        if (follower == front) follower = kNoName;
        std::uint32_t result = kNoName;
        if (front != kNoName &&
            B(m.nameSameAsPrevious[previousNameSame_ ? 1 : 0], encoding && valueId == front)) {
            result = front;
        }
        if (result == kNoName && follower != kNoName &&
            B(m.nameIsSuccessor[0], encoding && valueId == follower)) {
            result = follower;
        }
        if (result == kNoName) {
            // The recent names after the first, the follower left out.
            const std::size_t followerPosition = follower != kNoName ? RecentPosition(follower) : recent_.size();
            const std::size_t count = recent_.empty() ? 0u
                    : recent_.size() - 1u - (followerPosition < recent_.size() ? 1u : 0u);
            auto rank = static_cast<std::uint32_t>(count);
            if (encoding && valueId != kNoName) {
                const std::size_t position = RecentPosition(valueId);
                if (position < recent_.size() && position > 0u) {
                    rank = static_cast<std::uint32_t>(position - 1u - (followerPosition < position ? 1u : 0u));
                }
            }
            const bool isNew = count == 0u || B(m.nameIsNew, rank == count);
            if (isNew) {
                result = CodeNewName(value, allowSpelled);
                if (problem_) return EmptyName();
            } else {
                rank = U(m.nameRank, rank);
                if (rank >= count) {
                    Fail(ShareCodeError::Malformed, "block name");
                    return EmptyName();
                }
                std::size_t position = rank + 1u;
                if (followerPosition <= position) ++position;
                result = recent_[position];
            }
        }
        previousNameSame_ = front != kNoName && result == front;
        Touch(result);
        return result;
    }

    std::uint32_t EmptyName() { return NameId(std::string{}); }

    std::uint32_t CodeNewName(const std::string &value, bool allowSpelled) {
        BlockModels &m = blocks_;
        const std::vector<std::string_view> &table = *collectionNames_;
        std::uint32_t index = 0u;
        bool inTable = false;
        if (Encoding()) {
            auto it = std::lower_bound(table.begin(), table.end(), value);
            inTable = it != table.end() && *it == value;
            index = static_cast<std::uint32_t>(it - table.begin());
        }
        if (B(m.nameInTable, inTable)) {
            // Uniform over the table: each name is new only once per map.
            return NameId(std::string(table[coder_.Uniform(index, static_cast<std::uint32_t>(table.size()))]));
        }
        std::string spelled = Str(m.nameSpelled, value);
        if (!allowSpelled) {
            Fail(Encoding() ? ShareCodeError::Unsupported : ShareCodeError::UnknownBlockName, spelled);
        }
        return NameId(spelled);
    }

    void Touch(std::uint32_t name) {
        if (!recent_.empty() && recent_.front() != name) successor_[recent_.front()] = name;
        const auto found = std::find(recent_.begin(), recent_.end(), name);
        if (found == recent_.end()) {
            recent_.insert(recent_.begin(), name);
        } else {
            std::rotate(recent_.begin(), found, found + 1);
        }
    }

    static int UnitIndex(const std::array<int, 3> &delta) {
        for (int index = 0; index < 6; ++index) {
            if (Unit(index) == delta) return index;
        }
        return -1;
    }

    static std::array<int, 3> Unit(int index) {
        static const std::array<int, 3> units[6] = {
                {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        return units[index];
    }

    static std::array<int, 3> Delta(const fvx::ChallengeBlock &to, const fvx::ChallengeBlock &from) {
        return {static_cast<int>(to.x) - from.x, static_cast<int>(to.y) - from.y,
                static_cast<int>(to.z) - from.z};
    }

    static void Move(fvx::ChallengeBlock &block, const fvx::ChallengeBlock &from,
                     const std::array<int, 3> &delta) {
        block.x = static_cast<std::uint8_t>(from.x + delta[0]);
        block.y = static_cast<std::uint8_t>(from.y + delta[1]);
        block.z = static_cast<std::uint8_t>(from.z + delta[2]);
    }

    void CodeBlock(fvx::ChallengeBlock &block, const fvx::ChallengeBlock *previous,
                   const fvx::ChallengeBlock *beforePrevious) {
        BlockModels &m = blocks_;
        Sink(&RunCodeCost::blockNameBits);
        const std::uint32_t name = CodeBlockName(block.name, false);
        if (problem_) return;
        // A block's name is one of the table's (not a stock entry's spelled name).
        if (!nameInTable_[name]) {
            Fail(Encoding() ? ShareCodeError::Unsupported : ShareCodeError::UnknownBlockName, names_[name]);
            return;
        }
        block.name = names_[name];
        blockName_ = name;
        const bool sameName = previous != nullptr && previous->name == block.name;
        const std::size_t same = sameName ? 1u : 0u;

        Sink(&RunCodeCost::blockDirectionBits);
        const std::size_t directionContext =
                previous != nullptr ? same * 4u + (previous->direction & 3u) : 8u;
        if (B(m.directionStandard, block.direction < 4u)) {
            block.direction = static_cast<std::uint8_t>(
                    m.direction[directionContext].Code(coder_, block.direction));
        } else {
            block.direction = static_cast<std::uint8_t>(coder_.Direct(block.direction, 8u));
        }

        Sink(&RunCodeCost::blockPositionBits);
        if (previous == nullptr) {
            std::uint8_t *axes[3] = {&block.x, &block.y, &block.z};
            for (std::size_t axis = 0u; axis < 3u; ++axis) {
                *axes[axis] = static_cast<std::uint8_t>(U(m.absolute[axis], *axes[axis]));
            }
        } else {
            CodePosition(block, *previous, beforePrevious, same);
        }

        Sink(&RunCodeCost::blockFlagsBits);
        CodeFlags(block, previous, same);
    }

    // A position as the previous step again, a unit step, or a delta per axis.
    void CodePosition(fvx::ChallengeBlock &block, const fvx::ChallengeBlock &previous,
                      const fvx::ChallengeBlock *beforePrevious, std::size_t same) {
        BlockModels &m = blocks_;
        const std::array<int, 3> delta = Delta(block, previous);
        const std::size_t state = positionState_;
        if (beforePrevious != nullptr) {
            const std::array<int, 3> previousDelta = Delta(previous, *beforePrevious);
            if (B(m.repeat[same][state], delta == previousDelta)) {
                Move(block, previous, previousDelta);
                positionState_ = 0u;
                return;
            }
        }
        if (B(m.unit[same][state], UnitIndex(delta) >= 0)) {
            const int previousUnit = beforePrevious != nullptr
                    ? UnitIndex(Delta(previous, *beforePrevious))
                    : 7;
            const auto unit = static_cast<int>(
                    m.unitDirection[same][static_cast<std::size_t>(previousUnit < 0 ? 6 : previousUnit)]
                            .Code(coder_, static_cast<std::uint32_t>(std::max(UnitIndex(delta), 0))));
            if (unit > 5) {
                Fail(ShareCodeError::Malformed, "block position");
                return;
            }
            Move(block, previous, Unit(unit));
            positionState_ = 1u;
            return;
        }
        positionState_ = 2u;
        const std::uint8_t previousAxes[3] = {previous.x, previous.y, previous.z};
        std::uint8_t *axes[3] = {&block.x, &block.y, &block.z};
        std::size_t context = 0u;  // how many earlier axes moved
        for (std::size_t axis = 0u; axis < 3u; ++axis) {
            const std::int64_t decoded = m.delta[same][context][axis].Code(coder_, delta[axis]);
            *axes[axis] = static_cast<std::uint8_t>(previousAxes[axis] + decoded);
            if (decoded != 0) context = std::min<std::size_t>(context + 1u, 2u);
        }
    }

    // Placement as the last one of the same block name, as the previous
    // block's, or field by field relative to one of those.
    void CodeFlags(fvx::ChallengeBlock &block, const fvx::ChallengeBlock *previous, std::size_t same) {
        BlockModels &m = blocks_;
        block.placement &= fvx::kChallengeBlockPlacementMask;
        const std::uint32_t previousFlags =
                previous != nullptr ? previous->placement : fvx::kChallengeBlockMobilMask;
        std::uint32_t reference = previousFlags;
        std::size_t named = 0u;
        const std::optional<std::uint32_t> &ofName = flagsOfName_[blockName_];
        if (ofName.has_value()) {
            reference = *ofName;
            named = 1u;
            if (B(m.flagsSameAsName[same], block.placement == *ofName)) {
                block.placement = *ofName;
                return;
            }
        }
        if ((named == 0u || reference != previousFlags) &&
            B(m.flagsSameAsPrevious[named], block.placement == previousFlags)) {
            block.placement = previousFlags;
        } else {
            const std::uint32_t flags = block.placement;
            const std::int64_t variant =
                    static_cast<std::int64_t>(reference & 0x3fu) +
                    m.variantDelta[named].Code(coder_, static_cast<std::int64_t>(flags & 0x3fu) -
                                                               static_cast<std::int64_t>(reference & 0x3fu));
            const std::uint32_t mobilValue = (flags >> 6) & 0x3fu;
            std::uint32_t mobil = 0x3fu;
            if (!B(m.mobilAutomatic[((reference >> 6) & 0x3fu) == 0x3fu ? 1 : 0], mobilValue == 0x3fu)) {
                mobil = U(m.mobil, mobilValue) & 0x3fu;
            }
            std::uint32_t result = (static_cast<std::uint32_t>(variant) & 0x3fu) | (mobil << 6);
            for (std::size_t index = 0u; index < 4u; ++index) {
                const std::uint32_t bit = kPlacementBits[index];
                if (B(m.flagBits[index][(reference & bit) != 0u ? 1 : 0], (flags & bit) != 0u)) {
                    result |= bit;
                }
            }
            block.placement = result;
        }
        flagsOfName_[blockName_] = block.placement;
    }

    bool CodeBlocks(ShareMap &map) {
        const std::uint32_t count = U(blockCount_, static_cast<std::uint32_t>(map.blocks.size()));
        if (count > kMaximumBlocks) {
            return Fail(Encoding() ? ShareCodeError::Unsupported : ShareCodeError::Malformed,
                        "block count");
        }
        if (!Encoding()) map.blocks.assign(count, {});
        for (std::uint32_t index = 0u; index < count; ++index) {
            CodeBlock(map.blocks[index], index > 0u ? &map.blocks[index - 1u] : nullptr,
                      index > 1u ? &map.blocks[index - 2u] : nullptr);
            if (problem_) return false;
        }
        return true;
    }

    bool CodeInputs(std::vector<ShareInput> &inputs) {
        const std::uint32_t count = U(inputCount_, static_cast<std::uint32_t>(inputs.size()));
        if (count > kMaximumInputs) {
            return Fail(Encoding() ? ShareCodeError::Unsupported : ShareCodeError::Malformed,
                        "input count");
        }
        if (Encoding()) {
            for (const ShareInput &input : inputs) {
                if (input.timeMs < 0 || input.timeMs % 10 != 0 ||
                    static_cast<std::size_t>(input.action) >= kShareInputActionCount ||
                    input.analog < -65536 || input.analog > 65536) {
                    return Fail(ShareCodeError::Unsupported, "input");
                }
            }
        } else {
            inputs.assign(count, {});
        }
        InputModels &m = inputModels_;
        std::size_t previousAction = kShareInputActionCount;
        std::int64_t previousTime = 0;
        std::array<int, kShareInputActionCount> state{};  // 0 unknown, 1 released, 2 pressed
        std::array<std::int32_t, kShareInputActionCount> lastAnalog{};
        std::array<std::int32_t, kShareInputActionCount> beforeLastAnalog{};
        std::array<std::uint32_t, kShareInputActionCount> freeRun{};
        std::array<std::uint32_t, kShareInputActionCount> lastClass{};
        lastClass.fill(4u);
        for (ShareInput &input : inputs) {
            const auto wanted = static_cast<std::uint32_t>(input.action);
            std::size_t action =
                    m.action[std::min<std::size_t>(previousAction, kFirstShareInputActionCount)]
                            .Code(coder_, std::min(wanted, kFirstShareInputActionCount));
            if (action == kFirstShareInputActionCount) {
                action += m.laterAction.Code(coder_, wanted - std::min(wanted, kFirstShareInputActionCount));
            }
            if (action >= kShareInputActionCount) {
                return Fail(ShareCodeError::Malformed, "input");
            }
            input.action = static_cast<ShareInputAction>(action);
            const bool analog = input.action == ShareInputAction::Steer ||
                                input.action == ShareInputAction::Gas;
            if (analog) {
                const std::int32_t value = input.analog;
                const std::uint32_t valueClass = value == 0 ? 0u
                        : value == 65536 ? 1u
                        : value == -65536 ? 2u
                        : 3u;
                const std::uint32_t decodedClass =
                        m.analogClass[action][lastClass[action]].Code(coder_, valueClass);
                switch (decodedClass) {
                case 0u: input.analog = 0; break;
                case 1u: input.analog = 65536; break;
                case 2u: input.analog = -65536; break;
                default: {
                    // Predicted from the last value, or carried on from the
                    // last two when both were free values.
                    std::int64_t predicted = lastAnalog[action];
                    if (freeRun[action] >= 2u) {
                        predicted = std::clamp<std::int64_t>(
                                2 * static_cast<std::int64_t>(lastAnalog[action]) -
                                        beforeLastAnalog[action],
                                -65536, 65536);
                    }
                    const std::int64_t decoded =
                            predicted + m.analogDelta[action].Code(
                                                coder_, static_cast<std::int64_t>(value) - predicted);
                    if (decoded < -65536 || decoded > 65536) {
                        return Fail(ShareCodeError::Malformed, "input");
                    }
                    input.analog = static_cast<std::int32_t>(decoded);
                }
                }
                freeRun[action] = decodedClass == 3u ? freeRun[action] + 1u : 0u;
                beforeLastAnalog[action] = lastAnalog[action];
                lastClass[action] = decodedClass;
                lastAnalog[action] = input.analog;
                input.pressed = false;
            } else {
                input.pressed = B(m.pressed[action][static_cast<std::size_t>(state[action])],
                                  input.pressed);
                input.analog = 0;
                state[action] = input.pressed ? 2 : 1;
            }
            const std::size_t repeated = action == previousAction ? 1u : 0u;
            const std::int64_t delta =
                    m.time[action][repeated].Code(coder_, (input.timeMs - previousTime) / 10);
            input.timeMs = previousTime + delta * 10;
            if (input.timeMs < 0) {
                return Fail(ShareCodeError::Malformed, "input time");
            }
            previousTime = std::max(previousTime, input.timeMs);
            previousAction = action;
        }
        return true;
    }

    RunCodeCost *cost_ = nullptr;
    StringModel text_;
    BitModel uidStandard_;
    KnownStringModel collection_;
    KnownStringModel vehicleId_;
    KnownStringModel vehicleCollection_;
    KnownStringModel decorationCollection_;
    KnownStringModel author_;
    KnownStringModel mood_;
    BitModel vehicleSameCollection_;
    BitModel decorationSameCollection_;
    UIntModel size_;
    BitModel hasPlayMode_;
    UIntModel playMode_;
    BitModel isLapRace_;
    UIntModel lapCount_;
    BitModel hasStuntsLimit_;
    UIntModel stuntsLimit_;
    UIntModel stockCount_;
    UIntModel stockEntryCount_;
    UIntModel blockCount_;
    BlockModels blocks_;
    const std::vector<std::string_view> *collectionNames_ = nullptr;
    // Every block name met, once; per name: in the table, the name that last
    // followed it, the placement of its last block.
    std::vector<std::string> names_;
    std::vector<bool> nameInTable_;
    std::vector<std::uint32_t> successor_;
    std::vector<std::optional<std::uint32_t>> flagsOfName_;
    std::unordered_map<std::string, std::uint32_t> nameIds_;
    // Indices into names_, the most recent first.
    std::vector<std::uint32_t> recent_;
    std::uint32_t blockName_ = 0u;
    bool previousNameSame_ = false;
    std::size_t positionState_ = 2u;
    BitModel seedZero_;
    UIntModel inputCount_;
    InputModels inputModels_;
    BitModel finished_;
    UIntModel resultTime_;
    UIntModel checkpoints_;
};

// ---------------------------------------------------------------------------
// Settings codes.
//
// An option (search, pass or target) is its id and its settings relative to
// the format's defaults (SettingsCodeDefaults): the settings whose value
// differs or that the defaults lack, then the default settings it lacks.
// Ids and known keys are 12-bit hashes of their names, so a code never
// depends on the order of a registry; anything else is spelled out.

constexpr unsigned kNameHashBits = 12u;

std::uint32_t NameHash(std::string_view name) {
    std::uint32_t hash = 2166136261u;
    for (const char character : name) {
        hash = (hash ^ static_cast<unsigned char>(character)) * 16777619u;
    }
    return (hash ^ (hash >> 12) ^ (hash >> 24)) & ((1u << kNameHashBits) - 1u);
}

// The unique name in `names` with this hash, or null.
const std::string *UniqueByHash(const std::vector<std::string> &names, std::uint32_t hash) {
    const std::string *found = nullptr;
    for (const std::string &name : names) {
        if (NameHash(name) == hash) {
            if (found != nullptr) return nullptr;
            found = &name;
        }
    }
    return found;
}

enum class OptionCategory : std::uint8_t { Search, Pass, Target };

struct Registration {
    std::string id;
    std::string displayName;
    OptionSettings defaults;
};

std::vector<Registration> Registrations(OptionCategory category) {
    std::vector<Registration> result;
    auto add = [&result](const auto &registry) {
        for (const auto &registration : registry) {
            result.push_back({registration.id, registration.displayName,
                              registration.defaultSettings});
        }
    };
    switch (category) {
    case OptionCategory::Search: add(SearchAlgorithmRegistry()); break;
    case OptionCategory::Pass: add(ModifierRegistry()); break;
    case OptionCategory::Target: add(EvaluationTargetRegistry()); break;
    }
    return result;
}

const Registration *FindRegistration(const std::vector<Registration> &registrations,
                                     const std::string &id) {
    for (const Registration &registration : registrations) {
        if (registration.id == id) return &registration;
    }
    return nullptr;
}

// Keys a registration's settings may hold beyond its defaults: the setup
// panel's choice between a fixed and an open end.
std::vector<std::string> KnownKeys(const OptionSettings &defaults) {
    std::vector<std::string> keys;
    for (const auto &entry : defaults) keys.push_back(entry.first);
    if (defaults.count("maxTimeMode") == 0u) keys.emplace_back("maxTimeMode");
    return keys;
}

bool IsCanonicalInteger(const std::string &text, std::int64_t *value) {
    std::size_t index = 0u;
    bool negative = false;
    if (index < text.size() && text[index] == '-') {
        negative = true;
        ++index;
    }
    if (index >= text.size() || text.size() - index > 10u) return false;
    if (text[index] == '0' && (text.size() - index != 1u || negative)) return false;
    std::int64_t magnitude = 0;
    for (; index < text.size(); ++index) {
        if (text[index] < '0' || text[index] > '9') return false;
        magnitude = magnitude * 10 + (text[index] - '0');
    }
    if (magnitude > 0xffffffffll) return false;
    *value = negative ? -magnitude : magnitude;
    return true;
}

// "-?D.F": D a canonical integer, F up to 9 digits.
bool IsPlainDecimal(const std::string &text, bool *negative, std::int64_t *whole,
                    std::uint32_t *fractionDigits, std::uint32_t *fraction) {
    const std::size_t dot = text.find('.');
    if (dot == std::string::npos) return false;
    std::string wholeText = text.substr(0u, dot);
    *negative = !wholeText.empty() && wholeText[0] == '-';
    if (*negative) wholeText.erase(0u, 1u);
    std::int64_t wholeValue = 0;
    if (!IsCanonicalInteger(wholeText, &wholeValue) || wholeValue < 0) return false;
    const std::string fractionText = text.substr(dot + 1u);
    if (fractionText.empty() || fractionText.size() > 9u) return false;
    std::uint32_t fractionValue = 0u;
    for (const char character : fractionText) {
        if (character < '0' || character > '9') return false;
        fractionValue = fractionValue * 10u + static_cast<std::uint32_t>(character - '0');
    }
    *whole = wholeValue;
    *fractionDigits = static_cast<std::uint32_t>(fractionText.size());
    *fraction = fractionValue;
    return true;
}

std::string FormatDecimal(bool negative, std::int64_t whole, std::uint32_t digits,
                          std::uint32_t fraction) {
    std::string text = negative ? "-" : "";
    text += std::to_string(whole);
    text += '.';
    std::string fractionText = std::to_string(fraction);
    if (fractionText.size() < digits) {
        fractionText.insert(0u, digits - fractionText.size(), '0');
    }
    text += fractionText;
    return text;
}

struct OptionModels {
    BitModel idHashed;
    std::array<BitModel, 2> keyHashed{};  // [absent list]
    UIntModel changedCount;
    UIntModel absentCount;
    TreeModel<2> valueClass;
    SIntModel integer;
    BitModel decimalNegative;
    UIntModel decimalWhole;
    UIntModel decimalDigits;
    UIntModel decimalFraction;
    BitModel boolean;
};

class SettingsModel : public ModelBase {
public:
    explicit SettingsModel(Coder &coder) : ModelBase(coder) {}

    bool Code(ShareSettings &settings) {
        if (B(hasSearch_, settings.search.has_value())) {
            if (!settings.search) settings.search.emplace();
            if (!CodeOption(*settings.search, OptionCategory::Search, search_)) return false;
        } else {
            settings.search.reset();
        }
        if (B(hasPasses_, settings.passes.has_value())) {
            if (!settings.passes) settings.passes.emplace();
            std::vector<SharePass> &passes = *settings.passes;
            const std::uint32_t count = U(passCount_, static_cast<std::uint32_t>(passes.size()));
            if (count > kMaximumPasses) {
                return Fail(Encoding() ? ShareCodeError::Unsupported : ShareCodeError::Malformed,
                            "passes");
            }
            passes.resize(count);
            for (SharePass &pass : passes) {
                if (!CodeOption(pass.pass, OptionCategory::Pass, pass_)) return false;
                pass.enabled = B(passEnabled_, pass.enabled);
                if (B(passChained_, pass.chain.has_value())) {
                    if (!pass.chain) pass.chain.emplace();
                    pass.chain->color = Str(text_, pass.chain->color);
                    pass.chain->linked = B(chainLinked_, pass.chain->linked);
                } else {
                    pass.chain.reset();
                }
            }
        } else {
            settings.passes.reset();
        }
        if (B(hasTarget_, settings.target.has_value())) {
            if (!settings.target) settings.target.emplace();
            if (!CodeOption(*settings.target, OptionCategory::Target, target_)) return false;
        } else {
            settings.target.reset();
        }
        settings.targetShapeName = Str(text_, settings.targetShapeName);
        if (B(hasCondition_, settings.conditionScript.has_value())) {
            settings.conditionScript =
                    Str(script_, settings.conditionScript.value_or(std::string{}), kMaximumTextBytes);
        } else {
            settings.conditionScript.reset();
        }
        if (B(hasHorizon_, settings.simulationHorizonMs.has_value())) {
            settings.simulationHorizonMs = U(horizon_, settings.simulationHorizonMs.value_or(0u));
        } else {
            settings.simulationHorizonMs.reset();
        }
        settings.mapKey = Str(text_, settings.mapKey);
        settings.mapName = Str(text_, settings.mapName);
        return !problem_;
    }

private:
    // A list of settings of one option, counted against the code's total.
    bool CountSettings(std::uint32_t count) {
        settingCount_ += count;
        return (count <= kMaximumSettings && settingCount_ <= kMaximumCodeSettings) || TooLarge("settings");
    }

    std::string CodeName(BitModel &hashedModel, const std::vector<std::string> &known,
                         const std::string &value) {
        bool hashed = false;
        if (Encoding()) {
            hashed = std::find(known.begin(), known.end(), value) != known.end() &&
                     UniqueByHash(known, NameHash(value)) != nullptr;
        }
        if (B(hashedModel, hashed)) {
            const std::uint32_t hash = coder_.Direct(Encoding() ? NameHash(value) : 0u, kNameHashBits);
            const std::string *name = UniqueByHash(known, hash);
            if (name == nullptr) {
                Fail(ShareCodeError::UnknownSetting);
                return {};
            }
            return *name;
        }
        return Str(text_, value);
    }

    std::string CodeValue(OptionModels &m, const std::string &value) {
        std::int64_t integer = 0;
        bool negative = false;
        std::int64_t whole = 0;
        std::uint32_t digits = 0u;
        std::uint32_t fraction = 0u;
        std::uint32_t valueClass = 3u;
        if (Encoding()) {
            if (IsCanonicalInteger(value, &integer)) {
                valueClass = 0u;
            } else if (IsPlainDecimal(value, &negative, &whole, &digits, &fraction) &&
                       FormatDecimal(negative, whole, digits, fraction) == value) {
                valueClass = 1u;
            } else if (value == "true" || value == "false") {
                valueClass = 2u;
            }
        }
        switch (m.valueClass.Code(coder_, valueClass)) {
        case 0u:
            return std::to_string(m.integer.Code(coder_, integer));
        case 1u:
            negative = B(m.decimalNegative, negative);
            whole = U(m.decimalWhole, static_cast<std::uint32_t>(whole));
            digits = U(m.decimalDigits, digits);
            fraction = U(m.decimalFraction, fraction);
            if (digits == 0u || digits > 9u) {
                Fail(ShareCodeError::Malformed, "setting value");
                return {};
            }
            return FormatDecimal(negative, whole, digits, fraction);
        case 2u:
            return B(m.boolean, value == "true") ? "true" : "false";
        default:
            return Str(text_, value, kMaximumTextBytes);
        }
    }

    bool CodeOption(OptionConfiguration &option, OptionCategory category, OptionModels &m) {
        const std::vector<Registration> registrations = Registrations(category);
        std::vector<std::string> ids;
        for (const Registration &registration : registrations) ids.push_back(registration.id);
        const char *const what = category == OptionCategory::Search ? "search"
                : category == OptionCategory::Pass                  ? "pass"
                                                                    : "target";
        // Only what this version knows: a search, pass or target it lacks
        // could be neither shown nor applied.
        if (Encoding() && FindRegistration(registrations, option.id) == nullptr) {
            return Fail(ShareCodeError::Unsupported, std::string(what) + " \"" + option.id + "\"");
        }
        option.id = CodeName(m.idHashed, ids, option.id);
        if (problem_) {
            if (problem_.error == ShareCodeError::UnknownSetting) problem_.detail = what;
            return false;
        }
        const Registration *registration = FindRegistration(registrations, option.id);
        if (registration == nullptr) {
            return Fail(ShareCodeError::UnknownSetting, std::string(what) + " (\"" + option.id + "\")");
        }
        const OptionSettings defaults = SettingsCodeDefaults(what, option.id, registration->defaults);
        const std::vector<std::string> known = KnownKeys(defaults);

        std::vector<std::pair<std::string, std::string>> changed;
        std::vector<std::string> absent;
        if (Encoding()) {
            for (const auto &[key, value] : option.settings) {
                const auto found = defaults.find(key);
                if (found == defaults.end() || found->second != value) changed.emplace_back(key, value);
            }
            for (const auto &entry : defaults) {
                if (option.settings.count(entry.first) == 0u) absent.push_back(entry.first);
            }
        }
        const std::uint32_t changedCount =
                U(m.changedCount, static_cast<std::uint32_t>(changed.size()));
        if (!CountSettings(changedCount)) return false;
        changed.resize(changedCount);
        OptionSettings settings = defaults;
        for (auto &[key, value] : changed) {
            key = CodeName(m.keyHashed[0], known, key);
            value = CodeValue(m, value);
            if (problem_) {
                problem_.detail = option.id + " setting";
                return false;
            }
            settings[key] = value;
        }
        const std::uint32_t absentCount = U(m.absentCount, static_cast<std::uint32_t>(absent.size()));
        if (!CountSettings(absentCount)) return false;
        absent.resize(absentCount);
        for (std::string &key : absent) {
            key = CodeName(m.keyHashed[1], known, key);
            if (problem_) {
                problem_.detail = option.id + " setting";
                return false;
            }
            settings.erase(key);
        }
        option.settings = std::move(settings);
        return true;
    }

    StringModel text_;
    StringModel script_;
    BitModel hasSearch_;
    BitModel hasPasses_;
    BitModel hasTarget_;
    BitModel hasCondition_;
    BitModel hasHorizon_;
    OptionModels search_;
    OptionModels pass_;
    OptionModels target_;
    UIntModel passCount_;
    BitModel passEnabled_;
    BitModel passChained_;
    BitModel chainLinked_;
    UIntModel horizon_;
    std::uint32_t settingCount_ = 0u;
};

// ---------------------------------------------------------------------------
// Text.
//
// "FT", a length character (the byte count of payload and check value,
// modulo the alphabet size), then the bytes in blocks: every 35 bytes as 19
// characters (2^280 < 27484^19), the last r bytes as the fewest characters
// that hold 256^r values.

constexpr std::uint32_t kAlphabetFirstRangeStart = 0x4e00u;
constexpr std::uint32_t kAlphabetFirstRangeSize = 0x9fa5u - 0x4e00u + 1u;
constexpr std::uint32_t kAlphabetSecondRangeStart = 0x3400u;
constexpr std::uint32_t kAlphabetSecondRangeSize = 0x4db5u - 0x3400u + 1u;
constexpr std::uint32_t kAlphabetSize = kAlphabetFirstRangeSize + kAlphabetSecondRangeSize;
constexpr std::size_t kBlockBytes = 35u;
constexpr std::size_t kBlockDigits = 19u;

std::size_t DigitsForBytes(std::size_t bytes) {
    const std::size_t full = bytes / kBlockBytes;
    const std::size_t rest = bytes % kBlockBytes;
    const double bitsPerDigit = std::log2(static_cast<double>(kAlphabetSize));
    const auto restDigits = static_cast<std::size_t>(
            std::ceil(static_cast<double>(rest * 8u) / bitsPerDigit));
    return full * kBlockDigits + restDigits;
}

std::uint32_t DigitToCodePoint(std::uint32_t digit) {
    return digit < kAlphabetFirstRangeSize
            ? kAlphabetFirstRangeStart + digit
            : kAlphabetSecondRangeStart + (digit - kAlphabetFirstRangeSize);
}

std::optional<std::uint32_t> CodePointToDigit(std::uint32_t codePoint) {
    if (codePoint >= kAlphabetFirstRangeStart &&
        codePoint < kAlphabetFirstRangeStart + kAlphabetFirstRangeSize) {
        return codePoint - kAlphabetFirstRangeStart;
    }
    if (codePoint >= kAlphabetSecondRangeStart &&
        codePoint < kAlphabetSecondRangeStart + kAlphabetSecondRangeSize) {
        return kAlphabetFirstRangeSize + (codePoint - kAlphabetSecondRangeStart);
    }
    return std::nullopt;
}

// Characters chat programs and editors add or change without meaning to.
bool Ignorable(std::uint32_t codePoint) {
    return codePoint == 0x09u || codePoint == 0x0au || codePoint == 0x0bu ||
           codePoint == 0x0cu || codePoint == 0x0du || codePoint == 0x20u ||
           codePoint == 0x85u || codePoint == 0xa0u || codePoint == 0xadu ||
           codePoint == 0x1680u || codePoint == 0x180eu ||
           (codePoint >= 0x2000u && codePoint <= 0x200fu) ||
           (codePoint >= 0x2028u && codePoint <= 0x202fu) ||
           (codePoint >= 0x205fu && codePoint <= 0x206fu) ||
           codePoint == 0x3000u || (codePoint >= 0xfe00u && codePoint <= 0xfe0fu) ||
           codePoint == 0xfeffu;
}

void AppendUtf8(std::string &out, std::uint32_t codePoint) {
    if (codePoint < 0x80u) {
        out.push_back(static_cast<char>(codePoint));
    } else if (codePoint < 0x800u) {
        out.push_back(static_cast<char>(0xc0u | (codePoint >> 6)));
        out.push_back(static_cast<char>(0x80u | (codePoint & 0x3fu)));
    } else if (codePoint < 0x10000u) {
        out.push_back(static_cast<char>(0xe0u | (codePoint >> 12)));
        out.push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3fu)));
        out.push_back(static_cast<char>(0x80u | (codePoint & 0x3fu)));
    } else {
        out.push_back(static_cast<char>(0xf0u | (codePoint >> 18)));
        out.push_back(static_cast<char>(0x80u | ((codePoint >> 12) & 0x3fu)));
        out.push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3fu)));
        out.push_back(static_cast<char>(0x80u | (codePoint & 0x3fu)));
    }
}

// Strict UTF-8 (no overlong forms, no surrogates); nullopt when invalid.
std::optional<std::vector<std::uint32_t>> DecodeUtf8(std::string_view text) {
    std::vector<std::uint32_t> result;
    result.reserve(text.size());
    for (std::size_t index = 0u; index < text.size();) {
        const auto lead = static_cast<unsigned char>(text[index]);
        const std::size_t length = lead < 0x80u ? 1u
                : (lead >> 5) == 0x6u ? 2u
                : (lead >> 4) == 0xeu ? 3u
                : (lead >> 3) == 0x1eu ? 4u
                : 0u;
        if (length == 0u || index + length > text.size()) return std::nullopt;
        std::uint32_t codePoint = length == 1u ? lead
                : length == 2u ? (lead & 0x1fu)
                : length == 3u ? (lead & 0x0fu)
                : (lead & 0x07u);
        for (std::size_t offset = 1u; offset < length; ++offset) {
            const auto next = static_cast<unsigned char>(text[index + offset]);
            if ((next & 0xc0u) != 0x80u) return std::nullopt;
            codePoint = (codePoint << 6) | (next & 0x3fu);
        }
        static constexpr std::uint32_t minimum[5] = {0u, 0u, 0x80u, 0x800u, 0x10000u};
        if (codePoint < minimum[length] || codePoint > 0x10ffffu ||
            (codePoint >= 0xd800u && codePoint <= 0xdfffu)) {
            return std::nullopt;
        }
        result.push_back(codePoint);
        index += length;
    }
    return result;
}

std::uint32_t Crc32(const std::vector<std::uint8_t> &bytes, std::size_t count) {
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t index = 0u; index < count; ++index) {
        crc ^= bytes[index];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

std::string PayloadToText(const std::vector<std::uint8_t> &payload) {
    std::vector<std::uint8_t> bytes = payload;
    const std::uint32_t crc = Crc32(payload, payload.size());
    for (int shift = 24; shift >= 0; shift -= 8) {
        bytes.push_back(static_cast<std::uint8_t>(crc >> shift));
    }
    std::string text(kShareTextPrefix);
    AppendUtf8(text, DigitToCodePoint(static_cast<std::uint32_t>(bytes.size() % kAlphabetSize)));
    for (std::size_t start = 0u; start < bytes.size(); start += kBlockBytes) {
        const std::size_t count = std::min(kBlockBytes, bytes.size() - start);
        const std::size_t digitCount = DigitsForBytes(count);
        std::vector<std::uint8_t> number(bytes.begin() + static_cast<std::ptrdiff_t>(start),
                                         bytes.begin() + static_cast<std::ptrdiff_t>(start + count));
        std::vector<std::uint32_t> digits(digitCount);
        for (std::size_t digit = digitCount; digit-- > 0u;) {
            std::uint32_t remainder = 0u;
            for (std::uint8_t &byte : number) {
                const std::uint32_t value = (remainder << 8) | byte;
                byte = static_cast<std::uint8_t>(value / kAlphabetSize);
                remainder = value % kAlphabetSize;
            }
            digits[digit] = remainder;
        }
        for (const std::uint32_t digit : digits) AppendUtf8(text, DigitToCodePoint(digit));
    }
    return text;
}

struct TextPayload {
    std::vector<std::uint8_t> payload;
    ShareCodeProblem problem;
};

TextPayload TextToPayload(std::string_view text) {
    TextPayload result;
    if (text.size() > kMaximumShareFileBytes) {
        result.problem = {ShareCodeError::TooLong, {}};
        return result;
    }
    const std::optional<std::vector<std::uint32_t>> codePoints = DecodeUtf8(text);
    if (!codePoints) {
        result.problem = {ShareCodeError::NotText, {}};
        return result;
    }
    // The meaningful characters, with backticks around them dropped.
    std::vector<std::uint32_t> kept;
    std::vector<std::size_t> positions;  // 1-based, among all characters
    for (std::size_t index = 0u; index < codePoints->size(); ++index) {
        if (!Ignorable((*codePoints)[index])) {
            kept.push_back((*codePoints)[index]);
            positions.push_back(index + 1u);
        }
    }
    std::size_t first = 0u;
    std::size_t last = kept.size();
    while (first < last && kept[first] == '`') ++first;
    while (last > first && kept[last - 1u] == '`') --last;
    if (first == last) {
        result.problem = {ShareCodeError::Empty, {}};
        return result;
    }
    for (std::size_t index = 0u; index < kShareTextPrefix.size(); ++index) {
        if (first + index >= last ||
            kept[first + index] != static_cast<unsigned char>(kShareTextPrefix[index])) {
            result.problem = {ShareCodeError::NotACode, {}};
            return result;
        }
    }
    std::vector<std::uint32_t> digits;
    for (std::size_t index = first + kShareTextPrefix.size(); index < last; ++index) {
        const std::optional<std::uint32_t> digit = CodePointToDigit(kept[index]);
        if (!digit && kept[index] == static_cast<unsigned char>(kShareTextPrefix[0]) &&
            index + 1u < last && kept[index + 1u] == static_cast<unsigned char>(kShareTextPrefix[1])) {
            result.problem = {ShareCodeError::ExtraCharacters, {}};
            return result;
        }
        if (!digit) {
            std::string character;
            AppendUtf8(character, kept[index]);
            result.problem = {ShareCodeError::BadCharacter,
                              "\"" + character + "\" at character " +
                                      std::to_string(positions[index])};
            return result;
        }
        digits.push_back(*digit);
    }
    if (digits.empty()) {
        result.problem = {ShareCodeError::Truncated, {}};
        return result;
    }
    const std::uint32_t lengthDigit = digits.front();
    const std::size_t digitCount = digits.size() - 1u;
    // The byte counts this many characters can hold, and the one the length
    // character names.
    std::optional<std::size_t> byteCount;
    const std::size_t estimate = digitCount * kBlockBytes / kBlockDigits;
    for (std::size_t candidate = estimate > 3u ? estimate - 3u : 0u; candidate <= estimate + 3u;
         ++candidate) {
        if (DigitsForBytes(candidate) == digitCount && candidate % kAlphabetSize == lengthDigit) {
            byteCount = candidate;
        }
    }
    if (!byteCount) {
        // The named count nearest to what is there decides which way it is off.
        std::size_t named = lengthDigit;
        while (named + kAlphabetSize / 2u < estimate) named += kAlphabetSize;
        result.problem = {DigitsForBytes(named) > digitCount ? ShareCodeError::Truncated
                                                             : ShareCodeError::ExtraCharacters,
                          {}};
        return result;
    }
    std::vector<std::uint8_t> bytes;
    bytes.reserve(*byteCount);
    std::size_t digitIndex = 1u;
    for (std::size_t start = 0u; start < *byteCount; start += kBlockBytes) {
        const std::size_t count = std::min(kBlockBytes, *byteCount - start);
        const std::size_t blockDigits = DigitsForBytes(count);
        std::vector<std::uint8_t> number(count, 0u);
        for (std::size_t digit = 0u; digit < blockDigits; ++digit) {
            std::uint32_t carry = digits[digitIndex++];
            for (std::size_t index = count; index-- > 0u;) {
                const std::uint32_t value = number[index] * kAlphabetSize + carry;
                number[index] = static_cast<std::uint8_t>(value & 0xffu);
                carry = value >> 8;
            }
            if (carry != 0u) {
                result.problem = {ShareCodeError::Damaged, {}};
                return result;
            }
        }
        bytes.insert(bytes.end(), number.begin(), number.end());
    }
    if (bytes.size() < 4u) {
        result.problem = {ShareCodeError::Damaged, {}};
        return result;
    }
    std::uint32_t crc = 0u;
    for (std::size_t index = bytes.size() - 4u; index < bytes.size(); ++index) {
        crc = (crc << 8) | bytes[index];
    }
    if (crc != Crc32(bytes, bytes.size() - 4u)) {
        result.problem = {ShareCodeError::Damaged, {}};
        return result;
    }
    bytes.resize(bytes.size() - 4u);
    result.payload = std::move(bytes);
    return result;
}

constexpr unsigned kKindBits = 2u;

std::string Seconds(std::uint32_t timeMs) {
    char text[32];
    std::snprintf(text, sizeof text, "%u.%02u s", timeMs / 1000u, (timeMs % 1000u) / 10u);
    return text;
}

std::string DisplayName(OptionCategory category, const std::string &id) {
    const std::vector<Registration> registrations = Registrations(category);
    const Registration *registration = FindRegistration(registrations, id);
    return registration != nullptr ? registration->displayName : id;
}

}  // namespace

std::string ShareCodeErrorMessage(const ShareCodeProblem &problem) {
    const std::string &detail = problem.detail;
    switch (problem.error) {
    case ShareCodeError::None: return {};
    case ShareCodeError::Empty: return "There is no code to read.";
    case ShareCodeError::TooLong: return "This text is too long to be a code.";
    case ShareCodeError::NotACode: return "This is not a run code or a settings code: codes start with FT.";
    case ShareCodeError::BadCharacter:
        return "This code holds a character no code has (" + detail + "): copy it again.";
    case ShareCodeError::Truncated: return "This code is cut short: copy all of it.";
    case ShareCodeError::ExtraCharacters:
        return "This text holds more than one code, or extra characters: copy one code alone.";
    case ShareCodeError::Damaged: return "This code was changed after it was copied: copy it again.";
    case ShareCodeError::UnknownKind:
        return "This code is of a kind this version of ForeverTAS doesn't know.";
    case ShareCodeError::Malformed: return "This code doesn't read as a run or settings code.";
    case ShareCodeError::UnknownEnvironment:
        return "This code's map is of an environment this version doesn't know (" + detail + ").";
    case ShareCodeError::UnknownBlockName:
        return "This code's map has a block this version doesn't know (" + detail + ").";
    case ShareCodeError::UnknownSetting:
        return "This code has a " + (detail.empty() ? std::string("setting") : detail) +
               " this version doesn't know.";
    case ShareCodeError::NotText: return "This file is not text: drop the .txt file that holds the code.";
    case ShareCodeError::FileTooLarge: return "This file is too large to hold a code.";
    case ShareCodeError::FileUnreadable:
        return "This file can't be read" + (detail.empty() ? std::string(".") : ": " + detail + ".");
    case ShareCodeError::Unsupported:
        return "This can't be put in a code" + (detail.empty() ? std::string(".") : " (" + detail + ").");
    }
    return {};
}

std::vector<std::uint8_t> EncodeRunPayload(const RunCode &run, RunCodeCost *cost) {
    if (cost != nullptr) *cost = {};
    Encoder encoder;
    Coder coder(&encoder);
    RunModel model(coder, cost);
    model.Sink(&RunCodeCost::headerBits);
    coder.Direct(static_cast<std::uint32_t>(ShareCodeKind::Run), kKindBits);
    RunCode copy = run;
    if (!model.Code(copy)) return {};
    return encoder.Finish();
}

std::string PayloadToShareText(const std::vector<std::uint8_t> &payload) {
    return PayloadToText(payload);
}

namespace {

// A code no reader would take: longer than the longest text one is read from.
ShareEncodeResult Finished(Encoder &encoder) {
    std::string text = PayloadToText(encoder.Finish());
    if (text.size() > kMaximumShareFileBytes) return {{}, {ShareCodeError::Unsupported, "too long"}};
    return {std::move(text), {}};
}

}  // namespace

std::optional<std::string_view> SettingsCodeDefault(std::string_view category, std::string_view id,
                                                    std::string_view key) {
    struct Entry {
        std::string_view category, id, key, value;
    };
    static constexpr Entry kDefaults[] = {
#include "share/share_code_defaults.inc"
    };
    for (const Entry &entry : kDefaults) {
        if (entry.key == key && entry.id == id && entry.category == category) return entry.value;
    }
    return std::nullopt;
}

OptionSettings SettingsCodeDefaults(std::string_view category, std::string_view id,
                                    OptionSettings registryDefaults) {
    for (auto &entry : registryDefaults) {
        if (const auto value = SettingsCodeDefault(category, id, entry.first)) entry.second = std::string(*value);
    }
    return registryDefaults;
}

ShareEncodeResult EncodeRunCode(const RunCode &run) {
    Encoder encoder;
    Coder coder(&encoder);
    RunModel model(coder, nullptr);
    coder.Direct(static_cast<std::uint32_t>(ShareCodeKind::Run), kKindBits);
    RunCode copy = run;
    if (!model.Code(copy)) return {{}, model.Problem()};
    return Finished(encoder);
}

ShareEncodeResult EncodeSettingsCode(const ShareSettings &settings) {
    Encoder encoder;
    Coder coder(&encoder);
    SettingsModel model(coder);
    coder.Direct(static_cast<std::uint32_t>(ShareCodeKind::Settings), kKindBits);
    ShareSettings copy = settings;
    if (!model.Code(copy)) return {{}, model.Problem()};
    return Finished(encoder);
}

DecodedShareCode DecodeShareCode(std::string_view text) {
    DecodedShareCode result;
    const TextPayload payload = TextToPayload(text);
    if (payload.problem) {
        result.problem = payload.problem;
        return result;
    }
    Decoder decoder(payload.payload);
    Coder coder(&decoder);
    const std::uint32_t kind = coder.Direct(0u, kKindBits);
    if (kind == static_cast<std::uint32_t>(ShareCodeKind::Run)) {
        result.kind = ShareCodeKind::Run;
        RunModel model(coder, nullptr);
        RunCode run;
        if (!model.Code(run)) {
            result.problem = model.Problem();
            return result;
        }
        result.run = std::move(run);
    } else if (kind == static_cast<std::uint32_t>(ShareCodeKind::Settings)) {
        result.kind = ShareCodeKind::Settings;
        SettingsModel model(coder);
        ShareSettings settings;
        if (!model.Code(settings)) {
            result.problem = model.Problem();
            return result;
        }
        result.settings = std::move(settings);
    } else {
        result.problem = {ShareCodeError::UnknownKind, {}};
        return result;
    }
    return result;
}

ParsedShareText ParseShareText(std::string_view text) {
    ParsedShareText parsed;
    parsed.code = DecodeShareCode(text);
    parsed.kind = parsed.code.kind;
    parsed.problem = parsed.code.problem;
    if (parsed.problem) return parsed;
    if (parsed.code.run) {
        const RunCode &run = *parsed.code.run;
        parsed.run.mapName = run.map.name;
        parsed.run.mapAuthor = run.map.map.author;
        parsed.run.environment = run.map.map.collection;
        parsed.run.mapUid = run.map.map.id;
        parsed.run.blockCount = run.map.blocks.size();
        parsed.run.inputCount = run.inputs.size();
        parsed.run.result = run.result;
    }
    if (parsed.code.settings) {
        const ShareSettings &settings = *parsed.code.settings;
        std::vector<std::string> &lines = parsed.settings.lines;
        if (settings.search) {
            lines.push_back("Search: " + DisplayName(OptionCategory::Search, settings.search->id));
        }
        if (settings.passes) {
            std::string line = "Passes: ";
            if (settings.passes->empty()) line += "none";
            for (std::size_t index = 0u; index < settings.passes->size(); ++index) {
                const SharePass &pass = (*settings.passes)[index];
                if (index > 0u) line += ", ";
                line += DisplayName(OptionCategory::Pass, pass.pass.id);
                if (!pass.enabled) line += " (off)";
            }
            lines.push_back(line);
        }
        if (settings.target) {
            std::string line = "Target: " + DisplayName(OptionCategory::Target, settings.target->id);
            if (!settings.targetShapeName.empty()) line += " (" + settings.targetShapeName + ")";
            lines.push_back(line);
        }
        if (settings.conditionScript) {
            lines.push_back("Conditions: " + DescribeConditionScript(*settings.conditionScript));
        }
        if (settings.simulationHorizonMs) {
            lines.push_back("Search end: " + Seconds(*settings.simulationHorizonMs));
        }
    }
    return parsed;
}

ShareTextFile ShareTextFromBytes(std::string_view bytes) {
    ShareTextFile file;
    if (bytes.size() > kMaximumShareFileBytes) {
        file.problem = {ShareCodeError::FileTooLarge, {}};
        return file;
    }
    const auto byte = [&bytes](std::size_t index) {
        return static_cast<unsigned char>(bytes[index]);
    };
    const bool littleEndian = bytes.size() >= 2u && byte(0) == 0xffu && byte(1) == 0xfeu;
    const bool bigEndian = bytes.size() >= 2u && byte(0) == 0xfeu && byte(1) == 0xffu;
    if (littleEndian || bigEndian) {
        if (bytes.size() % 2u != 0u) {
            file.problem = {ShareCodeError::NotText, {}};
            return file;
        }
        for (std::size_t index = 2u; index < bytes.size(); index += 2u) {
            std::uint32_t unit = littleEndian ? (byte(index) | (byte(index + 1u) << 8))
                                              : ((byte(index) << 8) | byte(index + 1u));
            if (unit >= 0xd800u && unit <= 0xdbffu) {
                index += 2u;
                if (index + 1u >= bytes.size()) {
                    file.problem = {ShareCodeError::NotText, {}};
                    return file;
                }
                const std::uint32_t low = littleEndian ? (byte(index) | (byte(index + 1u) << 8))
                                                       : ((byte(index) << 8) | byte(index + 1u));
                if (low < 0xdc00u || low > 0xdfffu) {
                    file.problem = {ShareCodeError::NotText, {}};
                    return file;
                }
                unit = 0x10000u + ((unit - 0xd800u) << 10) + (low - 0xdc00u);
            } else if ((unit >= 0xdc00u && unit <= 0xdfffu) || unit == 0u) {
                file.problem = {ShareCodeError::NotText, {}};
                return file;
            }
            AppendUtf8(file.text, unit);
        }
        return file;
    }
    if (bytes.find('\0') != std::string_view::npos || !DecodeUtf8(bytes)) {
        file.problem = {ShareCodeError::NotText, {}};
        return file;
    }
    file.text = std::string(bytes);
    return file;
}

ShareTextFile ReadShareTextFile(const std::string &utf8Path) {
    std::error_code error;
    const std::filesystem::path path = std::filesystem::u8path(utf8Path);
    const auto size = std::filesystem::file_size(path, error);
    if (error) return {{}, {ShareCodeError::FileUnreadable, error.message()}};
    if (size > kMaximumShareFileBytes) return {{}, {ShareCodeError::FileTooLarge, {}}};
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return {{}, {ShareCodeError::FileUnreadable, {}}};
    const std::string bytes{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    return ShareTextFromBytes(bytes);
}

std::optional<std::vector<ShareInput>> ShareInputsFromScript(std::string_view script,
                                                            std::string *error) {
    const InputScriptParseResult parsed = ParseInputScript(script);
    if (!parsed) {
        if (error != nullptr) *error = *parsed.error;
        return std::nullopt;
    }
    using A = fvx::PhysicsSandboxInputAction;
    std::vector<ShareInput> inputs;
    inputs.reserve(parsed.commands.size());
    for (const ParsedInputCommand &command : parsed.commands) {
        ShareInput input;
        input.timeMs = command.userTimeMs;
        switch (command.action) {
        case A::Accelerate: input.action = ShareInputAction::Up; break;
        case A::Brake: input.action = ShareInputAction::Down; break;
        case A::SteerLeft: input.action = ShareInputAction::Left; break;
        case A::SteerRight: input.action = ShareInputAction::Right; break;
        case A::Respawn: input.action = ShareInputAction::Enter; break;
        case A::Horn: input.action = ShareInputAction::Horn; break;
        case A::TMUnlimiterKey1: input.action = ShareInputAction::Key1; break;
        case A::TMUnlimiterKey2: input.action = ShareInputAction::Key2; break;
        case A::Steer: input.action = ShareInputAction::Steer; break;
        case A::Gas: input.action = ShareInputAction::Gas; break;
        default:
            if (error != nullptr) *error = "line " + std::to_string(command.sourceLine);
            return std::nullopt;
        }
        if (command.value.kind == fvx::PhysicsSandboxInputValueKind::Analog) {
            input.analog = command.value.analog;
        } else {
            input.pressed = command.value.switchState != fvx::PhysicsSandboxSwitchState::Released;
        }
        inputs.push_back(input);
    }
    return inputs;
}

std::string ShareInputsToScript(const std::vector<ShareInput> &inputs) {
    static const char *const switchNames[] = {"up",    "down", "left", "right", "enter",
                                              "steer", "gas",  "horn", "key1",  "key2"};
    std::string script;
    char line[96];
    for (const ShareInput &input : inputs) {
        const std::int64_t hundredths = input.timeMs / 10;
        if (input.action == ShareInputAction::Steer || input.action == ShareInputAction::Gas) {
            std::snprintf(line, sizeof line, "%" PRId64 ".%02" PRId64 " %s %d", hundredths / 100,
                          hundredths % 100, input.action == ShareInputAction::Steer ? "steer" : "gas",
                          input.analog);
        } else {
            std::snprintf(line, sizeof line, "%" PRId64 ".%02" PRId64 " %s %s", hundredths / 100,
                          hundredths % 100, input.pressed ? "press" : "rel",
                          switchNames[static_cast<int>(input.action)]);
        }
        if (!script.empty()) script.push_back('\n');
        script += line;
    }
    return script;
}

std::size_t ShareTextCharacterCount(std::string_view utf8) {
    std::size_t count = 0u;
    for (const char character : utf8) {
        if ((static_cast<unsigned char>(character) & 0xc0u) != 0x80u) ++count;
    }
    return count;
}

const std::vector<std::string_view> &ShareCollections() {
    return kCollections;
}

const std::vector<std::string_view> &ShareBlockNames(std::string_view collection) {
    static const std::vector<std::string_view> empty;
    for (const ShareBlockNameTable &table : kShareBlockNameTables) {
        if (table.collection == collection) return *table.names;
    }
    return empty;
}

}  // namespace forevertas::share
