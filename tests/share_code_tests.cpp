// Run and settings codes without Packs: exact round trips (every setting of
// every search, pass and target registration, condition scripts using every
// symbol and function), text that chat programs altered, and every error.

#include "conditions/condition_catalog.h"
#include "searches/algorithm_registry.h"
#include "share/share_code.h"
#include "share/share_coder.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace forevertas;
using namespace forevertas::share;
namespace fvx = forevervalidator::experimental;

int failures = 0;

void Check(bool condition, const std::string &what) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
}

ShareCodeError ErrorOf(const std::string &text) {
    return DecodeShareCode(text).problem.error;
}

// --- synthetic runs ---------------------------------------------------------

RunCode SyntheticRun(std::mt19937 &random, std::size_t blockCount, std::size_t inputCount) {
    RunCode run;
    ShareMap &map = run.map;
    const std::vector<std::string_view> &collections = ShareCollections();
    map.map.collection = std::string(collections[random() % collections.size()]);
    static const char uidAlphabet[] =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";
    for (int index = 0; index < 27; ++index) map.map.id.push_back(uidAlphabet[random() % 64u]);
    map.map.author = "some_author";
    map.name = "$f00Map \xc3\xa9t\xc3\xa9 #" + std::to_string(random() % 1000u);
    map.vehicle = {"StadiumCar", map.map.collection, "Nadeo"};
    map.decoration = {"Day", map.map.collection, "Nadeo"};
    map.size = {32u, 40u, 32u};
    if (random() % 2u) map.playMode = random() % 6u;
    map.isLapRace = random() % 2u != 0u;
    map.lapCount = random() % 5u;
    if (random() % 4u == 0u) map.stuntsTimeLimitMs = 60000u + random() % 1000u;
    const std::vector<std::string_view> &names = ShareBlockNames(map.map.collection);
    if (random() % 3u == 0u) {
        map.stock.push_back({{std::string(names[random() % names.size()]), "Stadium", "Nadeo"}, 3u});
        map.stock.push_back({{"A stock name not in the table", "", ""}, 1u});
    }
    fvx::ChallengeBlock block;
    for (std::size_t index = 0u; index < blockCount; ++index) {
        if (index == 0u || random() % 4u == 0u) {
            block.name = std::string(names[random() % std::min<std::size_t>(names.size(), 40u)]);
        }
        switch (random() % 4u) {
        case 0u: block.x = static_cast<std::uint8_t>(block.x + 1u); break;
        case 1u: block.z = static_cast<std::uint8_t>(block.z - 1u); break;
        case 2u:
            block.x = static_cast<std::uint8_t>(random());
            block.y = static_cast<std::uint8_t>(random());
            block.z = static_cast<std::uint8_t>(random());
            break;
        default: break;
        }
        block.direction = static_cast<std::uint8_t>(random() % 8u == 0u ? 4u + random() % 200u : random() % 4u);
        if (random() % 5u == 0u) {
            block.placement = static_cast<std::uint32_t>(random()) & fvx::kChallengeBlockPlacementMask;
        }
        map.blocks.push_back(block);
    }
    run.validationSeed = random() % 2u ? static_cast<std::uint32_t>(random()) : 0u;
    std::int64_t time = 0;
    for (std::size_t index = 0u; index < inputCount; ++index) {
        ShareInput input;
        time += 10 * static_cast<std::int64_t>(random() % 30u);
        input.timeMs = time;
        input.action = static_cast<ShareInputAction>(random() % kShareInputActionCount);
        if (input.action == ShareInputAction::Steer || input.action == ShareInputAction::Gas) {
            const std::uint32_t kind = random() % 4u;
            input.analog = kind == 0u ? 0 : kind == 1u ? 65536 : kind == 2u ? -65536
                    : static_cast<std::int32_t>(random() % 131073u) - 65536;
        } else {
            input.pressed = random() % 2u != 0u;
        }
        run.inputs.push_back(input);
    }
    run.result.finished = random() % 2u != 0u;
    run.result.timeMs = static_cast<std::uint32_t>(time + 1234);
    run.result.checkpoints = random() % 20u;
    run.result.stateHash = static_cast<std::uint32_t>(random());
    return run;
}

// --- text as chat programs and editors change it ------------------------------

