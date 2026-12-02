#include "app/result_table.h"

#include <QDateTime>
#include <QFontMetricsF>
#include <QLocale>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <limits>

namespace forevertas::app {
namespace {

const double kNaN = std::numeric_limits<double>::quiet_NaN();

bool IsNumber(const QVariant &value) {
    switch (value.typeId()) {
    case QMetaType::Double:
    case QMetaType::Float:
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
        return true;
    default:
        return false;
    }
}

// A value as a number, the way the rows' JavaScript read them: missing is
// NaN, null 0, text parsed ("" is 0).
double NumberOf(const QVariant &value) {
    if (!value.isValid()) return kNaN;
    if (value.isNull() && !IsNumber(value) && value.typeId() != QMetaType::QString) return 0.0;
    if (IsNumber(value)) return value.toDouble();
    if (value.typeId() == QMetaType::Bool) return value.toBool() ? 1.0 : 0.0;
    const QString text = value.toString().trimmed();
    if (text.isEmpty()) return 0.0;
    bool ok = false;
    const double number = text.toDouble(&ok);
    return ok ? number : kNaN;
}

QString TextOf(const QVariant &value) {
    if (!value.isValid()) return QStringLiteral("undefined");
    if (IsNumber(value)) {
        const double number = value.toDouble();
        return QString::number(number == 0.0 ? 0.0 : number, 'g', QLocale::FloatingPointShortest);
    }
    return value.toString();
}

// a ?? b
QVariant Either(const QVariantMap &row, const QString &first, const QString &second) {
    const QVariant value = row.value(first);
    return value.isValid() && !value.isNull() ? value : row.value(second);
}

QVariant At(const QVariant &list, int index) {
    const QVariantList values = list.toList();
    return index >= 0 && index < values.size() ? values.at(index) : QVariant();
}

double Shown(const QString &kind, double value) {
    if (kind == QStringLiteral("speed")) return value * 3.6;
    if (kind == QStringLiteral("time") || kind == QStringLiteral("elapsed")) return value / 1000.0;
    if (kind == QStringLiteral("finishTime")) return value / 1e9;
    return value;
}

// Seconds as the race timer with `decimals`: 1:02:14.040000, 1:14.040000,
// 6.080000; with the minutes always (0:06.080000) when withMinutes.
QString RaceTime(double seconds, int decimals, bool withMinutes) {
    const double total = ResultFormat::Fixed(std::abs(seconds), decimals).toDouble();
    const double hours = std::floor(total / 3600.0);
    const double minutes = std::floor((total - hours * 3600.0) / 60.0);
    QString text = ResultFormat::Fixed(total - hours * 3600.0 - minutes * 60.0, decimals);
    if (hours > 0.0 || minutes > 0.0 || withMinutes) {
        if (text.indexOf(QLatin1Char('.')) == 1 || text.size() == 1) text.prepend(QLatin1Char('0'));
        text = (hours > 0.0 ? QString::number(static_cast<qint64>(hours)) + QLatin1Char(':') +
                                      (minutes < 10.0 ? QStringLiteral("0") : QString())
                            : QString()) +
               QString::number(static_cast<qint64>(minutes)) + QLatin1Char(':') + text;
    }
    return (seconds < 0.0 && total > 0.0 ? QStringLiteral("-") : QString()) + text;
}

}  // namespace

ResultFormat &ResultFormat::Instance() {
    static ResultFormat *format = new ResultFormat();
    return *format;
}

QString ResultFormat::unit(const QString &kind) {
    if (kind == QStringLiteral("speed")) return QStringLiteral("km/h");
    if (kind == QStringLiteral("distance")) return QStringLiteral("m");
    if (kind == QStringLiteral("drift")) return QStringLiteral("mm");
    return {};
}

QString ResultFormat::header(const QString &label, const QString &kind) {
    const QString shown = unit(kind);
    return shown.isEmpty() ? label : label + QStringLiteral(" (") + shown + QLatin1Char(')');
}

QVariantList ResultFormat::bounds(const QString &kind) {
    if (kind == QStringLiteral("speed") || kind == QStringLiteral("time")) return {2, 6};
    if (kind == QStringLiteral("finishTime")) return {2, 9};
    if (kind == QStringLiteral("distance")) return {3, 6};
    if (kind == QStringLiteral("drift")) return {2, 4};
    if (kind == QStringLiteral("integer")) return {0, 0};
    if (kind == QStringLiteral("elapsed")) return {1, 1};
    return {3, 8};
}

bool ResultFormat::isValue(const QVariant &value) {
    if (!value.isValid() || (value.isNull() && !IsNumber(value))) return false;
    if (value.typeId() == QMetaType::QString && value.toString().isEmpty()) return false;
    return std::isfinite(NumberOf(value));
}

QString ResultFormat::Fixed(double value, int decimals) {
    if (std::isnan(value)) return QStringLiteral("NaN");
    if (std::abs(value) >= 1e21) return TextOf(value);
    // the exact digits, then rounded half up
    QString digits = QString::number(std::abs(value), 'f', 60);
    const qsizetype point = digits.indexOf(QLatin1Char('.'));
    const bool up = digits.at(point + 1 + decimals) >= QLatin1Char('5');
    digits.truncate(decimals > 0 ? point + 1 + decimals : point);
    if (up) {
        qsizetype index = digits.size() - 1;
        for (; index >= 0; --index) {
            if (digits.at(index) == QLatin1Char('.')) continue;
            if (digits.at(index) != QLatin1Char('9')) {
                digits[index] = QChar(digits.at(index).unicode() + 1);
                break;
            }
            digits[index] = QLatin1Char('0');
        }
        if (index < 0) digits.prepend(QLatin1Char('1'));
    }
    return (value < 0.0 ? QStringLiteral("-") : QString()) + digits;
}

QString ResultFormat::Trimmed(const QString &text) {
    // decimals past the game's hundredths that are all zeros say nothing
    static const QRegularExpression zeros(QStringLiteral("(\\.\\d\\d\\d*?)0+$"));
    return QString(text).replace(zeros, QStringLiteral("\\1"));
}

QString ResultFormat::format(const QString &kind, const QVariant &value, int decimals) {
    if (!isValue(value)) return QStringLiteral("—");
    const double shown = Shown(kind, NumberOf(value));
    if (kind == QStringLiteral("finishTime")) return Trimmed(RaceTime(shown, decimals, true));
    if (kind == QStringLiteral("time")) return RaceTime(shown, decimals, true);
    if (kind == QStringLiteral("elapsed")) return RaceTime(shown, decimals, false);
    return Fixed(shown, decimals);
}

HistoryFormat &HistoryFormat::Instance() {
    static HistoryFormat *format = new HistoryFormat();
    return *format;
}

QString HistoryFormat::result(const QVariantMap &row, bool withUnit) {
    const QVariant value = row.value(QStringLiteral("result"));
    if (!ResultFormat::isValue(value)) {
        const QString text = row.value(QStringLiteral("resultText")).toString();
        return !text.isEmpty() ? text : QStringLiteral("—");
    }
    const QString kind = row.value(QStringLiteral("resultKind")).toString();
    const QString text = ResultFormat::format(kind, value, ResultFormat::bounds(kind).at(1).toInt());
    const QString unit = ResultFormat::unit(kind);
    return withUnit && !unit.isEmpty() ? text + QLatin1Char(' ') + unit : text;
}

QString HistoryFormat::change(const QVariantMap &row, bool withUnit) {
    const QVariant value = row.value(QStringLiteral("change"));
    if (!ResultFormat::isValue(value)) {
        const QString text = row.value(QStringLiteral("changeText")).toString();
        return !text.isEmpty() ? text : QStringLiteral("—");
    }
    const double change = NumberOf(value);
    if (change == 0.0) return QStringLiteral("0");
    const QString kind = row.value(QStringLiteral("resultKind")).toString();
    const bool time = kind == QStringLiteral("time");
    const bool finish = kind == QStringLiteral("finishTime");
    const QString magnitude = ResultFormat::format(
            time || finish ? QStringLiteral("number") : kind,
            std::abs(time ? change / 1000.0 : finish ? change / 1e9 : change),
            ResultFormat::bounds(kind).at(1).toInt());
    const QString unit = time || finish ? QStringLiteral("s") : ResultFormat::unit(kind);
    return (change > 0.0 ? QStringLiteral("+") : QStringLiteral("-")) +
           (finish ? ResultFormat::Trimmed(magnitude) : magnitude) +
           (withUnit && !unit.isEmpty() ? QLatin1Char(' ') + unit : QString());
}

int HistoryFormat::direction(const QVariantMap &row) {
    const QVariant gain = row.value(QStringLiteral("gain"));
    if (!ResultFormat::isValue(gain) || NumberOf(gain) == 0.0) return 0;
    return NumberOf(gain) > 0.0 ? 1 : -1;
}

QString HistoryFormat::when(double milliseconds) {
    if (!std::isfinite(milliseconds) || milliseconds == 0.0) return QStringLiteral("—");
    const QDateTime date = QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(milliseconds));
    const QDateTime now = QDateTime::currentDateTime();
    const QLocale english(QLocale::English);
    const QString time = date.toString(QStringLiteral("HH:mm"));
    if (date.date() == now.date()) return time;
    const QString day = QString::number(date.date().day()) + QLatin1Char(' ') +
                        english.monthName(date.date().month(), QLocale::ShortFormat);
    return date.date().year() == now.date().year() ? day + QLatin1Char(' ') + time
                                                   : day + QLatin1Char(' ') + QString::number(date.date().year());
}

