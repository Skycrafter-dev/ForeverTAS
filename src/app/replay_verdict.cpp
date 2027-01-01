#include "app/replay_verdict.h"

#include <algorithm>
#include <cstdio>
#include <iostream>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <sys/resource.h>
#endif

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <forevervalidator/json.h>
#include <forevervalidator/native.h>
#include <forevervalidator/validation.h>

#include "diagnostics/diagnostics_log.h"
#include "replay_file_io.h"
#include "viewer/viewer_shutdown.h"

namespace forevertas::app {
namespace {

constexpr int kLongestCheckMs = 5 * 60 * 1000;

QString Seconds(const QJsonValue &milliseconds) {
    return QStringLiteral("%1 s").arg(milliseconds.toDouble() / 1000.0, 0, 'f', 2);
}

// Comes behind "Valid when".
QString CaveatWords(const QJsonObject &caveat) {
    const QString kind = caveat.value(QStringLiteral("kind")).toString();
    const QJsonValue recorded = caveat.value(QStringLiteral("recorded_ms"));
    if (kind == QLatin1String("countdown_length")) {
        return QStringLiteral("the countdown is %1 (the game itself expects %2)")
                .arg(Seconds(recorded), Seconds(caveat.value(QStringLiteral("stock_ms"))));
    }
    if (kind == QLatin1String("map_world")) {
        const QString version = caveat.value(QStringLiteral("version")).toString();
        return QStringLiteral("the map is played with TMUnlimiter%1").arg(version.isEmpty() ? QString() : u' ' + version);
    }
    if (kind == QLatin1String("map_file")) return QStringLiteral("the map comes from your own file of it");
    if (kind == QLatin1String("race_clock")) {
        return recorded.isDouble() ? QStringLiteral("the map had been open for %1 before the race").arg(Seconds(recorded))
                                   : QStringLiteral("the map had been open for a while before the race");
    }
    if (kind == QLatin1String("recording_clock")) {
        return QStringLiteral("the clock of the server showed %1 at the start").arg(Seconds(recorded));
    }
    if (kind == QLatin1String("frame_times")) {
        return QStringLiteral("the game draws its frames at the same moments as when the run was driven");
    }
    if (kind == QLatin1String("random_numbers")) {
        return QStringLiteral("the scripts of the map draw the same random numbers as when the run was driven");
    }
    if (kind == QLatin1String("script_state")) return QStringLiteral("the scripts of the map go on from an earlier try");
    return QStringLiteral("something is as it was when the run was driven");
}

bool IsPuzzleMap(const QJsonValue &caveat) {
    return caveat.toObject().value(QStringLiteral("kind")) == QLatin1String("puzzle_map");
}

bool IsOnPuzzleMap(const QJsonObject &report) {
    const QJsonArray caveats = report.value(QStringLiteral("caveats")).toArray();
    return std::any_of(caveats.begin(), caveats.end(), IsPuzzleMap);
}

QString InvalidWords(const QJsonObject &report) {
    const QString kind = report.value(QStringLiteral("reason")).toObject().value(QStringLiteral("kind")).toString();
    if (kind == QLatin1String("wrong_simulation")) {
        const QJsonValue at = report.value(QStringLiteral("first_divergence")).toObject().value(QStringLiteral("ghost_t_ms"));
        return at.isDouble() ? QStringLiteral("Invalid: with these inputs the car leaves the recorded run at %1.").arg(Seconds(at))
                             : QStringLiteral("Invalid: with these inputs the car leaves the recorded run.");
    }
    const QJsonObject reason = report.value(QStringLiteral("reason")).toObject();
    if (kind == QLatin1String("state_reloaded")) {
        return QStringLiteral("Invalid: at %1 the recorded car jumps back to an earlier state without a respawn, so another "
                              "program loaded a saved state.")
                .arg(Seconds(reason.value(QStringLiteral("at_ms"))));
    }
    if (kind == QLatin1String("position_written")) {
        return QStringLiteral("Invalid: at %1 the recorded car jumps to another place without a respawn, which the game "
                              "itself does not do.")
                .arg(Seconds(reason.value(QStringLiteral("at_ms"))));
    }
    if (kind == QLatin1String("other_game_version")) {
        return QStringLiteral("Invalid: with these inputs the car leaves the recorded run. The replay was recorded with version "
                              "%1 of the game, from before its release, which probably calculated a little differently.")
                .arg(reason.value(QStringLiteral("version")).toString());
    }
    if (kind == QLatin1String("race_time_mismatch"))
        return QStringLiteral("Invalid: with these inputs the race ends at another time than in the replay.");
    if (kind == QLatin1String("expecting_completed_race"))
        return QStringLiteral("Invalid: with these inputs the car does not finish.");
    if (kind == QLatin1String("respawn_count_mismatch"))
        return QStringLiteral("Invalid: with these inputs the car respawns more or less often than in the replay.");
    if (kind == QLatin1String("stunts_score_mismatch"))
        return QStringLiteral("Invalid: these inputs give another Stunts score than in the replay.");
    if (kind == QLatin1String("scripted_replay"))
        return QStringLiteral("Invalid as a record: the inputs were made with a tool. They do give the recorded run.");
    if (kind == QLatin1String("incompatible_replay_version"))
        return QStringLiteral("Invalid: the game does not check replays of such an old version.");
    return QStringLiteral("Invalid.");
}

QString Key(const QString &packsDirectory, const QString &replay) {
    const QFileInfo file(replay);
    return QStringList{packsDirectory, file.absoluteFilePath(), QString::number(file.size()),
                       QString::number(file.lastModified().toMSecsSinceEpoch())}
            .join(QLatin1Char('\n'));
}

void LowerPriority() {
#if defined(_WIN32)
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
#else
    static_cast<void>(setpriority(PRIO_PROCESS, 0, 10));
#endif
}

}  // namespace

QString ReplayVerdictText(const QJsonObject &report) {
    const QString status = report.value(QStringLiteral("status")).toString();
    if (status == QLatin1String("invalid")) return InvalidWords(report);
    if (status != QLatin1String("valid")) return {};
    const bool puzzle = IsOnPuzzleMap(report);
    QStringList words;
    for (const QJsonValue &caveat : report.value(QStringLiteral("caveats")).toArray()) {
        if (!IsPuzzleMap(caveat)) words.append(CaveatWords(caveat.toObject()));
    }
    const QString unchecked = QStringLiteral("The game itself does not check replays of Puzzle maps.");
    if (words.isEmpty()) {
        return puzzle ? QStringLiteral("Valid: these inputs give the recorded run. ") + unchecked
                      : QStringLiteral("Valid: the game accepts this replay.");
    }
    QString list = words.takeLast();
    if (!words.isEmpty()) list = words.join(QStringLiteral(", ")) + QStringLiteral(", and ") + list;
    return QStringLiteral("Valid when %1. %2")
            .arg(list, puzzle ? unchecked : QStringLiteral("The game's own check does not accept it."));
}

QString ReplayVerdictLabel(const QJsonObject &report) {
    const QString status = report.value(QStringLiteral("status")).toString();
    if (status == QLatin1String("invalid")) return QStringLiteral("Replay: invalid");
    if (status != QLatin1String("valid")) return {};
    const qsizetype caveats = report.value(QStringLiteral("caveats")).toArray().size();
    return caveats == (IsOnPuzzleMap(report) ? 1 : 0) ? QStringLiteral("Replay: valid")
                                                      : QStringLiteral("Replay: valid with conditions");
}

QJsonObject ReplayVerdictSummary(const QJsonObject &report) {
    QJsonObject summary;
    for (const QString &field : {QStringLiteral("status"), QStringLiteral("caveats"), QStringLiteral("reason")}) {
        if (report.contains(field)) summary.insert(field, report.value(field));
    }
    return summary;
}

int RunValidateCli() {
#if defined(_WIN32)
    // The application is a GUI executable on Windows: see RunSearchCli.
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        std::FILE *stream = nullptr;
        if (_fileno(stdout) < 0) freopen_s(&stream, "CONOUT$", "w", stdout);
        if (_fileno(stderr) < 0) freopen_s(&stream, "CONOUT$", "w", stderr);
    }
#endif
    QCommandLineParser parser;
    parser.setApplicationDescription(
            QStringLiteral("Check whether a replay is valid and print the report as JSON. "
                           "Exit status: 0 valid, 1 invalid, 2 not checked."));
    parser.addHelpOption();
    const QCommandLineOption validate(QStringLiteral("validate"), QStringLiteral("Replay to check."), QStringLiteral("file"));
    const QCommandLineOption packs(QStringLiteral("packs"), QStringLiteral("Installed TrackMania Packs directory."),
                                   QStringLiteral("dir"));
    const QCommandLineOption background(QStringLiteral("background"),
                                        QStringLiteral("Leave the processor to other programs."));
    parser.addOptions({validate, packs, background});
    const bool parsed = parser.parse(QCoreApplication::arguments());
    if (parser.isSet(QStringLiteral("help"))) {
        std::cout << parser.helpText().toStdString();
        return 0;
    }
    if (!parsed || !parser.positionalArguments().isEmpty() || !parser.isSet(packs)) {
        std::cerr << (parsed ? "Use --validate FILE --packs DIR." : parser.errorText().toStdString()) << '\n';
        return 2;
    }
    if (parser.isSet(background)) LowerPriority();