std::vector<std::pair<std::string, std::function<std::string(const std::string &)>>> Alterations() {
    auto insertEvery = [](const std::string &text, std::size_t every, const std::string &what) {
        std::string out;
        std::size_t characters = 0u;
        for (const char character : text) {
            if ((static_cast<unsigned char>(character) & 0xc0u) != 0x80u) {
                if (characters > 0u && characters % every == 0u) out += what;
                ++characters;
            }
            out.push_back(character);
        }
        return out;
    };
    return {
            {"as is", [](const std::string &text) { return text; }},
            {"trailing whitespace", [](const std::string &text) { return text + "  \t\n"; }},
            {"leading whitespace", [](const std::string &text) { return "\n \t" + text; }},
            {"CRLF line wraps",
             [insertEvery](const std::string &text) { return insertEvery(text, 37u, "\r\n"); }},
            {"LF line wraps",
             [insertEvery](const std::string &text) { return insertEvery(text, 80u, "\n"); }},
            {"zero-width spaces",
             [insertEvery](const std::string &text) { return insertEvery(text, 7u, "\xe2\x80\x8b"); }},
            {"zero-width joiners and word joiners",
             [insertEvery](const std::string &text) {
                 return insertEvery(insertEvery(text, 5u, "\xe2\x80\x8d"), 11u, "\xe2\x81\xa0");
             }},
            {"direction marks",
             [insertEvery](const std::string &text) {
                 return "\xe2\x80\x8f" + insertEvery(text, 13u, "\xe2\x80\x8e") + "\xe2\x80\xac";
             }},
            {"no-break and ideographic spaces",
             [insertEvery](const std::string &text) {
                 return insertEvery(insertEvery(text, 9u, "\xc2\xa0"), 17u, "\xe3\x80\x80");
             }},
            {"byte order mark", [](const std::string &text) { return "\xef\xbb\xbf" + text; }},
            {"code block", [](const std::string &text) { return "```\n" + text + "\n```"; }},
            {"inline code", [](const std::string &text) { return "`" + text + "`"; }},
            {"soft hyphens and variation selectors",
             [insertEvery](const std::string &text) {
                 return insertEvery(insertEvery(text, 6u, "\xc2\xad"), 10u, "\xef\xb8\x8f");
             }},
    };
}

void TestRunRoundTrips() {
    std::mt19937 random(12345u);
    const auto alterations = Alterations();
    for (int round = 0; round < 60; ++round) {
        const RunCode run = SyntheticRun(random, static_cast<std::size_t>(random() % 600u),
                                         static_cast<std::size_t>(random() % 900u));
        const ShareEncodeResult encoded = EncodeRunCode(run);
        Check(!encoded.problem, "run encodes: " + ShareCodeErrorMessage(encoded.problem));
        for (const auto &[name, alter] : alterations) {
            const DecodedShareCode decoded = DecodeShareCode(alter(encoded.text));
            Check(!decoded.problem && decoded.kind == ShareCodeKind::Run && decoded.run &&
                          *decoded.run == run,
                  "run round trip, " + name + ": " + ShareCodeErrorMessage(decoded.problem));
        }
    }
    // The empty run of an empty map.
    RunCode empty;
    empty.map.map.collection = "Stadium";
    const ShareEncodeResult encoded = EncodeRunCode(empty);
    const DecodedShareCode decoded = DecodeShareCode(encoded.text);
    Check(decoded.run && *decoded.run == empty, "empty run round trip");

    const ParsedShareText parsed = ParseShareText(EncodeRunCode(SyntheticRun(random, 50u, 70u)).text);
    Check(!parsed.problem && parsed.kind == ShareCodeKind::Run && parsed.run.blockCount == 50u &&
                  parsed.run.inputCount == 70u && parsed.run.mapUid.size() == 27u,
          "run preview");
}

// --- settings -----------------------------------------------------------------

std::vector<std::string> ValueVariants(const std::string &value) {
    std::vector<std::string> variants = {"0", "7", "-3", "4294967295", "-4294967295", "99999999999",
                                         "0.125", "1.50", "-0.05", "12.000000001", "1e5", "007",
                                         "-0", ".5", "5.", "true", "false", "", " spaced value ",
                                         "x,1;y,2;z,-3.5", "caf\xc3\xa9 \xe5\x9c\xb0"};
    variants.push_back(value + "1");
    return variants;
}

void CheckSettingsRoundTrip(const ShareSettings &settings, const std::string &what) {
    const ShareEncodeResult encoded = EncodeSettingsCode(settings);
    Check(!encoded.problem, what + ": encodes");
    const DecodedShareCode decoded = DecodeShareCode(encoded.text);
    Check(!decoded.problem && decoded.kind == ShareCodeKind::Settings && decoded.settings &&
                  *decoded.settings == settings,
          what + ": round trip " + ShareCodeErrorMessage(decoded.problem));
}