QString HistoryFormat::date(double milliseconds) {
    if (!std::isfinite(milliseconds) || milliseconds == 0.0) return QStringLiteral("—");
    const QDateTime date = QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(milliseconds));
    const QLocale english(QLocale::English);
    return QString::number(date.date().day()) + QLatin1Char(' ') +
           english.monthName(date.date().month(), QLocale::ShortFormat) + QLatin1Char(' ') +
           QString::number(date.date().year()) + QStringLiteral(", ") + date.toString(QStringLiteral("HH:mm:ss"));
}

int HistoryFormat::ColumnDecimals(const QVariantMap &column) {
    const QVariant own = column.value(QStringLiteral("decimals"));
    if (own.isValid() && !own.isNull()) return own.toInt();
    // when the best was measured: a tick (rows saved before columns said so)
    if (column.value(QStringLiteral("label")).toString() == QLatin1String("At")) return 2;
    return ResultFormat::bounds(column.value(QStringLiteral("kind")).toString()).at(1).toInt();
}

QVariantList HistoryFormat::figures(const QVariantMap &row) {
    QVariantList out;
    const auto add = [&out](const QString &label, const QString &value, const QString &tip = {}) {
        if (value.isEmpty() || value == QStringLiteral("—")) return;
        out.push_back(QVariantMap{{QStringLiteral("label"), label}, {QStringLiteral("value"), value},
                                  {QStringLiteral("tip"), tip}});
    };
    const QVariantMap record = row.value(QStringLiteral("record")).toMap();
    const QVariantList columns = record.value(QStringLiteral("columns")).toList();
    const QVariant metrics = record.value(QStringLiteral("metrics"));
    // the first column is the result itself
    for (qsizetype i = 1; i < columns.size(); ++i) {
        const QVariantMap column = columns.at(i).toMap();
        if (column.value(QStringLiteral("label")).toString() == QLatin1String("At")) continue;  // a History column
        const QString kind = column.value(QStringLiteral("kind")).toString();
        const QString unit = ResultFormat::unit(kind);
        const QString value = ResultFormat::format(kind, At(metrics, static_cast<int>(i)), ColumnDecimals(column));
        add(column.value(QStringLiteral("label")).toString(),
            value == QStringLiteral("—") || unit.isEmpty() ? value : value + QLatin1Char(' ') + unit,
            column.value(QStringLiteral("tooltip")).toString());
    }
    const QVariantMap approximate = record.value(QStringLiteral("approximate")).toMap();
    if (!approximate.isEmpty() && !columns.isEmpty()) {
        const QVariantMap first = columns.front().toMap();
        const QString kind = first.value(QStringLiteral("kind")).toString();
        add(tr("Approximate"), ResultFormat::format(kind, approximate.value(QStringLiteral("score")), ColumnDecimals(first)),
            tr("What the approximate physics expected for this result"));
        const QVariant drift = approximate.value(QStringLiteral("driftMm"));
        if (ResultFormat::isValue(drift))
            add(tr("Drift"), ResultFormat::format(QStringLiteral("drift"), drift, 2) + QStringLiteral(" mm"),
                tr("How far the exact run strayed from the approximate one"));
    }
    add(tr("Attempts"), row.value(QStringLiteral("attemptsText")).toString(),
        TextOf(row.value(QStringLiteral("attemptsExactText"))));
    add(tr("Time spent"), elapsed(row.value(QStringLiteral("elapsedMs"))));
    add(tr("When"), when(NumberOf(row.value(QStringLiteral("at")))), date(NumberOf(row.value(QStringLiteral("at")))));
    return out;
}