    using namespace forevervalidator;
    const std::string path = QFileInfo(parser.value(validate)).absoluteFilePath().toUtf8().toStdString();
    const ReplayIdentity identity{path};
    const auto fail = [](const ValidationError &error) {
        const Result<std::string> text = SerializeValidationError(error);
        std::cout << (text ? text.Value() : std::string("{}")) << std::endl;
        return 2;
    };
    const Result<AssetBytes> bytes = ReadReplayFileUtf8(path, identity);
    if (!bytes) return fail(bytes.Error());
    Result<AssetSource> source = OpenInstalledPackDirectory(parser.value(packs).toUtf8().toStdString());
    if (!source) return fail(source.Error());
    Result<ValidationContext> context = CreateValidationContext(std::move(source).Value());
    if (!context) return fail(context.Error());
    ValidationOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    const Result<ValidationReport> report =
            ValidateReplay(context.Value(), {bytes.Value().data(), bytes.Value().size()}, identity, options);
    if (!report) return fail(report.Error());
    const Result<std::string> text = SerializeValidationReport(report.Value());
    if (!text) return fail(text.Error());
    std::cout << text.Value() << std::endl;
    return report.Value().valid ? 0 : 1;
}

ReplayVerdicts &ReplayVerdicts::Instance() {
    static ReplayVerdicts verdicts;
    return verdicts;
}