template <typename Registry>
void TestOptionRegistry(const Registry &registry, const char *category,
                        const std::function<void(ShareSettings &, const OptionConfiguration &)> &place) {
    for (const auto &registration : registry) {
        const OptionConfiguration defaults{registration.id, registration.defaultSettings};
        ShareSettings settings;
        place(settings, defaults);
        CheckSettingsRoundTrip(settings, std::string(category) + " " + registration.id + " defaults");
        // A code of defaults stays short.
        Check(ShareTextCharacterCount(EncodeSettingsCode(settings).text) < 40u,
              std::string(category) + " " + registration.id + " defaults are short");
        for (const auto &[key, value] : registration.defaultSettings) {
            for (const std::string &variant : ValueVariants(value)) {
                OptionConfiguration changed = defaults;
                changed.settings[key] = variant;
                ShareSettings one;
                place(one, changed);
                CheckSettingsRoundTrip(one, std::string(category) + " " + registration.id + " " + key +
                                                    "=" + variant);
            }
            OptionConfiguration without = defaults;
            without.settings.erase(key);
            ShareSettings absent;
            place(absent, without);
            CheckSettingsRoundTrip(absent, std::string(category) + " " + registration.id + " without " + key);
        }
        OptionConfiguration extra = defaults;
        extra.settings["maxTimeMode"] = "open";
        extra.settings["a key no registration has"] = "12.5";
        extra.settings.erase(extra.settings.begin(), std::next(extra.settings.begin(),
                                                               static_cast<std::ptrdiff_t>(extra.settings.size() / 2u)));
        ShareSettings mixed;
        place(mixed, extra);
        CheckSettingsRoundTrip(mixed, std::string(category) + " " + registration.id + " mixed");
    }
    // A kind this version lacks can be neither shown nor applied: no code holds one.
    ShareSettings unknown;
    place(unknown, {"a-kind-this-version-lacks", {{"seed", "5"}, {"x", "y"}}});
    Check(EncodeSettingsCode(unknown).problem.error == ShareCodeError::Unsupported,
          std::string(category) + " unknown id is refused when copying");
}

std::string EveryConditionScript() {
    std::string script = "# every symbol and function\r\n";
    for (const ConditionSymbol &symbol : ConditionSymbols()) {
        script += symbol.name + " > 1.5 // " + symbol.description + "\n";
        for (const std::string &alias : symbol.aliases) script += alias + " != 0\n";
    }
    for (const ConditionFunction &function : ConditionFunctions()) {
        script += function.example.empty() ? function.name + "() >= -2" : function.example;
        script += "\n";
        for (const std::string &alias : function.aliases) script += alias + "(1, 2) < 3\n";
    }
    script += "\t\"quoted # name\" == 1\n\xe2\x9c\x93 unicode\n";
    return script;
}

void TestSettingsRoundTrips() {
    TestOptionRegistry(SearchAlgorithmRegistry(), "search",
                       [](ShareSettings &settings, const OptionConfiguration &option) {
                           settings.search = option;
                       });
    TestOptionRegistry(ModifierRegistry(), "pass",
                       [](ShareSettings &settings, const OptionConfiguration &option) {
                           settings.passes = std::vector<SharePass>{{option, true, std::nullopt}};
                       });
    TestOptionRegistry(EvaluationTargetRegistry(), "target",
                       [](ShareSettings &settings, const OptionConfiguration &option) {
                           settings.target = option;
                       });

    // Every pass kind at once, with chains and switched-off passes.
    ShareSettings full;
    full.search = OptionConfiguration{SearchAlgorithmRegistry().back().id,
                                      SearchAlgorithmRegistry().back().defaultSettings};
    full.passes.emplace();
    int index = 0;
    for (const ModifierRegistration &registration : ModifierRegistry()) {
        SharePass pass{{registration.id, registration.defaultSettings}, index % 2 == 0, std::nullopt};
        if (index % 3 == 1) pass.chain = ShareWindowChain{index % 2 ? "orange" : "white", index % 2 == 1};
        pass.pass.settings["seed"] = std::to_string(1234567 * (index + 1));
        full.passes->push_back(pass);
        ++index;
    }
    full.target = OptionConfiguration{kVolumeEntryEvaluationId,
                                      FindEvaluationTarget(kVolumeEntryEvaluationId)->defaultSettings};
    full.target->settings["centerX"] = "512.25";
    full.target->settings["sizeY"] = "8";
    full.targetShapeName = "Cuboid 3";
    full.conditionScript = EveryConditionScript();
    full.simulationHorizonMs = 61230u;
    CheckSettingsRoundTrip(full, "full setup");

    // Every combination of present and absent parts.
    for (unsigned mask = 0u; mask < 32u; ++mask) {
        ShareSettings partial;
        if (mask & 1u) partial.search = full.search;
        if (mask & 2u) partial.passes = full.passes;
        if (mask & 4u) partial.target = full.target;
        if (mask & 8u) partial.conditionScript = full.conditionScript;
        if (mask & 16u) partial.simulationHorizonMs = full.simulationHorizonMs;
        CheckSettingsRoundTrip(partial, "parts " + std::to_string(mask));
    }
    ShareSettings noPasses;
    noPasses.passes.emplace();
    noPasses.conditionScript = "";
    CheckSettingsRoundTrip(noPasses, "an empty pass list and an empty script");

    const ParsedShareText parsed = ParseShareText(EncodeSettingsCode(full).text);
    Check(!parsed.problem && parsed.kind == ShareCodeKind::Settings && parsed.settings.lines.size() == 5u,
          "settings preview has a line per part");
    if (parsed.settings.lines.size() == 5u) {
        Check(parsed.settings.lines[0].rfind("Search: ", 0u) == 0u &&
                      parsed.settings.lines[2] == "Target: Box or shape (Cuboid 3)" &&
                      parsed.settings.lines[4] == "Search end: 61.23 s",
              "settings preview text");
    }
}