QVariantList HistoryFormat::facts(const QVariantMap &row) {
    QVariantList out;
    const auto add = [&out](const QString &label, const QString &value) {
        if (value.isEmpty()) return;
        out.push_back(QVariantMap{{QStringLiteral("label"), label}, {QStringLiteral("value"), value}});
    };
    const bool local = row.value(QStringLiteral("local")).toBool();
    add(tr("TAS"), row.value(QStringLiteral("tasName")).toString());
    if (!local) add(tr("By"), row.value(QStringLiteral("owner")).toString());
    const QString tab = row.value(QStringLiteral("tabName")).toString();
    if (!tab.isEmpty())
        add(tr("Tab"), local && !row.value(QStringLiteral("tabOpen")).toBool() ? tr("%1 (closed)").arg(tab) : tab);
    const QString restart = TextOf(row.value(QStringLiteral("restart")));
    const double search = NumberOf(row.value(QStringLiteral("searchNumber")));
    if (row.value(QStringLiteral("running")).toBool()) {
        add(tr("Restart"), search > 0.0 ? tr("%1 of search %2, running").arg(restart).arg(search) : tr("%1, running").arg(restart));
    } else if (NumberOf(row.value(QStringLiteral("restart"))) >= 0.0) {
        add(tr("Restart"), search > 0.0 ? tr("%1 of search %2").arg(restart).arg(search) : restart);
    }
    const double base = NumberOf(row.value(QStringLiteral("baseRevision")));
    const double now = NumberOf(row.value(QStringLiteral("tasRevision")));
    if (base >= 0.0)
        add(tr("From base"), now > base ? tr("revision %1 (now %2)").arg(base).arg(now) : tr("revision %1").arg(base));
    add(tr("Target"), row.value(QStringLiteral("target")).toString());
    add(tr("Settings"), row.value(QStringLiteral("settings")).toString());
    QStringList passes;
    for (const QVariant &pass : row.value(QStringLiteral("passes")).toList()) passes.push_back(pass.toString());
    add(tr("Passes"), passes.join(QStringLiteral(", ")));
    add(tr("From"), row.value(QStringLiteral("source")).toString());
    add(tr("Kept"), kept(row));
    return out;
}

