#include "app/condition_browser.h"

#include <QSet>

#include <algorithm>
#include <functional>

namespace forevertas::app {
namespace {

bool NameCharacter(QChar character) {
    return character.isLetterOrNumber() || character == QLatin1Char('_') || character == QLatin1Char('.');
}

}  // namespace

ConditionBrowser::ConditionBrowser(QObject *parent) : QObject(parent) { buildTree(); }

void ConditionBrowser::setReference(const QVariantList &reference) {
    if (reference == reference_) return;
    reference_ = reference;
    scheduleBuild();
}

void ConditionBrowser::setCustomTarget(bool customTarget) {
    if (customTarget == customTarget_) return;
    customTarget_ = customTarget;
    scheduleBuild();
}

void ConditionBrowser::setTelemetry(bool telemetry) {
    if (telemetry == telemetry_) return;
    telemetry_ = telemetry;
    scheduleBuild();
}

void ConditionBrowser::setPointTarget(bool pointTarget) {
    if (pointTarget == pointTarget_) return;
    pointTarget_ = pointTarget;
    scheduleBuild();
}

// Once for all the properties a QML editor sets as it is made (four builds of the whole reference froze the
// window); at once after that.
void ConditionBrowser::scheduleBuild() {
    if (!constructing_) buildTree();
}

void ConditionBrowser::classBegin() { constructing_ = true; }

void ConditionBrowser::componentComplete() {
    constructing_ = false;
    buildTree();
}

void ConditionBrowser::setQuery(const QString &query) {
    if (query == query_) return;
    query_ = query;
    resolve();
}

QString ConditionBrowser::wordBefore(const QString &text, int cursor) {
    int start = std::clamp(cursor, 0, static_cast<int>(text.size()));
    const int end = start;
    while (start > 0 && NameCharacter(text.at(start - 1))) --start;
    return text.mid(start, end - start);
}

QVariantList ConditionBrowser::wordAround(const QString &text, int cursor) {
    int start = std::clamp(cursor, 0, static_cast<int>(text.size()));
    int end = start;
    while (start > 0 && NameCharacter(text.at(start - 1))) --start;
    while (end < text.size() && NameCharacter(text.at(end))) ++end;
    return {start, end};
}

void ConditionBrowser::buildTree() {
    nodes_.assign(1, Node{});
    aliases_.clear();
    aliasOrder_.clear();
    entries_.clear();
    for (const QVariant &value : std::as_const(reference_)) {
        const QVariantMap entry = value.toMap();
        // in this editor's context
        if ((customTarget_ || telemetry_) && entry.value(QStringLiteral("conditionsOnly")).toBool()) continue;
        if (customTarget_ && entry.value(QStringLiteral("notInCustomTargets")).toBool()) continue;
        if (!customTarget_ && entry.value(QStringLiteral("customTargetsOnly")).toBool()) continue;
        if (!telemetry_ && entry.value(QStringLiteral("telemetryOnly")).toBool()) continue;
        if (telemetry_ && entry.value(QStringLiteral("notInTelemetry")).toBool()) continue;
        if (entry.value(QStringLiteral("needsPointTarget")).toBool() && !pointTarget_) continue;
        entries_.push_back(entry);
        int node = 0;
        for (const QString &segment : entry.value(QStringLiteral("name")).toString().split(QLatin1Char('.'))) {
            const QString key = segment.toLower();
            int child = nodes_[static_cast<std::size_t>(node)].index.value(key, -1);
            if (child < 0) {
                Node made;
                made.segment = segment;
                const QString &path = nodes_[static_cast<std::size_t>(node)].path;
                made.path = path.isEmpty() ? segment : path + QLatin1Char('.') + segment;
                made.parent = node;
                child = static_cast<int>(nodes_.size());
                nodes_.push_back(std::move(made));
                nodes_[static_cast<std::size_t>(node)].index.insert(key, child);
                nodes_[static_cast<std::size_t>(node)].children.push_back(child);
            }
            node = child;
        }
        nodes_[static_cast<std::size_t>(node)].entry = entry;
        nodes_[static_cast<std::size_t>(node)].hasEntry = true;
        for (int counted = node; counted >= 0; counted = nodes_[static_cast<std::size_t>(counted)].parent) {
            ++nodes_[static_cast<std::size_t>(counted)].entryCount;
        }
        for (const QVariant &alias : entry.value(QStringLiteral("aliases")).toList()) {
            const QString key = alias.toString().toLower();
            if (!aliases_.contains(key)) aliasOrder_.push_back(key);
            aliases_.insert(key, node);
        }
    }
    // An alias is listed in the branch that holds its last segment, e.g.
    // "car.x" in "car" although it means car.position.x.
    for (const QString &alias : aliasOrder_) {
        const qsizetype dot = alias.lastIndexOf(QLatin1Char('.'));
        const int parent = dot < 0 ? 0 : findNode(alias.left(dot));
        if (parent >= 0) {
            nodes_[static_cast<std::size_t>(parent)].localAliases.emplace_back(alias.mid(dot + 1), aliases_.value(alias));
        }
    }
    emit treeChanged();
    resolve();
}

int ConditionBrowser::findNode(const QString &path) const {
    int node = 0;
    for (const QString &segment : path.split(QLatin1Char('.'))) {
        const QString key = segment.toLower();
        const Node &at = nodes_[static_cast<std::size_t>(node)];
        int next = at.index.value(key, -1);
        if (next < 0) next = aliases_.value(at.path.isEmpty() ? key : at.path.toLower() + QLatin1Char('.') + key, -1);
        if (next < 0) return -1;
        node = next;
    }
    return node;
}

QVariantMap ConditionBrowser::row(int node, const QString &label, const QString &aliasOf) const {
    const Node &at = nodes_[static_cast<std::size_t>(node)];
    return {{QStringLiteral("label"), label},
            {QStringLiteral("path"), at.path},
            {QStringLiteral("entry"), at.hasEntry ? QVariant(at.entry) : QVariant::fromValue(nullptr)},
            {QStringLiteral("branch"), !at.children.empty()},
            {QStringLiteral("entryCount"), at.entryCount - (at.hasEntry ? 1 : 0)},
            {QStringLiteral("aliasOf"), aliasOf}};
}

void ConditionBrowser::resolve() {
    const QString query = query_.trimmed();
    const qsizetype dot = query.lastIndexOf(QLatin1Char('.'));
    const int node = dot < 0 ? 0 : findNode(query.left(dot));
    const QString partial = (dot < 0 ? query : query.mid(dot + 1)).toLower();
    unknownPath_ = dot < 0 ? QString() : query.left(dot);
    found_ = node >= 0;
    rows_.clear();
    crumbs_.clear();
    currentPath_.clear();
    if (node >= 0) {
        const Node &where = nodes_[static_cast<std::size_t>(node)];
        currentPath_ = where.path;
        for (int at = node; at > 0; at = nodes_[static_cast<std::size_t>(at)].parent) {
            const Node &crumb = nodes_[static_cast<std::size_t>(at)];
            crumbs_.prepend(QVariantMap{{QStringLiteral("label"), crumb.segment}, {QStringLiteral("path"), crumb.path}});
        }
        QSet<int> listed;
        // Names starting with the search text first, then names containing
        // it, so Enter picks the most likely completion.
        for (const bool prefix : {true, false}) {
            for (const int child : where.children) {
                const QString segment = nodes_[static_cast<std::size_t>(child)].segment.toLower();
                if (listed.contains(child) || (prefix ? !segment.startsWith(partial) : !segment.contains(partial))) {
                    continue;
                }
                rows_.push_back(row(child, nodes_[static_cast<std::size_t>(child)].segment, QString()));
                listed.insert(child);
            }
        }
        if (!partial.isEmpty()) {
            for (const auto &[segment, aliased] : where.localAliases) {
                if (!segment.contains(partial)) continue;
                if (nodes_[static_cast<std::size_t>(aliased)].parent == node) {
                    if (listed.contains(aliased)) continue;
                    rows_.push_back(row(aliased, nodes_[static_cast<std::size_t>(aliased)].segment, QString()));
                    listed.insert(aliased);
                } else {
                    rows_.push_back(row(aliased, segment, nodes_[static_cast<std::size_t>(aliased)].path));
                }
            }
            // Nothing in this branch: deeper matches by full name.
            if (rows_.isEmpty()) {
                // Keep the last accepted car as one branch. Its names mirror
                // car.*, and otherwise drown out unqualified property searches.
                const bool namesLastImprovement =
                        query.startsWith(QLatin1String("last"), Qt::CaseInsensitive);
                const std::function<void(int)> deeper = [&](int parent) {
                    for (const int child : nodes_[static_cast<std::size_t>(parent)].children) {
                        const Node &at = nodes_[static_cast<std::size_t>(child)];
                        if (!namesLastImprovement && at.path == QLatin1String("last_improvement")) continue;
                        if (at.hasEntry) {
                            bool matches = at.segment.toLower().contains(partial);
                            for (const QVariant &alias : at.entry.value(QStringLiteral("aliases")).toList()) {
                                matches = matches || alias.toString().toLower().contains(partial);
                            }
                            if (matches) rows_.push_back(row(child, at.path, QString()));
                        }
                        deeper(child);
                    }
                };
                deeper(node);
            }
        }
    }
    emit resultChanged();
}

}  // namespace forevertas::app