// The defaults a code leaves out belong to the format.
void TestSettingsCodeDefaults() {
    const auto covered = [](const auto &registry, const char *category) {
        for (const auto &registration : registry) {
            for (const auto &[key, value] : registration.defaultSettings) {
                const bool known = SettingsCodeDefault(category, registration.id, key).has_value();
                Check(known, "share_code_defaults.inc lacks a setting; add the default it has the first time "
                             "it is released:\n        {\"" + std::string(category) + "\", \"" + registration.id +
                                     "\", \"" + key + "\", \"" + value + "\"},");
            }
        }
    };
    covered(SearchAlgorithmRegistry(), "search");
    covered(ModifierRegistry(), "pass");
    covered(EvaluationTargetRegistry(), "target");

    // A registry default changed since, as autoPromoteBest was after 0.4.0:
    // a code without the setting still means what it did.
    const OptionSettings kept = SettingsCodeDefaults(
            "search", kBasicBruteForceSearchId, {{"autoPromoteBest", "false"}, {"a new setting", "4"}});
    Check(kept == OptionSettings{{"autoPromoteBest", "true"}, {"a new setting", "4"}},
          "a changed registry default does not change what a code means");
}

// --- errors -------------------------------------------------------------------

std::string ReplaceCharacter(const std::string &text, std::size_t characterIndex, const std::string &with) {
    std::size_t characters = 0u;
    for (std::size_t byte = 0u; byte < text.size(); ++byte) {
        if ((static_cast<unsigned char>(text[byte]) & 0xc0u) == 0x80u) continue;
        if (characters++ == characterIndex) {
            std::size_t end = byte + 1u;
            while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xc0u) == 0x80u) ++end;
            return text.substr(0u, byte) + with + text.substr(end);
        }
    }
    return text;
}

std::string DropLastCharacters(std::string text, std::size_t count) {
    for (std::size_t index = 0u; index < count && !text.empty(); ++index) {
        while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xc0u) == 0x80u) {
            text.pop_back();
        }
        if (!text.empty()) text.pop_back();
    }
    return text;
}