QString HistoryFormat::elapsed(const QVariant &milliseconds) {
    if (!milliseconds.isValid() || milliseconds.isNull() || NumberOf(milliseconds) < 0.0) return QStringLiteral("—");
    return ResultFormat::format(QStringLiteral("elapsed"), milliseconds, 1);
}

QString HistoryFormat::kept(const QVariantMap &row) {
    QStringList parts;
    for (const QVariant &value : row.value(QStringLiteral("kept")).toList()) {
        const QVariantMap entry = value.toMap();
        const QString tas = entry.value(QStringLiteral("tasName")).toString();
        parts.push_back(entry.value(QStringLiteral("kind")).toString() == QStringLiteral("history")
                ? tr("Started TAS %1").arg(tas)
                : tr("Kept in %1 as revision %2").arg(tas, TextOf(entry.value(QStringLiteral("revision")))));
    }
    return parts.join(QStringLiteral(" · "));
}

QString HistoryFormat::place(const QVariantMap &row) {
    QStringList parts;
    if (NumberOf(row.value(QStringLiteral("searchNumber"))) > 0.0) {
        parts.push_back(tr("Search %1").arg(TextOf(row.value(QStringLiteral("searchNumber")))));
    }
    const QString restart = TextOf(row.value(QStringLiteral("restart")));
    if (row.value(QStringLiteral("running")).toBool()) {
        parts.push_back(tr("restart %1, running").arg(restart));
    } else if (NumberOf(row.value(QStringLiteral("restart"))) >= 0.0) {
        parts.push_back(tr("restart %1").arg(restart));
    }
    return parts.join(QStringLiteral(", "));
}

