#ifndef FOREVERTAS_SHARE_SHARE_CODE_H
#define FOREVERTAS_SHARE_SHARE_CODE_H

// Share codes: a run or a search setup as one line of text that survives a
// chat message.
//
// A RUN code holds a map's content (everything the world build and the race
// read, blocks in map order), the validation seed the race starts from, the
// input commands, and the result the run reaches. A SETTINGS code holds a
// search setup: the search and its settings, the passes, the target, the
// condition script and the simulation horizon, each part optional.
//
// Text: "FT", one character for the length, then the payload and a CRC-32,
// written in 27,484 CJK ideographs (U+4E00-U+9FA5 and U+3400-U+4DB5): no
// normalization, case mapping, markdown or bidi handling changes them, and
// each is one UTF-16 unit. Decoding ignores whitespace, line breaks,
// zero-width characters and direction marks anywhere, and backticks around
// the code; anything else is an error.
//
// This header is Qt-free and needs no Packs: encoding and decoding are pure.
// share_run.h rebuilds the map and checks the run on the simulation.

#include "searches/option_configuration.h"

#include <forevervalidator/experimental/challenge_content.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace forevertas::share {

using ShareMap = forevervalidator::experimental::ChallengeContent;

inline constexpr std::string_view kShareTextPrefix = "FT";

enum class ShareCodeKind : std::uint8_t { Run, Settings };

// --- run codes --------------------------------------------------------------

// Horn and the keys are read by the scripts of TMUnlimiter maps.
enum class ShareInputAction : std::uint8_t { Up, Down, Left, Right, Enter, Steer, Gas, Horn, Key1, Key2 };
inline constexpr std::size_t kShareInputActionCount = 10u;

// One input-script command (the script's own time, 10 ms aligned): a switch
// press or release, or an analog value.
struct ShareInput {
    std::int64_t timeMs = 0;
    ShareInputAction action = ShareInputAction::Up;
    bool pressed = false;    // switches
    std::int32_t analog = 0;  // steer and gas, -65536..65536
};

bool operator==(const ShareInput &a, const ShareInput &b);

// The longest run a code holds. Checking one takes memory for every tick up
// to its result's time (about 80 bytes each), before the first is simulated.
inline constexpr std::uint32_t kMaximumRunCodeTimeMs = 3u * 60u * 60u * 1000u;

// What the run reaches on exact physics: the finish, or the state at
// `timeMs` when it does not finish by then.
struct RunResult {
    bool finished = false;
    std::uint32_t timeMs = 0u;  // finish time, or the time the state is taken at
    std::uint32_t checkpoints = 0u;
    // FNV-1a of the simulation state at that tick, folded to 32 bits.
    std::uint32_t stateHash = 0u;
};

bool operator==(const RunResult &a, const RunResult &b);
inline bool operator!=(const RunResult &a, const RunResult &b) { return !(a == b); }

struct RunCode {
    ShareMap map;
    std::uint32_t validationSeed = 0u;
    std::vector<ShareInput> inputs;
    RunResult result;
};

bool operator==(const RunCode &a, const RunCode &b);

// --- settings codes ---------------------------------------------------------

// A pass's window chain as the setup panel keeps it.
struct ShareWindowChain {
    std::string color;
    bool linked = false;
};

struct SharePass {
    OptionConfiguration pass;  // modifier id and its settings
    bool enabled = true;
    std::optional<ShareWindowChain> chain;
};

// Absent parts are left as they are when a code is applied.
struct ShareSettings {
    std::optional<OptionConfiguration> search;
    std::optional<std::vector<SharePass>> passes;
    std::optional<OptionConfiguration> target;
    // The name of the target's shape (cuboid, custom volume, pose) when the
    // target uses one; its geometry is in the target's settings.
    std::string targetShapeName;
    std::optional<std::string> conditionScript;
    std::optional<std::uint32_t> simulationHorizonMs;
    // The map the setup was made on (its key, as the app identifies maps,
    // and its name); empty for a setup made for any map. A target's place
    // and the windows' times belong to that map.
    std::string mapKey;
    std::string mapName;
};

bool operator==(const ShareSettings &a, const ShareSettings &b);

// --- encoding ---------------------------------------------------------------