ReplayVerdicts::ReplayVerdicts() {
    limit_.setSingleShot(true);
    connect(&limit_, &QTimer::timeout, this, [this] {
        diagnostics::Log("replay check: ended after %d s without an answer", kLongestCheckMs / 1000);
        finish({});
    });
}

void ReplayVerdicts::enable(const QString &program) { program_ = program; }

void ReplayVerdicts::check(const QString &packsDirectory, const QString &replay) {
    // (a map has nothing to check)
    if (program_.isEmpty() || !replay.endsWith(QStringLiteral(".Replay.Gbx"), Qt::CaseInsensitive)) return;
    const Check next{Key(packsDirectory, replay), packsDirectory, replay};
    if (reports_.contains(next.key) || (process_ != nullptr && current_.key == next.key)) return;
    for (const Check &waiting : waiting_) {
        if (waiting.key == next.key) return;
    }
    // the one opened last is the one that is looked at
    waiting_.prepend(next);
    startNext();
    emit changed();
}

void ReplayVerdicts::stop() {
    waiting_.clear();
    if (process_ == nullptr) return;
    process_->disconnect(this);
    process_->kill();
    process_->waitForFinished(1000);
}

QJsonObject ReplayVerdicts::report(const QString &packsDirectory, const QString &replay) const {
    return reports_.value(Key(packsDirectory, replay));
}

bool ReplayVerdicts::checking(const QString &packsDirectory, const QString &replay) const {
    const QString key = Key(packsDirectory, replay);
    if (process_ != nullptr && current_.key == key) return true;
    return std::any_of(waiting_.begin(), waiting_.end(), [&key](const Check &check) { return check.key == key; });
}

void ReplayVerdicts::startNext() {
    if (process_ != nullptr || waiting_.isEmpty()) return;
    current_ = waiting_.takeFirst();
    process_ = new QProcess(this);
    process_->setStandardErrorFile(QProcess::nullDevice());
    connect(process_, &QProcess::finished, this, [this](int, QProcess::ExitStatus status) {
        finish(status == QProcess::NormalExit
                       ? QJsonDocument::fromJson(process_->readAllStandardOutput()).object()
                       : QJsonObject());
    });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finish({});
    });
    limit_.start(kLongestCheckMs);
    viewer::StartBoundProcess(*process_, program_,
                              {QString::fromLatin1(kValidateArgument), current_.replay, QStringLiteral("--packs"),
                               current_.packsDirectory, QStringLiteral("--background")});
}

void ReplayVerdicts::finish(const QJsonObject &report) {
    limit_.stop();
    process_->disconnect(this);
    if (process_->state() != QProcess::NotRunning) process_->kill();
    process_->deleteLater();
    process_ = nullptr;
    reports_.insert(current_.key, report);
    diagnostics::Log("replay check: %s",
                     QJsonDocument(ReplayVerdictSummary(report)).toJson(QJsonDocument::Compact).constData());
    startNext();
    emit changed();
}

}  // namespace forevertas::app