QString HistoryFormat::liveBest(const QVariant &live) {
    const QVariantMap row = live.toMap();
    const QVariantList columns = row.value(QStringLiteral("columns")).toList();
    if (columns.isEmpty()) return {};
    const QString kind = columns.front().toMap().value(QStringLiteral("kind")).toString();
    const QVariant value = At(row.value(QStringLiteral("metrics")), 0);
    if (!ResultFormat::isValue(value)) return {};
    const QString unit = ResultFormat::unit(kind);
    return ResultFormat::format(kind, value, ResultFormat::bounds(kind).at(1).toInt()) +
           (unit.isEmpty() ? QString() : QLatin1Char(' ') + unit);
}

QString HistoryFormat::attempts(bool shown, const QString &count, bool running, const QString &throughput) {
    if (!shown) return {};
    return tr("%1 attempts").arg(count) +
           (running && !throughput.isEmpty() ? QStringLiteral(" · ") + tr("%1/s").arg(throughput) : QString());
}

ResultTableModel::ResultTableModel(QObject *parent) : QAbstractListModel(parent) {}

int ResultTableModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : static_cast<int>(lines_.size());
}

QVariant ResultTableModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= static_cast<int>(lines_.size())) return {};
    const Line &line = lines_[static_cast<std::size_t>(index.row())];
    switch (role) {
    case SourceRole:
        return line.source;
    case RowRole:
        return line.row;
    case BestRole:
        return line.best;
    case CellsRole:
        return line.cells;
    case TipsRole:
        return line.tips;
    default:
        return {};
    }
}

QHash<int, QByteArray> ResultTableModel::roleNames() const {
    return {{SourceRole, "source"}, {RowRole, "row"}, {BestRole, "best"}, {CellsRole, "cells"}, {TipsRole, "tips"}};
}

void ResultTableModel::setRows(const QVariantList &rows) {
    rows_ = rows;
    emit rowsChanged();
    rebuild();
}

void ResultTableModel::setLiveRow(const QVariant &row) {
    liveRow_ = row;
    emit rowsChanged();
    rebuild();
}

void ResultTableModel::setSortable(bool sortable) {
    if (sortable == sortable_) return;
    sortable_ = sortable;
    emit sortChanged();
}

void ResultTableModel::setSortColumn(const QString &column) {
    if (column == sortColumn_) return;
    sortColumn_ = column;
    emit sortChanged();
    rebuild();
}

void ResultTableModel::setSortAscending(bool ascending) {
    if (ascending == sortAscending_) return;
    sortAscending_ = ascending;
    emit sortChanged();
    rebuild();
}

void ResultTableModel::setFitWidth(qreal width) {
    if (qFuzzyCompare(width, fitWidth_)) return;
    fitWidth_ = width;
    emit layoutChanged();
    buildWidths();
    emit tableChanged();
}

void ResultTableModel::setCellFont(const QFont &font) {
    if (font == cellFont_) return;
    cellFont_ = font;
    emit layoutChanged();
    buildWidths();
    emit tableChanged();
}

void ResultTableModel::setHeaderFont(const QFont &font) {
    if (font == headerFont_) return;
    headerFont_ = font;
    emit layoutChanged();
    buildWidths();
    emit tableChanged();
}

QVariantList ResultTableModel::body() const {
    QVariantList body;
    for (const Line &line : lines_) {
        body.push_back(QVariantMap{{QStringLiteral("source"), line.source},
                                   {QStringLiteral("row"), line.row},
                                   {QStringLiteral("best"), line.best},
                                   {QStringLiteral("cells"), line.cells},
                                   {QStringLiteral("tips"), line.tips}});
    }
    return body;
}

bool ResultTableModel::hasLive() const {
    return liveRow_.toMap().contains(QStringLiteral("columns"));
}

