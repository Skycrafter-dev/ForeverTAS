#ifndef FOREVERTAS_APP_RESULT_TABLE_H
#define FOREVERTAS_APP_RESULT_TABLE_H

#include <QAbstractListModel>
#include <QFont>
#include <QObject>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>

#include <functional>
#include <vector>

namespace forevertas::app {

// Result values as History and Current best show them (QML: ResultFormat):
// the unit in the header, every value with all the decimals its kind has,
// times like the race timer (1:14.040000, 6.080000). Kinds (SearchSessionStore
// columns): "speed" (stored m/s, shown km/h), "time" (ms), "finishTime" (ns),
// "distance" (m), "number", "integer"; also "drift" (mm) and "elapsed" (ms).
class ResultFormat : public QObject {
    Q_OBJECT

public:
    static ResultFormat &Instance();

    Q_INVOKABLE static QString unit(const QString &kind);
    Q_INVOKABLE static QString header(const QString &label, const QString &kind);
    // The decimals a kind shows: [fewest, most] (all of them are shown).
    Q_INVOKABLE static QVariantList bounds(const QString &kind);
    // A value there is (not missing, empty or infinite).
    Q_INVOKABLE static bool isValue(const QVariant &value);
    // A stored value as text with `decimals`; a dash when there is none.
    Q_INVOKABLE static QString format(const QString &kind, const QVariant &value, int decimals);
    // `value` with `decimals`, ties rounded up (as JavaScript's toFixed).
    static QString Fixed(double value, int decimals);
    // A finish time's decimals past the hundredths, all zeros, dropped.
    static QString Trimmed(const QString &text);

private:
    ResultFormat() = default;
};

// History rows (HistoryModel roles) as the History and TASes panels and their
// cards show them (QML: HistoryFormat).
class HistoryFormat : public QObject {
    Q_OBJECT

public:
    static HistoryFormat &Instance();

    // The result with all its kind's decimals, its unit when withUnit.
    Q_INVOKABLE static QString result(const QVariantMap &row, bool withUnit);
    // The change from the base it searched from: signed, in the result's
    // unit ("+1.204000", "-0.010000"); "0" when none; "—" when unknown.
    Q_INVOKABLE static QString change(const QVariantMap &row, bool withUnit);
    // Which way the change went for the target: 1 better, -1 worse, 0 none.
    Q_INVOKABLE static int direction(const QVariantMap &row);
    // "14:05" today, "13 Nov 14:05" this year, "13 Nov 2025" before.
    Q_INVOKABLE static QString when(double milliseconds);
    Q_INVOKABLE static QString elapsed(const QVariant &milliseconds);
    // "Kept in Wall line as revision 6 · Started TAS Late brake"
    Q_INVOKABLE static QString kept(const QVariantMap &row);
    // "Search 3, restart 12"
    Q_INVOKABLE static QString place(const QVariantMap &row);
    // A row's figures beside its result, as the History panel shows them:
    // [{label, value, tip}] (its target's other columns, what approximate
    // physics expected, attempts, time spent, when).
    Q_INVOKABLE static QVariantList figures(const QVariantMap &row);
    // ... and what it was: [{label, value}] (TAS, tab and search, base
    // revision, target, settings, passes, source, where it was kept).
    Q_INVOKABLE static QVariantList facts(const QVariantMap &row);
    // The date and time in full: "29 Nov 2026, 14:05:12".
    Q_INVOKABLE static QString date(double milliseconds);
    // The decimals a stored result column shows: its own, else its kind's.
    static int ColumnDecimals(const QVariantMap &column);
    // A search's live best (SearchController.liveRow) as its first result
    // column shows it, with its unit; "" when none yet.
    Q_INVOKABLE static QString liveBest(const QVariant &live);
    // A search's attempts so far and its speed: "2.65k attempts · 67.9/s"
    // (its SearchController's liveMetricsVisible, iterationCountText,
    // running, throughputText).
    Q_INVOKABLE static QString attempts(bool shown, const QString &count, bool running, const QString &throughput);

private:
    HistoryFormat() = default;
};

// A results table's lines (ResultTable.qml): the target's result columns,
// Approximate and Drift for approximate searches, Attempts, Elapsed, Restart.
// Rows are SearchSessionStore rows; the live row (the restart still running)
// stays on top, the others sort by a column (best result first to begin
// with); the best row is marked. One list entry per line: a new set of rows
// only changes the lines' values unless their number changes (the live row
// updates many times a second; its delegates stay).
class ResultTableModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QVariantList rows READ rows WRITE setRows NOTIFY rowsChanged)
    Q_PROPERTY(QVariant liveRow READ liveRow WRITE setLiveRow NOTIFY rowsChanged)
    Q_PROPERTY(bool sortable READ sortable WRITE setSortable NOTIFY sortChanged)
    // "" (the first result column, best first) or a column's id
    Q_PROPERTY(QString sortColumn READ sortColumn WRITE setSortColumn NOTIFY sortChanged)
    Q_PROPERTY(bool sortAscending READ sortAscending WRITE setSortAscending NOTIFY sortChanged)
    // The width the table may take (0: any): Restart, then Elapsed, go
    // first when the columns don't fit.
    Q_PROPERTY(qreal fitWidth READ fitWidth WRITE setFitWidth NOTIFY layoutChanged)
    Q_PROPERTY(QFont cellFont READ cellFont WRITE setCellFont NOTIFY layoutChanged)
    Q_PROPERTY(QFont headerFont READ headerFont WRITE setHeaderFont NOTIFY layoutChanged)
    // [{id, label, kind, better, tooltip}] (the first is "copy")
    Q_PROPERTY(QVariantList columns READ columns NOTIFY tableChanged)
    Q_PROPERTY(QVariantList widths READ widths NOTIFY tableChanged)
    // The lines, as the list's entries are: [{source, row, best, cells, tips}]
    Q_PROPERTY(QVariantList body READ body NOTIFY tableChanged)

