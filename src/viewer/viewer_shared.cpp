#include "viewer/viewer_shared.h"

#include "app/app_settings.h"

#include <QJsonDocument>
#include <QRegularExpression>

#include <utility>

namespace forevertas::viewer {
namespace {

constexpr auto kTelemetryScriptKey = "viewer/telemetryScript";
constexpr auto kVisualStylesKey = "viewer/visualStyles";
// 2: the telemetry reads the conditions' language (its own names before).
constexpr auto kTelemetryLanguageKey = "viewer/telemetryLanguage";

// A telemetry text of the telemetry's former names, in the conditions'
// language: the same values (degrees, km/h, ms stay what they were).
QString MigrateTelemetryScript(QString script) {
    static const std::pair<const char *, const char *> kNames[] = {
            {"car.speedKph", "kmh(car.speed)"},
            {"car.yaw", "deg(car.yaw)"},
            {"car.pitch", "deg(car.pitch)"},
            {"car.roll", "deg(car.roll)"},
            {"input.steering", "input.steer"},
            {"race.checkpoints", "car.cps"},
            {"race.totalCheckpoints", "map.cps"},
            {"race.laps", "car.laps"},
            {"race.totalLaps", "map.laps"},
            {"race.finished", "car.laps >= map.laps"},
            {"time.ms", "(race.time * 1000)"},
            {"time.s", "race.time"},
            {"tick", "(race.time * 100)"},
            {"stunt.score", "race.stunts"},
            {"stunt.deadline", "(target.deadline * 1000)"},
    };
    static const QRegularExpression braces(QStringLiteral("(?<!\\{)\\{([^{}]*)\\}"));
    QString result;
    qsizetype last = 0;
    for (auto match = braces.globalMatch(script); match.hasNext();) {
        const QRegularExpressionMatch found = match.next();
        QString inside = found.captured(1);
        for (const auto &[from, to] : kNames) {
            const QRegularExpression name(QStringLiteral("(?<![\\w.])%1(?![\\w.(])")
                                                  .arg(QRegularExpression::escape(QString::fromLatin1(from))));
            inside.replace(name, QString::fromLatin1(to));
        }
        result += script.mid(last, found.capturedStart(1) - last) + inside;
        last = found.capturedEnd(1);
    }
    return result + script.mid(last);
}

void SaveStyles(const QVariantMap &styles) {
    app::AppSettings::Instance().setShared(QLatin1String(kVisualStylesKey),
                                          QJsonDocument::fromVariant(styles).toJson(QJsonDocument::Compact));
}

}  // namespace

ViewerShared &ViewerShared::Instance() {
    static ViewerShared *const instance = new ViewerShared;
    return *instance;
}

ViewerShared::ViewerShared() = default;

void ViewerShared::setVisualStyles(const QVariantMap &styles) {
    if (visualStyles_ == styles) return;
    visualStyles_ = styles;
    SaveStyles(visualStyles_);
    emit visualStylesChanged({}, {});
}

void ViewerShared::setVisualStyle(const QString &id, const QString &property, const QVariantMap &style) {
    if (visualStyles_.value(id).toMap() == style) return;
    visualStyles_.insert(id, style);
    SaveStyles(visualStyles_);
    emit visualStylesChanged(id, property);
}

void ViewerShared::load(const QString &fallback, const QString &legacy) {
    const QJsonDocument saved = QJsonDocument::fromJson(
            app::AppSettings::Instance().value(QLatin1String(kVisualStylesKey)).toByteArray());
    const QVariantMap styles = saved.isObject() ? saved.toVariant().toMap() : QVariantMap{};
    if (styles != visualStyles_) {
        visualStyles_ = styles;
        emit visualStylesChanged({}, {});
    }
    QString script = app::AppSettings::Instance().value(QLatin1String(kTelemetryScriptKey), fallback).toString();
    if (script == legacy) script = fallback;
    if (app::AppSettings::Instance().value(QLatin1String(kTelemetryLanguageKey), 1).toInt() < 2) {
        if (script != fallback) {
            script = MigrateTelemetryScript(script);
            app::AppSettings::Instance().setValue(QLatin1String(kTelemetryScriptKey), script);
        }
        app::AppSettings::Instance().setValue(QLatin1String(kTelemetryLanguageKey), 2);
    }
    if (script != telemetryScript_) {
        telemetryScript_ = script;
        emit telemetryScriptChanged();
    }
}

void ViewerShared::setTelemetryScript(const QString &value) {
    if (telemetryScript_ == value) return;
    telemetryScript_ = value;
    app::AppSettings::Instance().setValue(QLatin1String(kTelemetryScriptKey), value);
    emit telemetryScriptChanged();
}

}  // namespace forevertas::viewer