void TestErrors() {
    std::mt19937 random(777u);
    const std::string code = EncodeRunCode(SyntheticRun(random, 200u, 300u)).text;
    Check(ErrorOf("") == ShareCodeError::Empty, "empty text");
    Check(ErrorOf(" \r\n\xe2\x80\x8b ") == ShareCodeError::Empty, "only whitespace");
    Check(ErrorOf("hello there") == ShareCodeError::NotACode, "plain words");
    Check(ErrorOf("ft" + code.substr(2u)) == ShareCodeError::NotACode, "lower-case prefix");
    Check(ErrorOf("FT") == ShareCodeError::Truncated, "prefix alone");
    for (const std::size_t count : {1u, 2u, 5u, 19u, 20u, 100u}) {
        const ShareCodeError error = ErrorOf(DropLastCharacters(code, count));
        Check(error == ShareCodeError::Truncated,
              "cut by " + std::to_string(count) + ": " + ShareCodeErrorMessage({error, {}}));
    }
    Check(ErrorOf(code + "\xe4\xb8\x80") == ShareCodeError::ExtraCharacters, "one character more");
    Check(ErrorOf(code + "\n" + code) == ShareCodeError::ExtraCharacters, "two codes");
    const DecodedShareCode bad = DecodeShareCode(ReplaceCharacter(code, 40u, "x"));
    Check(bad.problem.error == ShareCodeError::BadCharacter &&
                  bad.problem.detail.find("character 41") != std::string::npos,
          "a Latin letter inside, with its position: " + bad.problem.detail);
    Check(ErrorOf(ReplaceCharacter(code, 50u, "\xef\xbc\x81")) == ShareCodeError::BadCharacter,
          "a full-width mark inside");
    Check(ErrorOf("> " + code) == ShareCodeError::NotACode, "a quote marker before");
    Check(ErrorOf(std::string("FT\xff\xfe")) == ShareCodeError::NotText, "invalid UTF-8");
    // Every changed character is caught by the check value.
    int damaged = 0;
    for (std::size_t index = 3u; index < ShareTextCharacterCount(code); index += 7u) {
        const std::string changed = ReplaceCharacter(code, index, index % 2u ? "\xe4\xb8\x80" : "\xe3\x90\x80");
        if (changed == code) continue;
        ++damaged;
        Check(ErrorOf(changed) == ShareCodeError::Damaged, "changed character " + std::to_string(index));
    }
    Check(damaged > 20, "changed characters were tried");
    // A kind no version writes.
    {
        detail::Encoder encoder;
        detail::Coder coder(&encoder);
        coder.Direct(3u, 2u);
        coder.Direct(0x5a5au, 16u);
        Check(ErrorOf(PayloadToShareText(encoder.Finish())) == ShareCodeError::UnknownKind, "unknown kind");
    }
    // Random payloads never crash; each one is an error or a whole code.
    for (int round = 0; round < 300; ++round) {
        std::vector<std::uint8_t> payload(static_cast<std::size_t>(random() % 200u));
        for (std::uint8_t &byte : payload) byte = static_cast<std::uint8_t>(random());
        const DecodedShareCode decoded = DecodeShareCode(PayloadToShareText(payload));
        Check(static_cast<bool>(decoded.problem) || decoded.run.has_value() || decoded.settings.has_value(),
              "random payload");
    }
    // Text of every length round-trips (the length character and blocks).
    for (std::size_t size = 0u; size < 400u; ++size) {
        detail::Encoder encoder;
        detail::Coder coder(&encoder);
        coder.Direct(3u, 2u);
        for (std::size_t index = 0u; index < size; ++index) coder.Direct(random() & 0xffu, 8u);
        const std::vector<std::uint8_t> payload = encoder.Finish();
        Check(ErrorOf(PayloadToShareText(payload)) == ShareCodeError::UnknownKind,
              "text of payload size " + std::to_string(payload.size()));
    }

    // Maps a code cannot hold.
    RunCode unknownBlock = SyntheticRun(random, 10u, 10u);
    unknownBlock.map.blocks[4].name = "NoSuchBlockAnywhere";
    const ShareEncodeResult refused = EncodeRunCode(unknownBlock);
    Check(refused.problem.error == ShareCodeError::Unsupported &&
                  ShareCodeErrorMessage(refused.problem).find("NoSuchBlockAnywhere") != std::string::npos,
          "a block outside the table is refused when copying");
    RunCode unknownEnvironment = SyntheticRun(random, 10u, 10u);
    unknownEnvironment.map.map.collection = "Moon";
    Check(EncodeRunCode(unknownEnvironment).problem.error == ShareCodeError::Unsupported,
          "an unknown environment is refused when copying");
    RunCode unaligned = SyntheticRun(random, 10u, 10u);
    unaligned.inputs[3].timeMs += 5;
    Check(EncodeRunCode(unaligned).problem.error == ShareCodeError::Unsupported,
          "an input off the 10 ms grid is refused when copying");

    for (const ShareCodeError error :
         {ShareCodeError::Empty, ShareCodeError::TooLong, ShareCodeError::NotACode, ShareCodeError::BadCharacter,
          ShareCodeError::Truncated, ShareCodeError::ExtraCharacters, ShareCodeError::Damaged,
          ShareCodeError::UnknownKind, ShareCodeError::Malformed, ShareCodeError::UnknownEnvironment,
          ShareCodeError::UnknownBlockName, ShareCodeError::UnknownSetting, ShareCodeError::NotText,
          ShareCodeError::FileTooLarge, ShareCodeError::FileUnreadable, ShareCodeError::Unsupported}) {
        Check(!ShareCodeErrorMessage({error, "x"}).empty(), "every error has a message");
    }
}

// --- limits: codes crafted to make the reader allocate or work a lot ----------
//
// The payloads are written here with the coder's own models, decision by
// decision in the order the reader takes them, as a hostile code would be.

struct CraftedRunHeader {
    detail::Encoder encoder;
    detail::Coder coder{&encoder};
    detail::StringModel text;
    detail::KnownStringModel collection, vehicleId, vehicleCollection, decorationCollection, author, mood;
    detail::BitModel uidStandard, vehicleSameCollection, decorationSameCollection, hasPlayMode, isLapRace,
            hasStuntsLimit;
    detail::UIntModel size, lapCount, stockCount;
    bool tooLong = false;

    void Known(detail::KnownStringModel &model, const std::vector<std::string_view> &known, const char *value) {
        model.Code(coder, text, known, value, 4096u, &tooLong);
    }
    void Str(const std::string &value) { text.Code(coder, value, value.size(), &tooLong); }

    // A Stadium map up to its name's length, which is `nameLength` bytes.
    void UpToName(std::uint32_t nameLength) {
        coder.Direct(static_cast<std::uint32_t>(ShareCodeKind::Run), 2u);
        Known(collection, ShareCollections(), "Stadium");
        coder.Bit(uidStandard, 1);
        for (int index = 0; index < 27; ++index) coder.Direct(1u, 6u);
        Str("author");
        text.length.Code(coder, nameLength);
    }