public:
    enum Role { SourceRole = Qt::UserRole + 1, RowRole, BestRole, CellsRole, TipsRole };

    explicit ResultTableModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QVariantList rows() const { return rows_; }
    void setRows(const QVariantList &rows);
    QVariant liveRow() const { return liveRow_; }
    void setLiveRow(const QVariant &row);
    bool sortable() const { return sortable_; }
    void setSortable(bool sortable);
    QString sortColumn() const { return sortColumn_; }
    void setSortColumn(const QString &column);
    bool sortAscending() const { return sortAscending_; }
    void setSortAscending(bool ascending);
    qreal fitWidth() const { return fitWidth_; }
    void setFitWidth(qreal width);
    QFont cellFont() const { return cellFont_; }
    void setCellFont(const QFont &font);
    QFont headerFont() const { return headerFont_; }
    void setHeaderFont(const QFont &font);
    QVariantList columns() const { return columnList_; }
    QVariantList widths() const { return widths_; }
    QVariantList body() const;

    // A header clicked: sorts by it (again: the other way).
    Q_INVOKABLE void sortBy(const QString &column);
    // " ↑", " ↓" on the column sorted by; "" otherwise.
    Q_INVOKABLE QString arrow(const QString &column) const;

signals:
    void rowsChanged();
    void sortChanged();
    void layoutChanged();
    void tableChanged();

private:
    struct Column {
        QString id;
        QString label;
        QString kind;
        QString better;
        QString tooltip;
        int decimals = -1;   // -1: all its kind's
        std::function<QVariant(const QVariantMap &)> value;
        std::function<QVariant(const QVariantMap &)> sortValue;
        std::function<QString(const QVariantMap &)> text;
        std::function<QString(const QVariantMap &)> cellTip;
    };
    struct Line {
        int source = -1;
        QVariantMap row;
        bool best = false;
        QStringList cells;
        QStringList tips;
    };

    void rebuild();
    void buildColumns();
    void buildBody();
    void buildWidths();
    int compare(const Column &column, bool ascending, const QVariantMap &a, const QVariantMap &b) const;
    bool hasLive() const;

    QVariantList rows_;
    QVariant liveRow_;
    bool sortable_ = true;
    QString sortColumn_;
    bool sortAscending_ = true;
    qreal fitWidth_ = 0.0;
    QFont cellFont_;
    QFont headerFont_;
    std::vector<Column> columns_;
    QVariantList columnList_;
    std::vector<Line> lines_;
    QVariantList widths_;
};

}  // namespace forevertas::app

#endif
