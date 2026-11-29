#ifndef FOREVERTAS_APP_AUTORESTART_OPTIONS_H
#define FOREVERTAS_APP_AUTORESTART_OPTIONS_H

#include <QDateTime>
#include <QJsonArray>
#include <QString>
#include <QVariantMap>

#include <cstdint>
#include <optional>

namespace forevertas::app {

// "Restart when the best reaches": a value in one of the target's result
// columns (SearchSessionStore's columns and metrics).
struct RestartGoal {
    int column = 0;
    double value = 0.0;          // in the column's stored units
    bool higherIsBetter = false;
};

// A goal typed as the Results table shows its column's kind (km/h, seconds
// or m:ss.cc, metres, plain numbers), in the column's stored units; nullopt
// when it is not a number.
// A map name without the game's formatting codes ($fff colours, $o, $w...).
QString PlainMapName(const QString &name);

std::optional<double> ParseRestartGoal(const QString &kind, const QString &text);

// Whether a live best (a SearchSessionStore row) is at or past the goal.
bool RestartGoalReached(const RestartGoal &goal, const QVariantMap &row);

// The name (without .txt) a restart's inputs are saved under. Fields in
// the pattern: {map}, {restart} (six digits), {date}, {time} and {result}
// (the first column the target ranks by, as the Results table shows it).
// Characters a file name can't hold become "_"; an empty pattern, or one
// that leaves no name, gives restart-000001.
QString ResultFileStem(const QString &pattern, const QString &mapName, std::uint64_t restart,
                       const QDateTime &when, const QJsonArray &columns, const QJsonArray &metrics);

}  // namespace forevertas::app

#endif
