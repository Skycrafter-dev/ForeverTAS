#ifndef FOREVERTAS_APP_CONDITION_BROWSER_H
#define FOREVERTAS_APP_CONDITION_BROWSER_H

#include <QHash>
#include <QObject>
#include <QString>
#include <QQmlParserStatus>
#include <QVariantList>
#include <QVariantMap>

#include <utility>
#include <vector>

namespace forevertas::app {

// The condition reference's names as a tree (ConditionReference.qml): the
// search "car.prev.sp" opens the "car" branch, then "prev", and lists its
// children that contain "sp" (those starting with it first), aliases in the
// branch of their last segment, else deeper matches by full name.
class ConditionBrowser : public QObject, public QQmlParserStatus {
    Q_OBJECT
    Q_INTERFACES(QQmlParserStatus)
    // SearchController::conditionReference entries
    Q_PROPERTY(QVariantList reference READ reference WRITE setReference NOTIFY treeChanged)
    // A custom target's editor (no conditions-only entries); the Point
    // target chosen (its entries shown).
    Q_PROPERTY(bool customTarget READ customTarget WRITE setCustomTarget NOTIFY treeChanged)
    // The telemetry's editor: its own names too, none of the search's.
    Q_PROPERTY(bool telemetry READ telemetry WRITE setTelemetry NOTIFY treeChanged)
    Q_PROPERTY(bool pointTarget READ pointTarget WRITE setPointTarget NOTIFY treeChanged)
    // The reference's entries in this editor's context
    Q_PROPERTY(QVariantList entries READ entries NOTIFY treeChanged)
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY resultChanged)
    // [{label, path, entry (or null), branch, entryCount, aliasOf}]
    Q_PROPERTY(QVariantList rows READ rows NOTIFY resultChanged)
    // The branch open: found (false: no such name), its path, its parents
    // ([{label, path}]), the path that names nothing.
    Q_PROPERTY(bool found READ found NOTIFY resultChanged)
    Q_PROPERTY(QString currentPath READ currentPath NOTIFY resultChanged)
    Q_PROPERTY(QVariantList crumbs READ crumbs NOTIFY resultChanged)
    Q_PROPERTY(QString unknownPath READ unknownPath NOTIFY resultChanged)

public:
    explicit ConditionBrowser(QObject *parent = nullptr);

    QVariantList reference() const { return reference_; }
    void setReference(const QVariantList &reference);
    bool customTarget() const { return customTarget_; }
    void setCustomTarget(bool customTarget);
    bool telemetry() const { return telemetry_; }
    void setTelemetry(bool telemetry);
    bool pointTarget() const { return pointTarget_; }
    void setPointTarget(bool pointTarget);
    QVariantList entries() const { return entries_; }
    QString query() const { return query_; }
    void setQuery(const QString &query);
    QVariantList rows() const { return rows_; }
    bool found() const { return found_; }
    QString currentPath() const { return currentPath_; }
    QVariantList crumbs() const { return crumbs_; }
    QString unknownPath() const { return unknownPath_; }

    // The name being typed before `cursor` in `text`.
    Q_INVOKABLE static QString wordBefore(const QString &text, int cursor);
    // The name around `cursor`: [start, end].
    Q_INVOKABLE static QVariantList wordAround(const QString &text, int cursor);

signals:
    void treeChanged();
    void resultChanged();

private:
    struct Node {
        QString segment;
        QString path;
        QVariantMap entry;
        bool hasEntry = false;
        std::vector<int> children;
        QHash<QString, int> index;
        int parent = -1;
        int entryCount = 0;
        std::vector<std::pair<QString, int>> localAliases;
    };

    void buildTree();
    void scheduleBuild();
    void classBegin() override;
    void componentComplete() override;
    void resolve();
    int findNode(const QString &path) const;
    QVariantMap row(int node, const QString &label, const QString &aliasOf) const;

    QVariantList reference_;
    bool constructing_ = false;   // made by QML, its properties not all set yet
    QVariantList entries_;
    bool customTarget_ = false;
    bool telemetry_ = false;
    bool pointTarget_ = false;
    QString query_;
    std::vector<Node> nodes_;
    // lowercase alias -> node, in the order first named
    QHash<QString, int> aliases_;
    std::vector<QString> aliasOrder_;
    QVariantList rows_;
    bool found_ = true;
    QString currentPath_;
    QVariantList crumbs_;
    QString unknownPath_;
};

}  // namespace forevertas::app

#endif