void ResultTableModel::rebuild() {
    buildColumns();
    const std::size_t before = lines_.size();
    std::vector<Line> previous = std::move(lines_);
    lines_.clear();
    buildBody();
    std::vector<Line> next = std::move(lines_);
    lines_ = std::move(previous);
    // the lines kept get their new values; only extra lines come or go
    const std::size_t after = next.size();
    if (after < before) {
        beginRemoveRows({}, static_cast<int>(after), static_cast<int>(before) - 1);
        lines_.resize(after);
        endRemoveRows();
    }
    const std::size_t kept = std::min(before, after);
    for (std::size_t index = 0; index < kept; ++index) lines_[index] = next[index];
    if (kept > 0) emit dataChanged(index(0), index(static_cast<int>(kept) - 1));
    if (after > before) {
        beginInsertRows({}, static_cast<int>(before), static_cast<int>(after) - 1);
        for (std::size_t index = before; index < after; ++index) lines_.push_back(next[index]);
        endInsertRows();
    }
    buildWidths();
    emit tableChanged();
}

void ResultTableModel::buildColumns() {
    columns_.clear();
    columnList_.clear();
    const bool live = hasLive();
    if (!live && rows_.isEmpty()) return;
    const QVariantMap source = live ? liveRow_.toMap() : rows_.front().toMap();
    QVariantList all = rows_;
    if (live) all.push_back(liveRow_);
    const QVariantList result = source.value(QStringLiteral("columns")).toList();
    columns_.push_back(Column{QStringLiteral("copy"), {}, {}, {}, {}, 0, {}, {}, {}, {}});
    for (qsizetype i = 0; i < result.size(); ++i) {
        const QVariantMap c = result.at(i).toMap();
        Column column;
        column.id = QStringLiteral("m%1").arg(i);
        column.kind = c.value(QStringLiteral("kind")).toString();
        column.label = ResultFormat::header(c.value(QStringLiteral("label")).toString(), column.kind);
        column.better = c.value(QStringLiteral("better")).toString();
        column.tooltip = c.value(QStringLiteral("tooltip")).toString();
        column.decimals = HistoryFormat::ColumnDecimals(c);
        const int metric = static_cast<int>(i);
        column.value = [metric](const QVariantMap &r) { return At(r.value(QStringLiteral("metrics")), metric); };
        const QVariant objective = c.value(QStringLiteral("objective"));
        if (objective.isValid() && !objective.isNull()) {
            const int score = objective.toInt();
            column.sortValue = [score](const QVariantMap &r) {
                return At(r.value(QStringLiteral("objectiveScores")), score);
            };
        }
        columns_.push_back(std::move(column));
    }
    const bool approximate = std::any_of(all.begin(), all.end(), [](const QVariant &r) {
        return r.toMap().contains(QStringLiteral("approximate"));
    });
    if (approximate) {
        const QVariantMap first = result.isEmpty()
                ? QVariantMap{{QStringLiteral("kind"), QStringLiteral("number")}} : result.front().toMap();
        const QString kind = first.value(QStringLiteral("kind")).toString();
        const auto approximateOf = [](const QVariantMap &r, const char *key) {
            const QVariant approximation = r.value(QStringLiteral("approximate"));
            return approximation.isValid() && !approximation.isNull()
                    ? approximation.toMap().value(QString::fromLatin1(key)) : QVariant::fromValue(nullptr);
        };
        Column estimate;
        estimate.id = QStringLiteral("approximate");
        estimate.label = ResultFormat::header(tr("Approximate"), kind);
        estimate.kind = kind;
        estimate.better = first.value(QStringLiteral("better")).toString();
        estimate.tooltip = tr("What the approximate physics expected for this result");
        estimate.value = [approximateOf](const QVariantMap &r) { return approximateOf(r, "score"); };
        columns_.push_back(std::move(estimate));
        Column drift;
        drift.id = QStringLiteral("drift");
        drift.label = ResultFormat::header(tr("Drift"), QStringLiteral("drift"));
        drift.kind = QStringLiteral("drift");
        drift.better = QStringLiteral("lower");
        drift.tooltip = tr("How far the exact run strayed from the approximate one");
        drift.value = [approximateOf](const QVariantMap &r) { return approximateOf(r, "driftMm"); };
        columns_.push_back(std::move(drift));
    }
    Column attempts;
    attempts.id = QStringLiteral("attempts");
    attempts.label = tr("Attempts");
    attempts.kind = QStringLiteral("integer");
    attempts.value = [](const QVariantMap &r) {
        return QVariant(NumberOf(Either(r, QStringLiteral("attemptsExact"), QStringLiteral("attempts"))));
    };
    attempts.text = [](const QVariantMap &r) {
        return TextOf(Either(r, QStringLiteral("attemptsText"), QStringLiteral("attempts")));
    };
    attempts.cellTip = [](const QVariantMap &r) {
        const QVariant exact = r.value(QStringLiteral("attemptsExactText"));
        return exact.isValid() && !exact.isNull() ? TextOf(exact) : QString();
    };
    columns_.push_back(std::move(attempts));
    Column elapsed;
    elapsed.id = QStringLiteral("elapsed");
    elapsed.label = tr("Elapsed");
    elapsed.kind = QStringLiteral("elapsed");
    elapsed.value = [](const QVariantMap &r) { return r.value(QStringLiteral("elapsedMs")); };
    columns_.push_back(std::move(elapsed));
    Column restart;
    restart.id = QStringLiteral("restart");
    restart.label = tr("Restart");
    restart.kind = QStringLiteral("integer");
    restart.value = [](const QVariantMap &r) { return r.value(QStringLiteral("restart")); };
    restart.text = [](const QVariantMap &r) {
        return r.value(QStringLiteral("running")).toBool() ? tr("Running") : TextOf(r.value(QStringLiteral("restart")));
    };
    columns_.push_back(std::move(restart));
    // when each restart ran (the live best has no date yet)
    if (std::any_of(rows_.begin(), rows_.end(), [](const QVariant &r) {
            return NumberOf(r.toMap().value(QStringLiteral("at"))) > 0.0;
        })) {
        Column when;
        when.id = QStringLiteral("when");
        when.label = tr("When");
        when.value = [](const QVariantMap &r) { return r.value(QStringLiteral("at")); };
        when.text = [](const QVariantMap &r) { return HistoryFormat::when(NumberOf(r.value(QStringLiteral("at")))); };
        when.cellTip = [](const QVariantMap &r) { return HistoryFormat::date(NumberOf(r.value(QStringLiteral("at")))); };
        columns_.push_back(std::move(when));
    }
    // the decimals each column shows (a stored result column may say its own)
    for (Column &column : columns_) {
        if (!column.kind.isEmpty() && column.decimals < 0)
            column.decimals = ResultFormat::bounds(column.kind).at(1).toInt();
        columnList_.push_back(QVariantMap{{QStringLiteral("id"), column.id},
                                          {QStringLiteral("label"), column.label},
                                          {QStringLiteral("kind"), column.kind},
                                          {QStringLiteral("better"), column.better},
                                          {QStringLiteral("tooltip"), column.tooltip}});
    }
}

