#include "app/share_variant.h"

#include <QStandardPaths>
#include <QStringList>
#include <QVariantList>

namespace forevertas::app {
namespace {

QVariantMap SettingsToVariant(const OptionSettings &settings) {
    QVariantMap map;
    for (const auto &[key, value] : settings) {
        map.insert(QString::fromStdString(key), QString::fromStdString(value));
    }
    return map;
}

OptionSettings SettingsFromVariant(const QVariantMap &map) {
    OptionSettings settings;
    for (auto it = map.cbegin(); it != map.cend(); ++it) {
        settings[it.key().toStdString()] = it.value().toString().toStdString();
    }
    return settings;
}

QVariantMap OptionToVariant(const OptionConfiguration &option) {
    return {{QStringLiteral("id"), QString::fromStdString(option.id)},
            {QStringLiteral("settings"), SettingsToVariant(option.settings)}};
}

OptionConfiguration OptionFromVariant(const QVariantMap &map) {
    return {map.value(QStringLiteral("id")).toString().toStdString(),
            SettingsFromVariant(map.value(QStringLiteral("settings")).toMap())};
}

}  // namespace

QString ShareMapsDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) +
           QStringLiteral("/maps");
}

QVariantMap ShareSettingsToVariant(const share::ShareSettings &settings) {
    QVariantMap map;
    if (settings.search) map.insert(QStringLiteral("search"), OptionToVariant(*settings.search));
    if (settings.passes) {
        QVariantList passes;
        for (const share::SharePass &pass : *settings.passes) {
            QVariantMap entry = OptionToVariant(pass.pass);
            entry.insert(QStringLiteral("enabled"), pass.enabled);
            if (pass.chain) {
                entry.insert(QStringLiteral("chain"),
                             QVariantMap{{QStringLiteral("color"), QString::fromStdString(pass.chain->color)},
                                         {QStringLiteral("linked"), pass.chain->linked}});
            }
            passes.push_back(entry);
        }
        map.insert(QStringLiteral("passes"), passes);
    }
    if (settings.target) map.insert(QStringLiteral("target"), OptionToVariant(*settings.target));
    if (!settings.targetShapeName.empty()) {
        map.insert(QStringLiteral("targetShapeName"), QString::fromStdString(settings.targetShapeName));
    }
    if (settings.conditionScript) {
        map.insert(QStringLiteral("conditionScript"), QString::fromStdString(*settings.conditionScript));
    }
    if (settings.simulationHorizonMs) {
        map.insert(QStringLiteral("simulationHorizonMs"),
                   static_cast<qint64>(*settings.simulationHorizonMs));
    }
    if (!settings.mapKey.empty()) {
        map.insert(QStringLiteral("mapKey"), QString::fromStdString(settings.mapKey));
        map.insert(QStringLiteral("mapName"), QString::fromStdString(settings.mapName));
    }
    return map;
}

share::ShareSettings ShareSettingsFromVariant(const QVariantMap &variant) {
    share::ShareSettings settings;
    if (variant.contains(QStringLiteral("search"))) {
        settings.search = OptionFromVariant(variant.value(QStringLiteral("search")).toMap());
    }
    if (variant.contains(QStringLiteral("passes"))) {
        settings.passes.emplace();
        for (const QVariant &value : variant.value(QStringLiteral("passes")).toList()) {
            const QVariantMap entry = value.toMap();
            share::SharePass pass{OptionFromVariant(entry),
                                  entry.value(QStringLiteral("enabled"), true).toBool(), std::nullopt};
            const QVariantMap chain = entry.value(QStringLiteral("chain")).toMap();
            if (!chain.isEmpty()) {
                pass.chain = share::ShareWindowChain{
                        chain.value(QStringLiteral("color")).toString().toStdString(),
                        chain.value(QStringLiteral("linked")).toBool()};
            }
            settings.passes->push_back(std::move(pass));
        }
    }
    if (variant.contains(QStringLiteral("target"))) {
        settings.target = OptionFromVariant(variant.value(QStringLiteral("target")).toMap());
    }
    settings.targetShapeName = variant.value(QStringLiteral("targetShapeName")).toString().toStdString();
    if (variant.contains(QStringLiteral("conditionScript"))) {
        settings.conditionScript =
                variant.value(QStringLiteral("conditionScript")).toString().toStdString();
    }
    if (variant.contains(QStringLiteral("simulationHorizonMs"))) {
        settings.simulationHorizonMs = static_cast<std::uint32_t>(
                variant.value(QStringLiteral("simulationHorizonMs")).toLongLong());
    }
    settings.mapKey = variant.value(QStringLiteral("mapKey")).toString().toStdString();
    settings.mapName = variant.value(QStringLiteral("mapName")).toString().toStdString();
    return settings;
}

QVariantMap ShareTextPreview(const share::ParsedShareText &parsed) {
    QVariantMap preview{
            {QStringLiteral("kind"),
             parsed.kind == share::ShareCodeKind::Run ? QStringLiteral("run") : QStringLiteral("settings")},
            {QStringLiteral("ok"), !parsed.problem},
            {QStringLiteral("error"), QString::fromStdString(share::ShareCodeErrorMessage(parsed.problem))}};
    if (parsed.problem) return preview;
    if (parsed.kind == share::ShareCodeKind::Run) {
        const share::RunPreview &run = parsed.run;
        preview.insert(QStringLiteral("mapName"), QString::fromStdString(run.mapName));
        preview.insert(QStringLiteral("mapAuthor"), QString::fromStdString(run.mapAuthor));
        preview.insert(QStringLiteral("environment"), QString::fromStdString(run.environment));
        preview.insert(QStringLiteral("mapUid"), QString::fromStdString(run.mapUid));
        preview.insert(QStringLiteral("blockCount"), static_cast<qint64>(run.blockCount));
        preview.insert(QStringLiteral("inputCount"), static_cast<qint64>(run.inputCount));
        preview.insert(QStringLiteral("finished"), run.result.finished);
        preview.insert(QStringLiteral("timeMs"), static_cast<qint64>(run.result.timeMs));
        preview.insert(QStringLiteral("checkpoints"), static_cast<qint64>(run.result.checkpoints));
    } else {
        QStringList lines;
        for (const std::string &line : parsed.settings.lines) lines.push_back(QString::fromStdString(line));
        preview.insert(QStringLiteral("lines"), lines);
        if (parsed.code.settings) {
            preview.insert(QStringLiteral("settings"), ShareSettingsToVariant(*parsed.code.settings));
        }
    }
    return preview;
}

}  // namespace forevertas::app
