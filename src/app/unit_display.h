#ifndef FOREVERTAS_APP_UNIT_DISPLAY_H
#define FOREVERTAS_APP_UNIT_DISPLAY_H

#include <QObject>
#include <QString>
#include <QVariant>
#include <QVariantMap>

#include <functional>

class QFont;

namespace forevertas::app {

// How simulation times show and are typed, everywhere (QML: DurationDisplay).
// unit: "ms", "seconds" or "clock" (mm:ss.cc), kept in the settings.
class DurationDisplay : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString unit READ unit WRITE setUnit NOTIFY unitChanged)

public:
    static DurationDisplay &Instance();

    QString unit() const { return unit_; }
    void setUnit(const QString &unit);

    // Typed text to whole ticks: {valid, milliseconds (text), error}.
    Q_INVOKABLE QVariantMap parse(const QString &text) const;
    // A calculation's scalar is in the current display units (seconds for
    // both seconds and clock views). Invalid/non-tick results return NaN.
    Q_INVOKABLE double expressionMilliseconds(double scalar) const;
    // Editable text for a stored whole-tick value (other text as it is).
    // QML passes `unit` (DurationDisplay.unit) so its bindings follow it.
    Q_INVOKABLE QString format(const QVariant &milliseconds, const QString &unit = {}) const;
    // Read-only text for any simulation time, sub-tick estimates too.
    Q_INVOKABLE QString text(double milliseconds, const QString &unit = {}) const;

signals:
    void unitChanged();

private:
    DurationDisplay();
    QString unit_;
};

// How steering values show and are typed (QML: SteeringDisplay). Settings
// store -1..1; "native" shows the game's -65536..65536 (the simulator's
// half-away-from-zero quantization).
class SteeringDisplay : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString unit READ unit WRITE setUnit NOTIFY unitChanged)
    Q_PROPERTY(bool nativeUnits READ nativeUnits NOTIFY unitChanged)

public:
    static SteeringDisplay &Instance();

    QString unit() const { return unit_; }
    void setUnit(const QString &unit);
    bool nativeUnits() const { return unit_ == QStringLiteral("native"); }

    // QML passes `unit` (SteeringDisplay.unit) so its bindings follow it.
    Q_INVOKABLE QString displayValue(const QVariant &value, const QString &unit = {}) const;
    Q_INVOKABLE QString storedValue(const QVariant &value, const QString &unit = {}) const;

signals:
    void unitChanged();

private:
    SteeringDisplay();
    QString unit_;
};

// A number shown in a field too narrow for it (QML: NumberDisplay): its
// decimals go first, rounded, then only the whole part is left (shown as it
// is even if it doesn't fit). Other text comes back as it is.
class NumberDisplay : public QObject {
    Q_OBJECT

public:
    static NumberDisplay &Instance();

    Q_INVOKABLE QString fit(const QString &text, qreal width, const QFont &font) const;
    // {valid, value}; never evaluates script or alters the field.
    Q_INVOKABLE QVariantMap calculate(const QString &text) const;
    // A typed number's decimal comma as the point the fields read; a comma
    // that could mean two things stays, and the field refuses it.
    Q_INVOKABLE QString withDecimalPoint(const QString &text) const;
    // (the same, for a width test without a window's font)
    static QString Fit(const QString &text, qreal width, const std::function<qreal(const QString &)> &measure);

private:
    NumberDisplay() = default;
};

}  // namespace forevertas::app

#endif