int ResultTableModel::compare(const Column &column, bool ascending, const QVariantMap &a,
                              const QVariantMap &b) const {
    const auto &key = column.sortValue ? column.sortValue : column.value;
    const double av = NumberOf(key(a)), bv = NumberOf(key(b));
    const bool aMissing = !std::isfinite(av), bMissing = !std::isfinite(bv);
    if (aMissing != bMissing) return aMissing ? 1 : -1;
    if (!aMissing && av != bv) return (av < bv ? -1 : 1) * (ascending ? 1 : -1);
    const double attempts = NumberOf(Either(a, QStringLiteral("attemptsExact"), QStringLiteral("attempts"))) -
                            NumberOf(Either(b, QStringLiteral("attemptsExact"), QStringLiteral("attempts")));
    if (attempts != 0.0 && !std::isnan(attempts)) return attempts < 0.0 ? -1 : 1;
    const double restarts = NumberOf(a.value(QStringLiteral("restart"))) - NumberOf(b.value(QStringLiteral("restart")));
    return restarts < 0.0 ? -1 : restarts > 0.0 ? 1 : 0;
}

void ResultTableModel::buildBody() {
    lines_.clear();
    if (columns_.empty()) return;
    const auto bestFirst = [](const Column &column) { return column.better != QStringLiteral("higher"); };
    const auto chosen = std::find_if(columns_.begin(), columns_.end(),
                                     [this](const Column &column) { return column.id == sortColumn_; });
    const Column &sortBy = chosen != columns_.end() ? *chosen : columns_.at(std::min<std::size_t>(1, columns_.size() - 1));
    const bool ascending = sortColumn_.isEmpty() ? bestFirst(sortBy) : sortAscending_;
    struct Entry {
        QVariantMap row;
        int source;
    };
    std::vector<Entry> order;
    for (qsizetype i = 0; i < rows_.size(); ++i) order.push_back({rows_.at(i).toMap(), static_cast<int>(i)});
    std::stable_sort(order.begin(), order.end(), [&](const Entry &x, const Entry &y) {
        return compare(sortBy, ascending, x.row, y.row) < 0;
    });
    if (hasLive()) order.insert(order.begin(), Entry{liveRow_.toMap(), -1});
    // the best row: by the first result column, when it has a better way
    const Entry *best = nullptr;
    if (columns_.size() > 1 && !columns_[1].better.isEmpty()) {
        const Column &first = columns_[1];
        const auto &key = first.sortValue ? first.sortValue : first.value;
        for (const Entry &entry : order) {
            if (!ResultFormat::isValue(key(entry.row))) continue;
            if (best == nullptr ||
                compare(first, first.better == QStringLiteral("lower"), entry.row, best->row) < 0) {
                best = &entry;
            }
        }
    }
    for (const Entry &entry : order) {
        Line line;
        line.source = entry.source;
        line.row = entry.row;
        line.best = &entry == best && order.size() > 1;
        for (const Column &column : columns_) {
            line.cells.push_back(column.id == QStringLiteral("copy") ? QString()
                                 : column.text ? column.text(entry.row)
                                               : ResultFormat::format(column.kind, column.value(entry.row),
                                                                      column.decimals));
            line.tips.push_back(column.cellTip ? column.cellTip(entry.row) : QString());
        }
        lines_.push_back(std::move(line));
    }
}