    // The rest of the header, up to the block stock's size (the name was "map").
    void UpToStock(std::uint32_t entries) {
        UpToName(3u);
        // the name's characters, as StringModel codes them
        unsigned char previous = 0u;
        for (const char character : std::string("map")) {
            previous = static_cast<unsigned char>(
                    text.characters[detail::StringModel::Class(previous)].Code(coder, static_cast<unsigned char>(character)));
        }
        const std::vector<std::string_view> vehicles = {"StadiumCar"};
        const std::vector<std::string_view> authors = {"Nadeo", ""};
        const std::vector<std::string_view> moods = {"Day"};
        Known(vehicleId, vehicles, "StadiumCar");
        coder.Bit(vehicleSameCollection, 1);
        Known(author, authors, "Nadeo");
        Known(mood, moods, "Day");
        coder.Bit(decorationSameCollection, 1);
        Known(author, authors, "Nadeo");
        for (int axis = 0; axis < 3; ++axis) size.Code(coder, 32u);
        coder.Bit(hasPlayMode, 0);
        coder.Bit(isLapRace, 0);
        lapCount.Code(coder, 0u);
        coder.Bit(hasStuntsLimit, 0);
        stockCount.Code(coder, entries);
    }

    std::string Text() { return PayloadToShareText(encoder.Finish()); }
};

// A run without blocks or inputs, not finished at `timeMs`, whatever the
// time: a whole code, as someone could write one.
std::string EmptyRunCodeText(std::uint32_t timeMs) {
    CraftedRunHeader crafted;
    crafted.UpToStock(0u);
    detail::UIntModel blockCount, inputCount, resultTime, checkpoints;
    detail::BitModel seedZero, finished;
    blockCount.Code(crafted.coder, 0u);
    crafted.coder.Bit(seedZero, 1);
    inputCount.Code(crafted.coder, 0u);
    crafted.coder.Bit(finished, 0);
    resultTime.Code(crafted.coder, timeMs);
    checkpoints.Code(crafted.coder, 0u);
    crafted.coder.Direct(0u, 32u);
    return crafted.Text();
}