enum class ShareCodeError : std::uint8_t {
    None,
    Empty,             // no text
    TooLong,           // more text than any code (kMaximumShareFileBytes)
    NotACode,          // does not start with "FT"
    BadCharacter,      // a character no code contains
    Truncated,         // characters are missing at the end
    ExtraCharacters,   // more characters than the code holds
    Damaged,           // the check value does not match: characters changed
    UnknownKind,       // a kind of code this version does not know
    Malformed,         // decodes to something inconsistent, or over a limit
    UnknownEnvironment,
    UnknownBlockName,  // a block this version's table does not hold
    UnknownSetting,    // a search, pass, target or setting this version does not know
    NotText,           // a dropped file is not text
    FileTooLarge,
    FileUnreadable,
    // Encoding: the map or inputs cannot be put in a code.
    Unsupported,
};

struct ShareCodeProblem {
    ShareCodeError error = ShareCodeError::None;
    std::string detail;  // the character, block name, setting... when useful

    explicit operator bool() const { return error != ShareCodeError::None; }
};

// A sentence for the UI.
std::string ShareCodeErrorMessage(const ShareCodeProblem &problem);

struct ShareEncodeResult {
    std::string text;
    ShareCodeProblem problem;
};

ShareEncodeResult EncodeRunCode(const RunCode &run);
ShareEncodeResult EncodeSettingsCode(const ShareSettings &settings);

struct DecodedShareCode {
    ShareCodeKind kind = ShareCodeKind::Run;
    std::optional<RunCode> run;
    std::optional<ShareSettings> settings;
    ShareCodeProblem problem;
};

DecodedShareCode DecodeShareCode(std::string_view text);

// A settings code leaves out the settings that have their default. Which
// default is part of the format (share_code_defaults.inc), not the one the
// registry has today: changing that one must not change the codes people
// already have. `category` is "search", "pass" or "target".
std::optional<std::string_view> SettingsCodeDefault(std::string_view category, std::string_view id,
                                                    std::string_view key);
// The registry's defaults with the values a code means by leaving them out.
OptionSettings SettingsCodeDefaults(std::string_view category, std::string_view id,
                                    OptionSettings registryDefaults);

// --- what a paste shows before anything changes -------------------------------

// A run code's map this large is only built in memory to check it when asked:
// that takes a while and gigabytes of memory.
inline constexpr std::size_t kLargeShareMapBlocks = 16384u;

struct RunPreview {
    std::string mapName;
    std::string mapAuthor;
    std::string environment;
    std::string mapUid;
    std::size_t blockCount = 0u;
    std::size_t inputCount = 0u;
    RunResult result;
};

struct SettingsPreview {
    // One line per present part, e.g. "Search: Tree search", "Passes: Random
    // steering, Added inputs (off)", "Target: Finish time".
    std::vector<std::string> lines;
};

struct ParsedShareText {
    ShareCodeKind kind = ShareCodeKind::Run;
    ShareCodeProblem problem;
    RunPreview run;           // kind Run
    SettingsPreview settings;  // kind Settings
    DecodedShareCode code;     // the decoded content, for the apply steps
};

// Parses only: no file is written and nothing is simulated.
ParsedShareText ParseShareText(std::string_view text);

// A dropped file read as a code's text: UTF-8 (a BOM allowed) or UTF-16
// with a BOM, at most kMaximumShareFileBytes, no NUL bytes.
inline constexpr std::size_t kMaximumShareFileBytes = 4u << 20;
struct ShareTextFile {
    std::string text;  // UTF-8
    ShareCodeProblem problem;
};
ShareTextFile ReadShareTextFile(const std::string &utf8Path);
ShareTextFile ShareTextFromBytes(std::string_view bytes);

// --- conversions and measurement ------------------------------------------------

// An input script (ParseInputScript's language) as share inputs, and share
// inputs back to script text; nullopt with `error` set when it does not parse.
std::optional<std::vector<ShareInput>> ShareInputsFromScript(std::string_view script,
                                                            std::string *error = nullptr);
std::string ShareInputsToScript(const std::vector<ShareInput> &inputs);

// Estimated bits per part of a run code (sum of -log2 p of each decision).
struct RunCodeCost {
    double headerBits = 0.0;
    double mapBits = 0.0;
    double blockNameBits = 0.0;
    double blockPositionBits = 0.0;
    double blockDirectionBits = 0.0;
    double blockFlagsBits = 0.0;
    double inputBits = 0.0;
    double resultBits = 0.0;
};
std::vector<std::uint8_t> EncodeRunPayload(const RunCode &run, RunCodeCost *cost = nullptr);
// A payload's text (prefix, length character, payload and check value).
std::string PayloadToShareText(const std::vector<std::uint8_t> &payload);
std::size_t ShareTextCharacterCount(std::string_view utf8);

// The fixed block-name table: every block name of every environment.
const std::vector<std::string_view> &ShareBlockNames(std::string_view collection);
const std::vector<std::string_view> &ShareCollections();

}  // namespace forevertas::share

#endif
