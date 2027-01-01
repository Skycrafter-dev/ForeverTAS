#pragma once

// Host for voice understanding modules (WebAssembly, interface 1: docs/VOICE_MODULES.md).
// A module is pure computation: zero imports, so it can only read what the host writes into its
// memory and return JSON. Every call has a fuel budget (WAMR instruction count, the same on every
// CPU and OS); a trap, an exhausted budget or a malformed answer means "no answer from this module".

#include "app/voice_answer_check.h"
#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace forevertas::app {

namespace voice_wasm {
inline constexpr int kInterface = 1;
inline constexpr std::int64_t kFuelUnderstand = 60'000'000;  // per request (alloc + understand + free)
inline constexpr std::int64_t kFuelInit = 400'000'000;       // _initialize + fv_init (once per load)
inline constexpr std::int64_t kFuelInfo = 2'000'000;
inline constexpr std::int64_t kFuelSelftest = 20'000'000;    // producing the case list
inline constexpr std::uint32_t kMaxPages = 512;              // 32 MiB of linear memory
inline constexpr qsizetype kMaxModuleBytes = 16 * 1024 * 1024;
inline constexpr qsizetype kMaxRequest = 256 * 1024;
inline constexpr qsizetype kMaxCapabilities = 1024 * 1024;
inline constexpr qsizetype kMaxUnderstandOut = 64 * 1024;
inline constexpr qsizetype kMaxInitOut = 8 * 1024;
inline constexpr qsizetype kMaxInfoOut = 8 * 1024;
inline constexpr qsizetype kMaxSelftestOut = 4 * 1024 * 1024;
inline constexpr int kMaxSteps = 16;
inline constexpr int kMaxOptions = 8;
inline constexpr int kFaultsBeforeSkip = 3;  // per module and session; a request that is too much for it is no fault
// Identifies the interpreter build, its fuel accounting and the budgets (part of every cached load verdict).
QString hostVersion();
// Checks only (ForeverTAS --check-voice-module with FV_CHECK_FUEL_SCALE): multiplies every budget so a
// module author can measure true worst cases. A call never gets more than 2^31-1 instructions.
void setFuelScaleForChecks(int scale);
std::int64_t fuelBudget(std::int64_t base);
// A module check on this thread (VoiceModule::load's self-test) stops before its next case once *stop is
// true: the app is closing and nobody waits for the verdict. Null: never stops.
void setCheckStop(const std::atomic<bool> *stop);
bool checkStopRequested();
}  // namespace voice_wasm

struct VoiceWasmCall {
    enum class Status { Ok, Trap, Fuel, BadResult, TooManySteps };  // (the last: VoiceModule only)
    Status status = Status::Trap;
    QByteArray out;          // the module's JSON (Ok only)
    QString error;           // why not Ok
    std::int64_t fuel = 0;   // instructions used
    bool ok() const { return status == Status::Ok; }
};

// One instantiated module. Not thread-safe: the owner serialises calls.
class VoiceWasmInstance {
public:
    // Checks the binary (size, zero imports, no start function, memory export with a maximum
    // <= kMaxPages, the interface-1 exports with their exact signatures) and instantiates it.
    static std::unique_ptr<VoiceWasmInstance> create(const QByteArray &wasm, QString *error);
    ~VoiceWasmInstance();
    VoiceWasmInstance(const VoiceWasmInstance &) = delete;
    VoiceWasmInstance &operator=(const VoiceWasmInstance &) = delete;