void TestLimits() {
    // A name longer than any is refused, not read as an empty one.
    for (const std::uint32_t length : {4097u, (1u << 20) + 1u, 0xfffffff0u}) {
        CraftedRunHeader crafted;
        crafted.UpToName(length);
        const DecodedShareCode decoded = DecodeShareCode(crafted.Text());
        Check(decoded.problem.error == ShareCodeError::Malformed,
              "a map name of " + std::to_string(length) + " bytes is refused");
    }
    // A block stock whose first entry spells a long name and the others
    // repeat it ("same as previous" costs next to nothing): refused once
    // the strings reach the code's total, after a megabyte, however many
    // entries the code names.
    {
        CraftedRunHeader crafted;
        crafted.UpToStock(4096u);
        detail::BitModel nameInTable;
        detail::StringModel spelled;
        std::array<detail::BitModel, 2> sameAsPrevious{};
        detail::UIntModel entryCount;
        const std::string name(4096u, 'a');
        const std::vector<std::string_view> authors = {"Nadeo", ""};
        for (std::uint32_t entry = 0u; entry < 4096u; ++entry) {
            if (entry == 0u) {
                crafted.coder.Bit(nameInTable, 0);
                spelled.Code(crafted.coder, name, name.size(), &crafted.tooLong);
            } else {
                crafted.coder.Bit(sameAsPrevious[entry == 1u ? 0u : 1u], 1);
            }
            crafted.text.Code(crafted.coder, "", 0u, &crafted.tooLong);
            // the author model is shared with the map's identifiers
            crafted.author.Code(crafted.coder, crafted.text, authors, "Nadeo", 4096u, &crafted.tooLong);
            entryCount.Code(crafted.coder, 1u);
        }
        const std::string text = crafted.Text();
        const auto start = std::chrono::steady_clock::now();
        const DecodedShareCode decoded = DecodeShareCode(text);
        const double seconds =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::printf("a %zu-character code naming 4096 stock entries of 4 KiB: %s in %.3f s\n",
                    ShareTextCharacterCount(text), ShareCodeErrorMessage(decoded.problem).c_str(), seconds);
        Check(ShareTextCharacterCount(text) < 1500u && decoded.problem.error == ShareCodeError::Malformed &&
                      seconds < 1.0,
              "a short code naming gigabytes of stock names is refused at once");
    }
    // Copying is held to the same limits.
    {
        std::mt19937 random(5u);
        RunCode run = SyntheticRun(random, 10u, 10u);
        run.map.name = std::string(5000u, 'n');
        Check(EncodeRunCode(run).problem.error == ShareCodeError::Unsupported, "a name over 4 KiB is not copied");
        run = SyntheticRun(random, 10u, 10u);
        run.map.stock.assign(300u, {{std::string(4000u, 's'), "", ""}, 1u});
        Check(EncodeRunCode(run).problem.error == ShareCodeError::Unsupported,
              "a stock of over a megabyte of names is not copied");
        run = SyntheticRun(random, 10u, 10u);
        run.map.stock.push_back({{"Not a block name", "", ""}, 1u});
        run.map.blocks[3].name = "Not a block name";
        Check(EncodeRunCode(run).problem.error == ShareCodeError::Unsupported,
              "a block named as a spelled stock entry is not copied");
        ShareSettings settings;
        settings.conditionScript = std::string(300u * 1024u, '#');
        Check(EncodeSettingsCode(settings).problem.error == ShareCodeError::Unsupported,
              "a condition script over 256 KiB is not copied");
        settings.conditionScript = std::string(200u * 1024u, '#');
        CheckSettingsRoundTrip(settings, "a 200 KiB condition script");
    }
    // A run is checked with memory for every tick to its result's time: no
    // code names more than 3 hours of them.
    {
        std::mt19937 random(6u);
        RunCode run = SyntheticRun(random, 10u, 10u);
        run.result.timeMs = kMaximumRunCodeTimeMs;
        const DecodedShareCode longest = DecodeShareCode(EncodeRunCode(run).text);
        Check(longest.run && *longest.run == run, "a run of 3 hours round-trips");
        run.result.timeMs = kMaximumRunCodeTimeMs + 1u;
        Check(EncodeRunCode(run).problem.error == ShareCodeError::Unsupported, "a longer run is not copied");
        for (const std::uint32_t timeMs : {kMaximumRunCodeTimeMs + 1u, 2147000000u, 0xffffffffu}) {
            const DecodedShareCode decoded = DecodeShareCode(EmptyRunCodeText(timeMs));
            Check(decoded.problem.error == ShareCodeError::Malformed && !decoded.run,
                  "a code with a result at " + std::to_string(timeMs) + " ms is refused");
        }
        Check(DecodeShareCode(EmptyRunCodeText(1000u)).run.has_value(), "the crafted code is right otherwise");
    }
    // A settings code naming a search, a pass or a target this version
    // doesn't know: refused with what it is.
    for (int part = 0; part < 3; ++part) {
        detail::Encoder encoder;
        detail::Coder coder(&encoder);
        detail::StringModel text;
        detail::BitModel hasSearch, hasPasses, hasTarget, idHashed;
        detail::UIntModel passCount;
        bool tooLong = false;
        coder.Direct(static_cast<std::uint32_t>(ShareCodeKind::Settings), 2u);
        coder.Bit(hasSearch, part == 0 ? 1 : 0);
        if (part != 0) {
            coder.Bit(hasPasses, part == 1 ? 1 : 0);
            if (part == 1) passCount.Code(coder, 1u);
            else coder.Bit(hasTarget, 1);
        }
        coder.Bit(idHashed, 0);
        text.Code(coder, "teleport-search", 64u, &tooLong);
        const DecodedShareCode decoded = DecodeShareCode(PayloadToShareText(encoder.Finish()));
        const char *const what = part == 0 ? "search" : part == 1 ? "pass" : "target";
        Check(decoded.problem.error == ShareCodeError::UnknownSetting &&
                      decoded.problem.detail.find(what) != std::string::npos &&
                      decoded.problem.detail.find("teleport-search") != std::string::npos,
              std::string("an unknown ") + what + " is refused: " + ShareCodeErrorMessage(decoded.problem));
    }
    // More settings for one search than any has.
    {
        detail::Encoder encoder;
        detail::Coder coder(&encoder);
        detail::StringModel text;
        detail::BitModel hasSearch, idHashed;
        detail::UIntModel changed;
        bool tooLong = false;
        coder.Direct(static_cast<std::uint32_t>(ShareCodeKind::Settings), 2u);
        coder.Bit(hasSearch, 1);
        coder.Bit(idHashed, 0);
        text.Code(coder, SearchAlgorithmRegistry().front().id, 64u, &tooLong);
        changed.Code(coder, 100000u);
        Check(ErrorOf(PayloadToShareText(encoder.Finish())) == ShareCodeError::Malformed,
              "a search with 100,000 settings is refused");
    }
    // Text longer than any code is refused before it is read.
    Check(ErrorOf("FT" + std::string(kMaximumShareFileBytes, ' ')) == ShareCodeError::TooLong, "text over 4 MiB");
    // The largest code allowed: every block and input there may be, read
    // back whole in well under a second.
    {
        std::mt19937 random(31u);
        RunCode run = SyntheticRun(random, 0x10000u, 0u);
        // any name of the table: the recent names are long and seldom in front
        const std::vector<std::string_view> &names = ShareBlockNames(run.map.map.collection);
        for (fvx::ChallengeBlock &block : run.map.blocks) block.name = std::string(names[random() % names.size()]);
        run.inputs.resize(1u << 20);
        for (std::size_t index = 0u; index < run.inputs.size(); ++index) {
            run.inputs[index].timeMs = static_cast<std::int64_t>(index) * 10;
            run.inputs[index].pressed = index % 2u == 0u;
        }
        const auto start = std::chrono::steady_clock::now();
        const ShareEncodeResult encoded = EncodeRunCode(run);
        const auto middle = std::chrono::steady_clock::now();
        const DecodedShareCode decoded = DecodeShareCode(encoded.text);
        const auto end = std::chrono::steady_clock::now();
        const double decodeSeconds = std::chrono::duration<double>(end - middle).count();
        std::printf("the largest code: %zu characters, encoded in %.2f s, decoded in %.2f s\n",
                    ShareTextCharacterCount(encoded.text),
                    std::chrono::duration<double>(middle - start).count(), decodeSeconds);
        Check(!encoded.problem && decoded.run && *decoded.run == run, "the largest code round-trips");
        run.map.blocks.emplace_back();
        run.map.blocks.back().name = run.map.blocks.front().name;
        Check(EncodeRunCode(run).problem.error == ShareCodeError::Unsupported, "one block more is not copied");
    }
}

