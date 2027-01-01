#include "app/autorestart_options.h"

#include "app/numeric_expression.h"

#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>

#include <cmath>

namespace forevertas::app {
namespace {

// What a stored value is in the units the Results table shows.
double Shown(const QString &kind, double value) {
    if (kind == QLatin1String("speed")) return value * 3.6;
    if (kind == QLatin1String("time")) return value / 1000.0;
    if (kind == QLatin1String("finishTime")) return value / 1e9;
    return value;
}

QString FormatShown(const QString &kind, double value) {
    const double shown = Shown(kind, value);
    if (kind == QLatin1String("integer")) return QString::number(std::llround(shown));
    if (kind == QLatin1String("speed")) return QString::number(shown, 'f', 2);
    if (kind == QLatin1String("time") || kind == QLatin1String("finishTime") ||
        kind == QLatin1String("distance"))
        return QString::number(shown, 'f', 3);
    return QString::number(shown, 'g', 8);
}

}  // namespace

QString PlainMapName(const QString &name) {
    static const QRegularExpression codes(
            QStringLiteral("\\$([0-9a-fA-F]{3}|[lLhHpP]\\[[^\\]]*\\]|[wnoitsgzlhpWNOITSGZLHP])"));
    QString plain = name;
    plain.replace(codes, QString());
    plain.remove(QChar(0xFEFF));
    return plain;
}

std::optional<double> ParseRestartGoal(const QString &kind, const QString &text) {
    const QString trimmed = WithDecimalPoint(text.trimmed());
    bool okay = false;
    double shown = 0.0;
    const bool times = kind == QLatin1String("time") || kind == QLatin1String("finishTime");
    // m:ss.cc for times
    static const QRegularExpression clock(QStringLiteral("^(\\d+):([0-5]?\\d(?:\\.\\d*)?)$"));
    const QRegularExpressionMatch match = clock.match(trimmed);
    if (times && match.hasMatch()) {
        shown = match.captured(1).toDouble() * 60.0 + match.captured(2).toDouble(&okay);
    } else {
        shown = trimmed.toDouble(&okay);
    }
    if (!okay || !std::isfinite(shown)) return std::nullopt;
    if (kind == QLatin1String("speed")) return shown / 3.6;
    if (kind == QLatin1String("time")) return shown * 1000.0;
    if (kind == QLatin1String("finishTime")) return shown * 1e9;
    return shown;
}

bool RestartGoalReached(const RestartGoal &goal, const QVariantMap &row) {
    const QVariantList metrics = row.value(QStringLiteral("metrics")).toList();
    if (goal.column < 0 || goal.column >= metrics.size()) return false;
    const QVariant value = metrics.at(goal.column);
    bool okay = false;
    const double number = value.toDouble(&okay);
    // null: not reached (a distance target's "Reached at" before it reaches)
    if (!value.isValid() || value.isNull() || !okay || !std::isfinite(number)) return false;
    return goal.higherIsBetter ? number >= goal.value : number <= goal.value;
}

QString ResultFileStem(const QString &pattern, const QString &mapName, std::uint64_t restart,
                       const QDateTime &when, const QJsonArray &columns, const QJsonArray &metrics) {
    const QString number = QStringLiteral("%1").arg(static_cast<qulonglong>(restart), 6, 10, QLatin1Char('0'));
    const QString fallback = QStringLiteral("restart-") + number;
    if (pattern.trimmed().isEmpty()) return fallback;
    QString result = QStringLiteral("none");
    for (int index = 0; index < columns.size() && index < metrics.size(); ++index) {
        const QJsonObject column = columns.at(index).toObject();
        if (column.value(QStringLiteral("better")).toString().isEmpty()) continue;
        if (metrics.at(index).isDouble())
            result = FormatShown(column.value(QStringLiteral("kind")).toString(), metrics.at(index).toDouble());
        break;
    }
    QString name = pattern;
    name.replace(QStringLiteral("{map}"), PlainMapName(mapName));
    name.replace(QStringLiteral("{restart}"), number);
    name.replace(QStringLiteral("{date}"), when.toString(QStringLiteral("yyyy-MM-dd")));
    name.replace(QStringLiteral("{time}"), when.toString(QStringLiteral("HH-mm-ss")));
    name.replace(QStringLiteral("{result}"), result);
    // what Windows, macOS and Linux file names can't hold
    for (QChar &character : name) {
        if (character.unicode() < 32 || QStringLiteral("<>:\"/\\|?*").contains(character))
            character = QLatin1Char('_');
    }
    name = name.trimmed();
    while (name.endsWith(QLatin1Char('.'))) name.chop(1);
    name = name.left(120).trimmed();
    // Windows' device names (CON, NUL, COM1...) name no file, whatever follows the first dot
    static const QRegularExpression device(
            QStringLiteral("^(con|prn|aux|nul|conin\\$|conout\\$|(com|lpt)[0-9\\x{b9}\\x{b2}\\x{b3}])\\s*(\\.|$)"),
            QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch match = device.match(name); match.hasMatch())
        name.insert(match.capturedEnd(1), QLatin1Char('_'));
    return name.isEmpty() ? fallback : name;
}

}  // namespace forevertas::app