void ResultTableModel::buildWidths() {
    widths_.clear();
    const QFontMetricsF cell(cellFont_);
    const QFontMetricsF header(headerFont_);
    std::vector<double> widths;
    for (std::size_t index = 0; index < columns_.size(); ++index) {
        const Column &column = columns_[index];
        if (column.id == QStringLiteral("copy")) {
            widths.push_back(34.0);
            continue;
        }
        double width = header.horizontalAdvance(column.label + QStringLiteral(" ↑")) + 18.0;
        for (const Line &line : lines_) {
            width = std::max(width, cell.horizontalAdvance(line.cells.value(static_cast<qsizetype>(index))) + 18.0);
        }
        widths.push_back(std::ceil(width));
    }
    if (fitWidth_ > 0.0) {
        for (const QString &id : {QStringLiteral("restart"), QStringLiteral("elapsed")}) {
            double sum = 0.0;
            for (const double width : widths) sum += width;
            if (sum <= fitWidth_) break;
            for (std::size_t index = 0; index < columns_.size(); ++index) {
                if (columns_[index].id == id) widths[index] = 0.0;
            }
        }
    }
    for (const double width : widths) widths_.push_back(width);
}

void ResultTableModel::sortBy(const QString &column) {
    if (!sortable_ || column == QStringLiteral("copy")) return;
    const auto found = std::find_if(columns_.begin(), columns_.end(),
                                    [&column](const Column &entry) { return entry.id == column; });
    if (found == columns_.end()) return;
    const bool bestFirst = found->better != QStringLiteral("higher");
    const QString current = sortColumn_.isEmpty() ? QStringLiteral("m0") : sortColumn_;
    bool ascending = false;
    if (current == column) {
        const bool wasAscending = sortColumn_.isEmpty() ? bestFirst : sortAscending_;
        ascending = !wasAscending;
    } else {
        ascending = column == QStringLiteral("restart") || column == QStringLiteral("attempts") ||
                    column == QStringLiteral("elapsed") || bestFirst;
    }
    sortColumn_ = column;
    sortAscending_ = ascending;
    emit sortChanged();
    rebuild();
}

QString ResultTableModel::arrow(const QString &column) const {
    const QString current = sortColumn_.isEmpty() ? QStringLiteral("m0") : sortColumn_;
    if (!sortable_ || current != column) return {};
    const auto found = std::find_if(columns_.begin(), columns_.end(),
                                    [&column](const Column &entry) { return entry.id == column; });
    const bool bestFirst = found == columns_.end() || found->better != QStringLiteral("higher");
    const bool ascending = sortColumn_.isEmpty() ? bestFirst : sortAscending_;
    return ascending ? QStringLiteral(" ↑") : QStringLiteral(" ↓");
}

}  // namespace forevertas::app
