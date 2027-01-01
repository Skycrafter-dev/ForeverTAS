#include "app/search_diagnostic.h"

#include "searches/search_algorithm.h"

#include <QRegularExpression>

#include <initializer_list>
#include <string>

namespace forevertas::app {
namespace {

bool ContainsAny(const QString &text,
                 std::initializer_list<const char *> needles,
                 Qt::CaseSensitivity sensitivity = Qt::CaseSensitive) {
    for (const char *needle : needles) {
        if (text.contains(QLatin1String(needle), sensitivity)) return true;
    }
    return false;
}

bool StartsWithAny(const QString &text,
                   std::initializer_list<const char *> prefixes,
                   Qt::CaseSensitivity sensitivity = Qt::CaseSensitive) {
    for (const char *prefix : prefixes) {
        if (text.startsWith(QLatin1String(prefix), sensitivity)) return true;
    }
    return false;
}

// Behind "TMUnlimiter" in a sentence.
QString TMUnlimiterWords(const QString &feature) {
    if (feature == QLatin1String("changed-blocks")) return QStringLiteral("block changes");
    if (feature == QLatin1String("changed-decoration")) return QStringLiteral("scenery changes");
    if (feature == QLatin1String("moving-blocks")) return QStringLiteral("moving blocks");
    if (feature == QLatin1String("custom-blocks")) return QStringLiteral("custom blocks");
    if (feature == QLatin1String("triggers")) return QStringLiteral("triggers");
    if (feature == QLatin1String("scripts")) return QStringLiteral("scripts");
    if (feature == QLatin1String("random-start")) return QStringLiteral("random starts");
    return QStringLiteral("features of a newer version");
}

constexpr char MissingBlocksHelp[] =
        "Blocks made by players go into the Blocks folder of your TrackMania documents; "
        "blocks of other environments need the Packs folder of TrackMania United.";

QString ShortList(const QStringList &names) {
    constexpr qsizetype shown = 4;
    QString list = names.mid(0, shown).join(QStringLiteral(", "));
    if (names.size() > shown) list += QStringLiteral(" and %1 more").arg(names.size() - shown);
    return list;
}

QString MissingBlocksSentence(const QStringList &names) {
    return QStringLiteral("ForeverTAS did not find these blocks of the map: %1.").arg(ShortList(names));
}

QString MissingTexturesSentence(const QStringList &names) {
    return QStringLiteral("ForeverTAS did not find these textures of the map's blocks: %1. "
                          "Put them into the Blocks/Textures folder of your TrackMania documents. "
                          "Without them the In-game view shows these blocks in white; runs are not affected.")
            .arg(ShortList(names));
}

// Simulated, but a recording lacks something that such a map uses.
struct Unstored {
    const char *feature;
    const char *sentence;
};
constexpr Unstored UnstoredFeatures[] = {
        {"magnets",
         "This map uses TMUnlimiter magnets. Their pull depends on the frame rate of the PC a run is driven on, which "
         "a replay does not store, so ForeverTAS may not reproduce runs exactly."},
        {"car-collisions",
         "On this map players on a server can push each other's cars. A replay holds only one car, so ForeverTAS "
         "cannot reproduce a run in which another player hit it."},
        {"unstored-input",
         "The TMUnlimiter scripts of this map can use things that a replay does not store: random numbers, keys they "
         "switch off, the mouse, the state of a server, or the frame rate of the PC a run is driven on. ForeverTAS may "
         "not reproduce runs exactly."},
};

// Takes these features out of the list.
QStringList TakeUnstoredSentences(QStringList &features) {
    QStringList sentences;
    for (const Unstored &unstored : UnstoredFeatures) {
        if (features.removeAll(QLatin1String(unstored.feature)) != 0) {
            sentences.append(QLatin1String(unstored.sentence));
        }
    }
    return sentences;
}

QString TMUnlimiterSentence(QStringList features) {
    const QStringList unstored = TakeUnstoredSentences(features);
    if (features.isEmpty() && !unstored.isEmpty()) return unstored.first();
    QStringList words;
    for (const QString &feature : features) words.append(TMUnlimiterWords(feature));
    QString list = words.takeLast();
    if (!words.isEmpty()) list = words.join(QStringLiteral(", ")) + QStringLiteral(" and ") + list;
    return QStringLiteral("This map uses TMUnlimiter %1, which ForeverTAS cannot simulate yet.").arg(list);
}

struct Explanation {
    QString category;
    QString reason;
    QString guidance;
};

// Rules match phrases from ForeverTAS and ForeverValidator diagnostics, not
// incidental words in paths or user scripts. Messages are wrapped in step
// prefixes ("<step> failed: <cause>"), so most rules look for the cause
// anywhere in the text. The first matching rule wins, so specific causes come
// before the generic step prefixes.
Explanation Explain(const QString &details) {
    if (ContainsAny(details, {"no iteration satisfied the selected evaluation target",
                              "no attempt satisfied the custom target"})) {
        return {QStringLiteral("no-result"),
                QStringLiteral("No attempt reached the target."),
                QStringLiteral("None of the tried inputs met the target and its conditions. Use \"Evaluate base\" to see what the base inputs reach. Then loosen the conditions or widen the target's time window.")};
    }
    // (ComputeModules::UnavailableText)
    static const QRegularExpression noModule(QStringLiteral(
            "(?:CUDA|HIP) is (?:not installed|installed but could not be loaded)\\."));
    if (const auto found = noModule.match(details); found.hasMatch()) {
        return {QStringLiteral("gpu-module"), found.captured(),
                details.mid(found.capturedEnd()).section(QStringLiteral(" (Message: "), 0, 0).trimmed()};
    }
    if (ContainsAny(details, {"Could not save ", "Could not create session directory",
                              "Restart result already exists"})) {
        return {QStringLiteral("storage"),
                QStringLiteral("The result could not be saved."),
                QStringLiteral("Check that the disk has free space and that ForeverTAS is allowed to write to the folder in the details. Copy your best inputs before you close the app.")};
    }
    if (details.contains(QLatin1String("parity error"))) {
        return {QStringLiteral("gpu-parity"),
                QStringLiteral("The GPU and the CPU got different results for the same inputs."),
                QStringLiteral("This is a bug in the GPU physics, so the search stopped. The inputs the GPU found are not lost: \"Keep inputs\" makes them your base, and they drive as the CPU says in the details. Search on the CPU for this one (untick the graphics card under Devices), and please report the problem with the details.")};
    }
    if (details.contains(QLatin1String("is another version of the game's"))) {
        return {QStringLiteral("remote-game"),
                QStringLiteral("The other PC has a different game install than yours."),
                QStringLiteral("Its game files differ from yours (for example United Forever on one PC and Nations Forever on the other, or another game update), so it can't run your map the same way. Search on PCs with the same game, or stop using that PC for this search.")};
    }
    if (details.contains(QLatin1String("this computer builds another map from this replay"))) {
        return {QStringLiteral("remote-map"),
                QStringLiteral("The other PC gets a different map from this replay than yours."),
                QStringLiteral("Some TMUnlimiter maps need more than the replay: blocks made by players (Blocks folder of the TrackMania documents), the original map file (Tracks folder) or the packs of TrackMania United. Both PCs need the same files. Copy them to the PC that lacks them and start ForeverTAS there again, or search without that PC.")};
    }
    if (details.contains(QLatin1String("its driver probably reset it")) ||
        details.contains(QLatin1String("the driver reset the card"))) {
        return {QStringLiteral("gpu-reset"),
                QStringLiteral("The graphics driver restarted the graphics card during the search."),
                QStringLiteral("Close ForeverTAS and start it again before you search on the graphics card: your inputs, settings and results are kept. If it happens again, search on the CPU and send the log.")};
    }
    if (details.contains(QLatin1String("the graphics card is unusable until ForeverTAS starts again"))) {
        return {QStringLiteral("gpu-restart"),
                QStringLiteral("The graphics card hit an error that only restarting ForeverTAS clears."),
                QStringLiteral("Close ForeverTAS and start it again: your inputs, settings and results are kept. If it happens again on this map, search on the CPU for it.")};
    }
    if (ContainsAny(details, {"cudaErrorLaunchTimeout", "hipErrorLaunchTimeOut",
                              "launch timed out"})) {
        return {QStringLiteral("gpu-time-limit"),
                QStringLiteral("The graphics card took too long on one step."),
                QStringLiteral("The graphics card also draws your screen, so the system stops GPU work that runs too long. Under Devices, open the card's settings and tick \"Choose the number of attempts at once\", or lower \"Attempts at once\". If it still happens, search on the CPU.")};
    }
    const bool gpuText = ContainsAny(details, {"CUDA", "HIP", "GPU"});
    if (ContainsAny(details, {"memory headroom", "CUDA free memory", "GPU memory limits",
                              "cudaErrorMemoryAllocation", "hipErrorOutOfMemory"}) ||
        (gpuText && details.contains(QLatin1String("allocation failed")) &&
         !details.contains(QLatin1String("host allocation failed")))) {
        return {QStringLiteral("gpu-memory"),
                QStringLiteral("The graphics card does not have enough free memory."),
                QStringLiteral("Close other programs that use the graphics card, such as games, browsers or video players. The In-game view keeps the map of each open tab on the graphics card too: close tabs you don't need, or use the Simplified view. You can also lower the card's \"Attempts at once\" (under Devices), or search on the CPU.")};
    }
    if (ContainsAny(details, {"bad_alloc", "allocation failed", "could not allocate"},
                    Qt::CaseInsensitive)) {
        return {QStringLiteral("memory"),
                QStringLiteral("The computer ran out of memory."),
                QStringLiteral("Close other programs and try again. Lowering a card's \"Attempts at once\" or the CPU's \"Worker threads\" (under Devices) also uses less memory.")};
    }
    if (details.contains(QLatin1String("unsupported_physics_transition"))) {
        return {QStringLiteral("gpu-physics"),
                QStringLiteral("The run reached physics that the GPU does not support yet."),
                QStringLiteral("This can happen with water, dirt slides, burnouts, donuts or unusual collisions. Search on the CPU for this one (untick the graphics card under Devices).")};
    }
    if (details.contains(QLatin1String("capacity_exceeded"))) {
        return {QStringLiteral("gpu-capacity"),
                QStringLiteral("An attempt needed more room than the GPU search has."),
                QStringLiteral("Lower the input density or the insertion counts, or search on the CPU.")};
    }
    if (ContainsAny(details, {"simulation scope is unsupported",
                              "supports only certified map and vehicle"})) {
        return {QStringLiteral("gpu-map"),
                QStringLiteral("GPU physics cannot simulate this map."),
                QStringLiteral("Search on the CPU for this map (untick the graphics card under Devices).")};
    }
    if (ContainsAny(details, {"search prerequisites are not ready", "support is not compiled",
                              "unavailable in a CPU-only build", "selected GPU backend is not compiled",
                              "-capable devices", "compute capability",
                              "sandbox simulation could not start"})) {
        return {QStringLiteral("gpu-unavailable"),
                QStringLiteral("The graphics card backend could not start."),
                QStringLiteral("Update the graphics driver and restart ForeverTAS, or search on the CPU.")};
    }
    if (ContainsAny(details, {"cudaError", "CUDA error", "hipError", "HIP error",
                              "device_failure", "search batch status: unknown"})) {
        return {QStringLiteral("gpu-error"),
                QStringLiteral("The graphics card reported an error."),
                QStringLiteral("Restart ForeverTAS and try again. If it happens again, update the graphics driver or search on the CPU, and report the problem with the details.")};
    }
    if (StartsWithAny(details, {"unsupported "}, Qt::CaseInsensitive) ||
        ContainsAny(details, {"backend is not available", "backend is not supported",
                              "does not support evaluator", "does not support modifier",
                              "does not support search algorithm",
                              "GPU custom targets support at most", "scripted GPU target",
                              "condition program must contain",
                              "smooth-steering weight table is too large"})) {
        return {QStringLiteral("capability"),
                QStringLiteral("A ticked device can't run this setup."),
                QStringLiteral("Search on the CPU alone, or change the target or modifier named in the details.")};
    }
    if (ContainsAny(details, {"-event limit", "-command limit", "128 MiB limit"})) {
        return {QStringLiteral("limits"),
                QStringLiteral("The search has more inputs than it can handle."),
                QStringLiteral("Use fewer inputs: lower the input density or the insertion counts, or use a smaller deformation radius or count.")};
    }
    static const QRegularExpression scriptLine(
            QStringLiteral("(?:^|: )(Line [0-9]+: [^\\n]*)"));
    if (const auto line = scriptLine.match(details); line.hasMatch()) {
        QString message = line.captured(1).trimmed();
        if (!message.endsWith(QLatin1Char('.'))) message += QLatin1Char('.');
        return {QStringLiteral("script"),
                QStringLiteral("The base input script has a mistake."),
                QStringLiteral("%1 Fix that line, then try again.").arg(message)};
    }
    if (ContainsAny(details, {"Simulation horizon must be", "does not fit the Simulation horizon",
                              "exceeds the Simulation horizon", "not aligned to the search tick",
                              "timeline is out of range", "search times are invalid",
                              "modifier window does not intersect", "invalid observation plan",
                              "must begin on or after the first whole tick",
                              "cannot be partitioned at the mutable boundary"})) {
        return {QStringLiteral("time-window"),
                QStringLiteral("The search times do not fit together."),
                QStringLiteral("Check that the modifier and target times fall inside the run, and that \"Search end\" comes after them. Then try again.")};
    }
    if (ContainsAny(details, {"sandbox state is incompatible:",
                              "sandbox state cursor is incompatible",
                              "sandbox state has no runtime clone"})) {
        return {QStringLiteral("state-compatibility"),
                QStringLiteral("Saved simulation data does not match the current settings."),
                QStringLiteral("Start a new search. If this keeps happening, report the problem with the details.")};
    }
    if (ContainsAny(details, {"pack directory", "packs directory",
                              "sandbox assets could not be prepared", "installed-pack asset"},
                    Qt::CaseInsensitive)) {
        return {QStringLiteral("assets"),
                QStringLiteral("The game files could not be read."),
                QStringLiteral("Check that \"Packs directory\" points to the Packs folder of TrackMania United Forever, which holds files such as Stadium.pak, and that the game is fully installed.")};
    }
    if (details.contains(QLatin1String("scenario route is unsupported"))) {
        return {QStringLiteral("unsupported-map"),
                QStringLiteral("ForeverTAS does not support this map's environment, car or game mode."),
                QStringLiteral("Choose a different replay or map.")};
    }
    static const QRegularExpression unlimiter(
            QStringLiteral("TMUnlimiter content not simulated: ([a-z-]+(?:, [a-z-]+)*)"));
    if (const auto found = unlimiter.match(details); found.hasMatch()) {
        return {QStringLiteral("tmunlimiter"),
                TMUnlimiterSentence(found.captured(1).split(QStringLiteral(", "))),
                QStringLiteral("Choose a different replay or map.")};
    }
    static const QRegularExpression missing(QStringLiteral("blocks missing: ([^;\\n]+)"));
    if (const auto found = missing.match(details); found.hasMatch()) {
        return {QStringLiteral("missing-blocks"),
                MissingBlocksSentence(found.captured(1).split(QStringLiteral(", "))),
                QString::fromLatin1(MissingBlocksHelp)};
    }
    if (details.contains(QLatin1String("map has no start"))) {
        return {QStringLiteral("no-start"),
                QStringLiteral("This map has no start block, so no run can begin on it."),
                QStringLiteral("Choose a different replay or map.")};
    }
    if (ContainsAny(details, {"sandbox map could not be loaded",
                              "vehicle definition could not be built",
                              "visual scene could not be built", "map collision scene"})) {
        return {QStringLiteral("map"),
                QStringLiteral("The map could not be loaded."),
                QStringLiteral("Check that the map opens in the game and that \"Packs directory\" belongs to the same game. If a graphics card is ticked, try the CPU alone.")};
    }
    if (details.contains(QLatin1String("replay has no recorded inputs"))) {
        return {QStringLiteral("no-inputs"),
                QStringLiteral("This replay holds the car's path but no inputs."),
                QStringLiteral("Choose another replay of the run, or bring its inputs from elsewhere.")};
    }
    if (!details.contains(QLatin1String("deterministic execution mode is unavailable")) &&
        (StartsWithAny(details, {"decoding ", "reading replay", "reading cached replay",
                                 "reading shared CPU replay", "reading scenario",
                                 "loading replay ", "loading scenario ",
                                 "loading shared CPU scenario"}) ||
         ContainsAny(details, {"replay file", "replay path is empty",
                               "scenario could not be decoded", "replay has no playable input",
                               "replay input time is out of range"}))) {
        return {QStringLiteral("input"),
                QStringLiteral("The replay or map file could not be read."),
                QStringLiteral("Check that the file still exists and plays in the game. If it does, keep the file and report the problem with the details.")};
    }
    if (details.contains(QLatin1String("every pass starts after the base run finishes"))) {
        const QRegularExpressionMatch at = QRegularExpression(QStringLiteral("finishes \\(at (\\d+) ms\\)")).match(details);
        const QString when = at.hasMatch() ? QString::number(at.captured(1).toDouble() / 1000.0, 'f', 2) : QString();
        return {QStringLiteral("after-finish"),
                when.isEmpty() ? QStringLiteral("Every pass starts after the base run finishes.")
                               : QStringLiteral("Every pass starts after the base run finishes (at %1).").arg(when),
                when.isEmpty() ? QStringLiteral("Nothing they change can make it finish sooner. Move a pass's start before the finish (Passes).")
                               : QStringLiteral("Nothing they change can make it finish sooner. Move a pass's start before %1 (Passes).").arg(when)};
    }
    if (details.contains(QLatin1String("No inputs to remove in the enabled passes' time windows."))) {
        return {QStringLiteral("nothing-to-change"),
                QStringLiteral("There are no inputs to remove in the enabled passes' time windows."),
                QStringLiteral("Widen a pass window or choose another input type.")};
    }
    if (details.contains(QLatin1String("The enabled passes cannot change any inputs."))) {
        return {QStringLiteral("nothing-to-change"),
                QStringLiteral("The enabled passes cannot change any inputs."),
                QStringLiteral("Enable an input type and set its maximum count above zero.")};
    }
    if (details.contains(QLatin1String("has nothing to change"))) {
        return {QStringLiteral("nothing-to-change"),
                QStringLiteral("The passes have nothing to change."),
                QStringLiteral("No pass changes the base inputs between its start and end times. Random steering, for one, only changes steering that is already there. Add inputs in that time, add a pass that inserts inputs, or move the pass's times.")};
    }
    if (StartsWithAny(details, {"invalid ", "configuration "}, Qt::CaseInsensitive) ||
        ContainsAny(details, {"unknown search algorithm", "unknown evaluation target",
                              "unknown modifier", "modifier pipeline must contain",
                              "worker count must be between"})) {
        return {QStringLiteral("configuration"),
                QStringLiteral("A search setting is not valid."),
                QStringLiteral("Correct the setting named in the details, then try again. Your other settings are kept.")};
    }
    return {QStringLiteral("internal"),
            QStringLiteral("ForeverTAS ran into an unexpected problem."),
            QStringLiteral("Your inputs and settings are kept. Try again. If it happens again, copy the details and report the problem.")};
}

}  // namespace

QString TMUnlimiterNote(const QStringList &features, const QStringList &missingBlocks,
                        const QStringList &missingTextures) {
    QStringList sentences;
    QStringList notSimulated = features;
    const QStringList unstored = TakeUnstoredSentences(notSimulated);
    if (!notSimulated.isEmpty()) sentences.append(TMUnlimiterSentence(notSimulated));
    if (!missingBlocks.isEmpty()) {
        sentences.append(MissingBlocksSentence(missingBlocks));
        sentences.append(QString::fromLatin1(MissingBlocksHelp));
    }
    if (!sentences.isEmpty()) {
        sentences.append(QStringLiteral("Runs here go without them and can differ from the game."));
    }
    sentences.append(unstored);
    if (!missingTextures.isEmpty()) sentences.append(MissingTexturesSentence(missingTextures));
    return sentences.join(QLatin1Char(' '));
}

QString FailureSentence(const QString &details) {
    const Explanation explanation = Explain(details);
    if (explanation.category == QLatin1String("internal")) return details;
    return explanation.reason + QLatin1Char(' ') + explanation.guidance;
}

QVariantMap SearchDiagnostic(const QString &stage, const QString &details) {
    const Explanation explanation = Explain(details);
    QVariantMap diagnostic{{"stage", stage},
                           {"category", explanation.category},
                           {"reason", explanation.reason},
                           {"guidance", explanation.guidance},
                           {"details", details}};
    // a GPU winner the CPU did not confirm: its inputs, to keep
    const qsizetype inputs = details.indexOf(QLatin1String(kParityErrorInputsLine));
    if (inputs >= 0) {
        const QString script =
                details.mid(inputs + static_cast<qsizetype>(std::char_traits<char>::length(kParityErrorInputsLine)))
                        .trimmed();
        if (!script.isEmpty()) diagnostic.insert(QStringLiteral("inputs"), script + QLatin1Char('\n'));
    }
    diagnostic.insert(QStringLiteral("text"), FormatSearchDiagnostic(diagnostic));
    return diagnostic;
}

QString FormatSearchDiagnostic(const QVariantMap &diagnostic) {
    return QStringLiteral("%1\n%2\n\nTechnical details\nStage: %3\nCategory: %4\n%5")
            .arg(diagnostic.value("reason").toString(),
                 diagnostic.value("guidance").toString(),
                 diagnostic.value("stage").toString(),
                 diagnostic.value("category").toString(),
                 diagnostic.value("details").toString());
}

}  // namespace forevertas::app