    // `_initialize` (when exported) and fv_init within one kFuelInit budget.
    VoiceWasmCall init(const QByteArray &capabilities);
    VoiceWasmCall interfaceVersion(int *version);
    VoiceWasmCall info();
    VoiceWasmCall selftest();
    VoiceWasmCall understand(const QByteArray &request);

private:
    struct Impl;
    explicit VoiceWasmInstance(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> d;
};

struct VoiceModuleInfo {
    QString name, version, builtFrom, changelog;
    int interfaceVersion = 0;  // fv_info's "interface" (a member called interface breaks on Windows: combaseapi.h defines it)
    QStringList required, optional;  // "requires" and "optional" of fv_info
    int selftestCases = 0;
    QJsonObject raw;
};

VoiceModuleInfo parseVoiceModuleInfo(const QJsonObject &info);

struct VoiceSelftestSummary {
    int cases = 0, ran = 0, skipped = 0, passed = 0;
    std::int64_t maxFuel = 0;      // largest fv_understand fuel among the cases
    std::int64_t initFuel = 0;
    qint64 elapsedMs = 0;
    QString failure;               // first failing case, empty when all passed
};

// The app's own check of a response to `request` against its action surface (types, ranges,
// refs, the one changing step rule, stale answers). Empty string = acceptable.
using VoiceResponseValidator = std::function<QString(const QJsonObject &response, const QJsonObject &request)>;

struct VoiceAnswer {
    VoiceWasmCall::Status status = VoiceWasmCall::Status::Trap;
    QJsonObject response;          // shape-checked response (Ok only)
    QString error;
    std::int64_t fuel = 0;
    qint64 elapsedUs = 0;
    QString module;                // label of the module that answered (chain)
    bool ok() const { return status == VoiceWasmCall::Status::Ok; }
    // The request asked for more than one request can do (out of fuel, or a well-formed program of more than
    // kMaxSteps steps): no fault of the module, and the user can say it in shorter steps.
    bool tooMuch() const { return status == VoiceWasmCall::Status::Fuel || status == VoiceWasmCall::Status::TooManySteps; }
};

// A verified, loaded module.
class VoiceModule {
public:
    struct LoadResult {
        bool ok = false;
        QString reason;            // first failed check, for the log and the picker
        VoiceModuleInfo info;
        VoiceSelftestSummary selftest;
        QByteArray sha256;         // hex of the module bytes
    };
    // Instantiates, checks the interface and `requires`, runs fv_init with the app's
    // capabilities document and every self-test case (sec. 6 of the interface). Every self-test answer
    // must pass the app validator (CheckVoiceAnswer with the same capabilities document); `validator`
    // adds the caller's own checks and may be empty.
    // `runSelftest` false: only when this module already passed with these capabilities and this
    // host version (the result is deterministic, so the caller may cache it).
    static std::unique_ptr<VoiceModule> load(const QByteArray &wasm, const QByteArray &capabilities,
                                             const VoiceResponseValidator &validator, LoadResult *result,
                                             bool runSelftest = true);

    // One request (interface sec. 4) -> one response (sec. 5), shape-checked; the app validator
    // is the caller's next step. A fault or an answer that is tooMuch() discards the instance; the next call rebuilds it.
    VoiceAnswer understand(const QByteArray &request);

    const VoiceModuleInfo &info() const { return info_; }
    const QByteArray &sha256() const { return sha256_; }
    // The answer rules from the capabilities document it was loaded with.
    const VoiceAnswerRules &rules() const { return rules_; }
    int faults() const { return faults_; }

private:
    VoiceModule() = default;
    bool rebuild(QString *error);
    std::mutex mutex_;
    QByteArray wasm_, capabilities_, sha256_;
    VoiceModuleInfo info_;
    VoiceAnswerRules rules_;
    std::unique_ptr<VoiceWasmInstance> instance_;
    int faults_ = 0;
};

// Modules in order of preference (selected, previous, bundled). A request goes to the first
// module that is not skipped; on a fault it goes to the next one, with the same request.
class VoiceModuleChain {
public:
    struct Entry {
        QString label;                         // e.g. "0.5.1", "0.5.0 (previous)", "bundled"
        std::shared_ptr<VoiceModule> module;
    };
    void setEntries(std::vector<Entry> entries);
    // Each module's answer must pass the app validator (CheckVoiceAnswer, the module's capabilities
    // document); `validator` adds the caller's checks (e.g. the app's current context revision).
    // A rejected answer goes to the next module; it is not counted in faults().
    // No answer: the first one that is tooMuch(), else what the last module did.
    VoiceAnswer understand(const QByteArray &request, const VoiceResponseValidator &validator = {});
    std::vector<Entry> entries() const;

private:
    mutable std::mutex mutex_;
    std::vector<Entry> entries_;
};

// Shape of a response (interface sec. 5) for the given request; empty when acceptable. *tooManySteps: the only thing
// wrong is that its program has more than kMaxSteps steps.
QString checkVoiceResponseShape(const QJsonObject &response, const QJsonObject &request, bool *tooManySteps = nullptr);

QByteArray sha256Hex(const QByteArray &bytes);

}  // namespace forevertas::app