// --- files ----------------------------------------------------------------------

void TestFiles() {
    std::mt19937 random(99u);
    const std::string code = EncodeRunCode(SyntheticRun(random, 80u, 80u)).text;
    Check(ShareTextFromBytes(code).text == code, "UTF-8 file");
    const ShareTextFile bom = ShareTextFromBytes("\xef\xbb\xbf" + code + "\r\n");
    Check(!bom.problem && !DecodeShareCode(bom.text).problem, "UTF-8 file with a BOM and CRLF");
    for (const bool little : {true, false}) {
        std::string utf16 = little ? "\xff\xfe" : "\xfe\xff";
        // Every character of a code is in the basic plane: one unit each.
        for (std::size_t byte = 0u; byte < code.size();) {
            const auto lead = static_cast<unsigned char>(code[byte]);
            std::uint32_t unit = 0u;
            if (lead < 0x80u) {
                unit = lead;
                byte += 1u;
            } else {
                unit = ((lead & 0x0fu) << 12) | ((static_cast<unsigned char>(code[byte + 1u]) & 0x3fu) << 6) |
                       (static_cast<unsigned char>(code[byte + 2u]) & 0x3fu);
                byte += 3u;
            }
            const char high = static_cast<char>(unit >> 8);
            const char low = static_cast<char>(unit & 0xffu);
            utf16.push_back(little ? low : high);
            utf16.push_back(little ? high : low);
        }
        const ShareTextFile file = ShareTextFromBytes(utf16);
        Check(!file.problem && file.text == code, little ? "UTF-16LE file" : "UTF-16BE file");
    }
    Check(ShareTextFromBytes(std::string("GBX\x06\0BUCR", 9)).problem.error == ShareCodeError::NotText,
          "a binary file");
    Check(ShareTextFromBytes("caf\xe9").problem.error == ShareCodeError::NotText, "a Latin-1 file");
    Check(ShareTextFromBytes(std::string(kMaximumShareFileBytes + 1u, ' ')).problem.error ==
                  ShareCodeError::FileTooLarge,
          "a file too large");

    const std::filesystem::path folder =
            std::filesystem::temp_directory_path() / ("forevertas-share-" + std::to_string(random()));
    std::filesystem::create_directories(folder);
    const std::filesystem::path path = folder / "message.txt";
    {
        std::ofstream stream(path, std::ios::binary);
        // Lines of 40 characters (each CJK character is 3 bytes).
        stream << code.substr(0u, 2u) << "\r\n";
        for (std::size_t start = 2u; start < code.size(); start += 120u) {
            stream << code.substr(start, 120u) << "\r\n";
        }
    }
    const ShareTextFile file = ReadShareTextFile(path.u8string());
    Check(!file.problem && !ParseShareText(file.text).problem, "a dropped message.txt");
    Check(ReadShareTextFile((folder / "missing.txt").u8string()).problem.error == ShareCodeError::FileUnreadable,
          "a missing file");
    std::filesystem::remove_all(folder);
}

void TestScripts() {
    const std::string script =
            "# a comment\n0.00 press up\n1.23-2.50 steer -12000\n3.00 rel up // done\n4.10 press enter\n"
            "5.00 gas 65536\n6.00 press left\n6.50 rel left\n7.00 press horn\n7.10 rel horn\n"
            "8.00 press key1\n8.10 press key2\n";
    std::string error;
    const std::optional<std::vector<ShareInput>> inputs = ShareInputsFromScript(script, &error);
    Check(inputs.has_value() && inputs->size() == 12u, "script commands: " + error);
    if (inputs) {
        const std::optional<std::vector<ShareInput>> again = ShareInputsFromScript(ShareInputsToScript(*inputs));
        Check(again && *again == *inputs, "script text round trip");
    }
    Check(!ShareInputsFromScript("1.234 press up", &error) && !error.empty(), "a script error is reported");
}

}  // namespace

int main() {
    TestRunRoundTrips();
    TestSettingsRoundTrips();
    TestSettingsCodeDefaults();
    TestErrors();
    TestLimits();
    TestFiles();
    TestScripts();
    if (failures != 0) {
        std::fprintf(stderr, "%d share code checks failed\n", failures);
        return 1;
    }
    std::printf("share code tests passed\n");
    return 0;
}
