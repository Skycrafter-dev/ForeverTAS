#include "app/unit_display.h"

#include "app/app_settings.h"
#include "app/numeric_expression.h"

#include <QFont>
#include <QFontMetricsF>
#include <QLocale>
#include <QRegularExpression>

#include <cmath>

namespace forevertas::app {
namespace {

constexpr double kLargestExactInteger = 9007199254740991.0;

bool ExactInteger(double value) {
    return std::isfinite(value) && std::floor(value) == value && std::abs(value) <= kLargestExactInteger;
}

// A number's shortest text, never in exponent form.
QString Shortest(double value) {
    if (value == 0.0) value = 0.0;  // no "-0"
    return QString::number(value, 'f', QLocale::FloatingPointShortest);
}

// A value as typed text reads (empty: 0; not a number: NaN).
double NumberOf(const QVariant &value) {
    if (value.typeId() == QMetaType::Double || value.typeId() == QMetaType::Int ||
        value.typeId() == QMetaType::LongLong || value.typeId() == QMetaType::Float) {
        return value.toDouble();
    }
    const QString text = value.toString().trimmed();
    if (text.isEmpty()) return 0.0;
    bool ok = false;
    const double number = text.toDouble(&ok);
    return ok ? number : std::nan("");
}

QString TextOf(const QVariant &value) {
    if (value.typeId() == QMetaType::Double || value.typeId() == QMetaType::Float) return Shortest(value.toDouble());
    return value.toString();
}

}  // namespace

DurationDisplay &DurationDisplay::Instance() {
    static DurationDisplay *display = new DurationDisplay();
    return *display;
}

DurationDisplay::DurationDisplay()
    : unit_(AppSettings::Instance().value(QStringLiteral("timeDisplay/unit"), QStringLiteral("seconds")).toString()) {}

void DurationDisplay::setUnit(const QString &unit) {
    if (unit == unit_) return;
    unit_ = unit;
    AppSettings::Instance().setValue(QStringLiteral("timeDisplay/unit"), unit_);
    emit unitChanged();
}

QVariantMap DurationDisplay::parse(const QString &text) const {
    const auto invalid = [](const QString &error) {
        return QVariantMap{{QStringLiteral("valid"), false}, {QStringLiteral("error"), error}};
    };
    QString source = text.trimmed().toLower();
    double milliseconds = std::nan("");
    static const QRegularExpression plain(QStringLiteral("^(\\d+)\\s*(ms)?$"));
    static const QRegularExpression clock(QStringLiteral("^(\\d+(?::\\d{1,2}){0,2})(?:[.,](\\d{1,3}))?$"));
    static const QRegularExpression secondsSuffix(QStringLiteral("\\s*s$"));
    if (const QRegularExpressionMatch match = plain.match(source); match.hasMatch()) {
        milliseconds = match.captured(1).toDouble();
    } else {
        source.remove(secondsSuffix);
        const QRegularExpressionMatch fields = clock.match(source);
        if (!fields.hasMatch()) return invalid(tr("Invalid duration."));
        const QStringList parts = fields.captured(1).split(QLatin1Char(':'));
        double seconds = 0.0;
        for (qsizetype index = 0; index < parts.size(); ++index) {
            const double part = parts.at(index).toDouble();
            if (index > 0 && part >= 60.0) return invalid(tr("Clock fields must be below 60."));
            seconds = seconds * 60.0 + part;
        }
        const double fraction = fields.captured(2).leftJustified(3, QLatin1Char('0')).toDouble();
        milliseconds = seconds * 1000.0 + fraction;
    }
    if (!ExactInteger(milliseconds) || milliseconds < 0.0) return invalid(tr("Duration is out of range."));
    if (std::fmod(milliseconds, 10.0) != 0.0) return invalid(tr("Time must align to 10 ms."));
    return {{QStringLiteral("valid"), true},
            {QStringLiteral("milliseconds"), Shortest(milliseconds)},
            {QStringLiteral("error"), QString()}};
}

double DurationDisplay::expressionMilliseconds(double scalar) const {
    const double milliseconds = scalar * (unit_ == QStringLiteral("ms") ? 1.0 : 1000.0);
    const double whole = std::round(milliseconds);
    // Allow ordinary floating-point calculation noise, but not a fractional
    // millisecond or a time the typed clock field would refuse.
    return ExactInteger(whole) && milliseconds >= 0.0 && std::abs(milliseconds - whole) <= 1e-6 &&
            std::fmod(whole, 10.0) == 0.0
            ? whole : std::nan("");
}

QString DurationDisplay::format(const QVariant &milliseconds, const QString &unit) const {
    const QString &shown = unit.isEmpty() ? unit_ : unit;
    const QString raw = TextOf(milliseconds);
    static const QRegularExpression digits(QStringLiteral("^\\d+$"));
    if (!digits.match(raw).hasMatch()) return raw;
    const double value = raw.toDouble();
    if (!ExactInteger(value) || std::fmod(value, 10.0) != 0.0) return raw;
    if (shown == QStringLiteral("ms")) return raw + QStringLiteral(" ms");
    const qint64 whole = static_cast<qint64>(value);
    const qint64 seconds = whole / 1000;
    const QString fraction = QString::number(whole % 1000 / 10).rightJustified(2, QLatin1Char('0'));
    if (shown == QStringLiteral("clock")) {
        return QString::number(seconds / 60).rightJustified(2, QLatin1Char('0')) + QLatin1Char(':') +
               QString::number(seconds % 60).rightJustified(2, QLatin1Char('0')) + QLatin1Char('.') + fraction;
    }
    return QString::number(seconds) + QLatin1Char('.') + fraction + QStringLiteral(" s");
}

QString DurationDisplay::text(double milliseconds, const QString &unit) const {
    const QString &shown = unit.isEmpty() ? unit_ : unit;
    if (!std::isfinite(milliseconds)) return Shortest(milliseconds);
    if (ExactInteger(milliseconds) && milliseconds >= 0.0 && std::fmod(milliseconds, 10.0) == 0.0) {
        return format(Shortest(milliseconds), shown);
    }
    // to the microsecond, as short as it reads
    const auto trimmed = [](double value) { return Shortest(std::round(value * 1.0e6) / 1.0e6); };
    if (shown == QStringLiteral("ms")) return trimmed(milliseconds) + QStringLiteral(" ms");
    if (shown == QStringLiteral("seconds")) return trimmed(milliseconds / 1000.0) + QStringLiteral(" s");
    const double absolute = std::abs(milliseconds) / 1000.0;
    const double minutes = std::floor(absolute / 60.0);
    const double seconds = absolute - minutes * 60.0;
    return (milliseconds < 0.0 ? QStringLiteral("-") : QString()) +
           QString::number(static_cast<qint64>(minutes)).rightJustified(2, QLatin1Char('0')) + QLatin1Char(':') +
           (seconds < 10.0 ? QStringLiteral("0") : QString()) + trimmed(seconds);
}

NumberDisplay &NumberDisplay::Instance() {
    static NumberDisplay *display = new NumberDisplay();
    return *display;
}

QVariantMap NumberDisplay::calculate(const QString &text) const {
    const auto value = EvaluateNumericExpression(text);
    return {{QStringLiteral("valid"), value.has_value()},
            {QStringLiteral("value"), value ? QVariant(*value) : QVariant()}};
}

QString NumberDisplay::withDecimalPoint(const QString &text) const { return WithDecimalPoint(text); }

QString NumberDisplay::Fit(const QString &text, qreal width,
                           const std::function<qreal(const QString &)> &measure) {
    if (width <= 0.0 || measure(text) <= width) return text;
    // a plain number (and maybe a unit after it): fewer decimals, rounded
    static const QRegularExpression number(QStringLiteral("^(-?\\d+)[.,](\\d+)(.*)$"));
    const QRegularExpressionMatch match = number.match(text);
    if (!match.hasMatch()) return text;
    const QString separator = text.mid(match.capturedLength(1), 1);
    bool okay = false;
    const double value = (match.captured(1) + QLatin1Char('.') + match.captured(2)).toDouble(&okay);
    if (!okay) return text;
    const QString suffix = match.captured(3);
    for (int decimals = static_cast<int>(match.capturedLength(2)) - 1; decimals >= 0; --decimals) {
        QString shown = QString::number(value, 'f', decimals);
        if (separator != QStringLiteral(".")) shown.replace(QLatin1Char('.'), separator);
        if (shown == QStringLiteral("-0")) shown = QStringLiteral("0");
        shown += suffix;
        if (measure(shown) <= width || decimals == 0) return shown;
    }
    return text;
}

QString NumberDisplay::fit(const QString &text, qreal width, const QFont &font) const {
    const QFontMetricsF metrics(font);
    return Fit(text, width, [&](const QString &shown) { return metrics.horizontalAdvance(shown); });
}

SteeringDisplay &SteeringDisplay::Instance() {
    static SteeringDisplay *display = new SteeringDisplay();
    return *display;
}

SteeringDisplay::SteeringDisplay()
    : unit_(AppSettings::Instance()
                    .value(QStringLiteral("steeringDisplay/unit"), QStringLiteral("native"))
                    .toString()) {}

void SteeringDisplay::setUnit(const QString &unit) {
    if (unit == unit_) return;
    unit_ = unit;
    AppSettings::Instance().setValue(QStringLiteral("steeringDisplay/unit"), unit_);
    emit unitChanged();
}

QString SteeringDisplay::displayValue(const QVariant &value, const QString &unit) const {
    const bool native = (unit.isEmpty() ? unit_ : unit) == QStringLiteral("native");
    if (!native || TextOf(value).trimmed().isEmpty()) return TextOf(value);
    const double normalized = NumberOf(value);
    if (std::isnan(normalized)) return Shortest(normalized);
    return Shortest(std::copysign(std::round(std::abs(normalized) * 65536.0), normalized));
}

QString SteeringDisplay::storedValue(const QVariant &value, const QString &unit) const {
    const bool native = (unit.isEmpty() ? unit_ : unit) == QStringLiteral("native");
    return native ? Shortest(NumberOf(value) / 65536.0) : TextOf(value);
}

}  // namespace forevertas::app
