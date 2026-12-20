#include "app/dock_layout.h"

#include "app/app_settings.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <cmath>

namespace forevertas::app {
namespace {

constexpr int kLayoutVersion = 1;
const QString kCenterId = QStringLiteral("center");

std::unique_ptr<DockNode> CloneNode(const DockNode *node) {
    if (node == nullptr) {
        return nullptr;
    }
    auto copy = std::make_unique<DockNode>();
    copy->kind = node->kind;
    copy->id = node->id;
    copy->row = node->row;
    copy->ratio = node->ratio;
    copy->size = node->size;
    copy->tabs = node->tabs;
    copy->current = node->current;
    copy->first = CloneNode(node->first.get());
    copy->second = CloneNode(node->second.get());
    return copy;
}

std::unique_ptr<DockNode> CenterNode() {
    auto node = std::make_unique<DockNode>();
    node->kind = DockNode::Kind::Center;
    node->id = kCenterId;
    return node;
}

template <typename Visit>
void Walk(DockNode *node, DockNode *parent, const Visit &visit) {
    if (node == nullptr) {
        return;
    }
    visit(node, parent);
    if (node->kind == DockNode::Kind::Split) {
        Walk(node->first.get(), node, visit);
        Walk(node->second.get(), node, visit);
    }
}

QJsonObject RectToJson(const QRectF &rect) {
    return {{QStringLiteral("x"), rect.x()},
            {QStringLiteral("y"), rect.y()},
            {QStringLiteral("w"), rect.width()},
            {QStringLiteral("h"), rect.height()}};
}

QRectF RectFromJson(const QJsonObject &json) {
    return {json.value(QStringLiteral("x")).toDouble(),
            json.value(QStringLiteral("y")).toDouble(),
            json.value(QStringLiteral("w")).toDouble(),
            json.value(QStringLiteral("h")).toDouble()};
}

QStringList StringsFromJson(const QJsonValue &value) {
    QStringList strings;
    for (const QJsonValue &item : value.toArray()) {
        if (item.isString()) {
            strings.append(item.toString());
        }
    }
    return strings;
}

// How a group shows its panels, kept only when not plain tabs.
QString StyleFromJson(const QJsonObject &json) {
    const QString style = json.value(QStringLiteral("style")).toString();
    return style == QStringLiteral("side") || style == QStringLiteral("stacked") ? style : QString();
}

void StyleToJson(const QString &style, const QStringList &expanded, QJsonObject &json) {
    if (style.isEmpty()) return;
    json.insert(QStringLiteral("style"), style);
    json.insert(QStringLiteral("expanded"), QJsonArray::fromStringList(expanded));
}

QJsonObject NodeToJson(const DockNode &node) {
    switch (node.kind) {
    case DockNode::Kind::Center:
        return {{QStringLiteral("type"), QStringLiteral("center")},
                {QStringLiteral("id"), node.id}};
    case DockNode::Kind::Tabs: {
        QJsonObject json{{QStringLiteral("type"), QStringLiteral("tabs")},
                         {QStringLiteral("id"), node.id},
                         {QStringLiteral("tabs"), QJsonArray::fromStringList(node.tabs)},
                         {QStringLiteral("current"), node.current}};
        StyleToJson(node.style, node.expanded, json);
        return json;
    }
    case DockNode::Kind::Split:
        break;
    }
    return {{QStringLiteral("type"), QStringLiteral("split")},
            {QStringLiteral("id"), node.id},
            {QStringLiteral("dir"),
             node.row ? QStringLiteral("row") : QStringLiteral("column")},
            {QStringLiteral("ratio"), node.ratio},
            {QStringLiteral("size"), node.size},
            {QStringLiteral("a"), NodeToJson(*node.first)},
            {QStringLiteral("b"), NodeToJson(*node.second)}};
}

std::unique_ptr<DockNode> NodeFromJson(const QJsonObject &json, int depth) {
    if (depth > 64) {
        return nullptr;
    }
    const QString type = json.value(QStringLiteral("type")).toString();
    auto node = std::make_unique<DockNode>();
    node->id = json.value(QStringLiteral("id")).toString();
    if (type == QStringLiteral("center")) {
        node->kind = DockNode::Kind::Center;
        node->id = kCenterId;
        return node;
    }
    if (node->id.isEmpty() || node->id == kCenterId) {
        return nullptr;
    }
    if (type == QStringLiteral("tabs")) {
        node->kind = DockNode::Kind::Tabs;
        node->tabs = StringsFromJson(json.value(QStringLiteral("tabs")));
        node->current = json.value(QStringLiteral("current")).toString();
        node->style = StyleFromJson(json);
        node->expanded = StringsFromJson(json.value(QStringLiteral("expanded")));
        return node;
    }
    if (type != QStringLiteral("split")) {
        return nullptr;
    }
    node->kind = DockNode::Kind::Split;
    node->row = json.value(QStringLiteral("dir")).toString() !=
                QStringLiteral("column");
    node->ratio = std::clamp(
            json.value(QStringLiteral("ratio")).toDouble(0.5), 0.02, 0.98);
    node->size = std::max(0.0, json.value(QStringLiteral("size")).toDouble(0));
    node->first = NodeFromJson(json.value(QStringLiteral("a")).toObject(),
                               depth + 1);
    node->second = NodeFromJson(json.value(QStringLiteral("b")).toObject(),
                                depth + 1);
    if (!node->first || !node->second) {
        return nullptr;
    }
    return node;
}

bool ContainsCenter(const DockNode *node) {
    if (node == nullptr) {
        return false;
    }
    if (node->kind == DockNode::Kind::Center) {
        return true;
    }
    return node->kind == DockNode::Kind::Split &&
           (ContainsCenter(node->first.get()) ||
            ContainsCenter(node->second.get()));
}

int IdNumber(const QString &id) {
    bool ok = false;
    const int value = id.mid(1).toInt(&ok);
    return ok ? value : 0;
}

struct Live {
    const DockTree::PanelState &state;

    bool operator()(const DockNode *node) const {
        switch (node->kind) {
        case DockNode::Kind::Center:
            return true;
        case DockNode::Kind::Tabs:
            return std::any_of(node->tabs.cbegin(), node->tabs.cend(),
                               [this](const QString &panel) {
                                   return state(panel).shown;
                               });
        case DockNode::Kind::Split:
            break;
        }
        return (*this)(node->first.get()) || (*this)(node->second.get());
    }
};

QSizeF MinimumOf(const DockNode *node, const Live &live, double gap,
                 const QSizeF &centerMinimum) {
    if (node->kind == DockNode::Kind::Center) {
        return centerMinimum;
    }
    if (node->kind == DockNode::Kind::Tabs) {
        QSizeF size;
        for (const QString &panel : node->tabs) {
            const DockPanelState state = live.state(panel);
            if (state.shown) {
                size = size.expandedTo(state.minimum);
            }
        }
        return size;
    }
    const bool firstLive = live(node->first.get());
    const bool secondLive = live(node->second.get());
    if (!firstLive) {
        return MinimumOf(node->second.get(), live, gap, centerMinimum);
    }
    if (!secondLive) {
        return MinimumOf(node->first.get(), live, gap, centerMinimum);
    }
    const QSizeF a = MinimumOf(node->first.get(), live, gap, centerMinimum);
    const QSizeF b = MinimumOf(node->second.get(), live, gap, centerMinimum);
    if (node->row) {
        return {a.width() + b.width() + gap,
                std::max(a.height(), b.height())};
    }
    return {std::max(a.width(), b.width()),
            a.height() + b.height() + gap};
}

QStringList ShownTabs(const QStringList &tabs,
                      const DockTree::PanelState &state) {
    QStringList shown;
    for (const QString &panel : tabs) {
        if (state(panel).shown) {
            shown.append(panel);
        }
    }
    return shown;
}

// Keep the closest candidate within reach of value.
void Nearest(double value, double candidate, double reach,
             std::optional<double> &best) {
    const double distance = std::abs(candidate - value);
    if (distance <= reach &&
        (!best || distance < std::abs(*best - value))) {
        best = candidate;
    }
}

}  // namespace

// ---- DockTree ------------------------------------------------------------

DockTree::DockTree() : root_(CenterNode()) {}

DockTree::DockTree(const DockTree &other)
    : nextId_(other.nextId_),
      root_(CloneNode(other.root_.get())),
      floating_(other.floating_),
      closed_(other.closed_) {}

DockTree &DockTree::operator=(const DockTree &other) {
    if (this != &other) {
        nextId_ = other.nextId_;
        root_ = CloneNode(other.root_.get());
        floating_ = other.floating_;
        closed_ = other.closed_;
    }
    return *this;
}

DockTree::~DockTree() = default;

std::optional<DockTree> DockTree::FromJson(const QJsonObject &json) {
    if (json.value(QStringLiteral("version")).toInt() != kLayoutVersion) {
        return std::nullopt;
    }
    DockTree tree;
    tree.root_ = NodeFromJson(json.value(QStringLiteral("root")).toObject(), 0);
    if (!tree.root_) {
        return std::nullopt;
    }
    int centers = 0;
    int maxId = 0;
    Walk(tree.root_.get(), nullptr, [&](DockNode *node, DockNode *) {
        if (node->kind == DockNode::Kind::Center) {
            ++centers;
        } else {
            maxId = std::max(maxId, IdNumber(node->id));
        }
    });
    if (centers != 1) {
        return std::nullopt;
    }
    for (const QJsonValue &value :
         json.value(QStringLiteral("floating")).toArray()) {
        const QJsonObject object = value.toObject();
        DockFloatingGroup group;
        group.id = object.value(QStringLiteral("id")).toString();
        group.tabs = StringsFromJson(object.value(QStringLiteral("tabs")));
        group.current = object.value(QStringLiteral("current")).toString();
        group.rect = RectFromJson(
                object.value(QStringLiteral("rect")).toObject());
        group.collapsed =
                object.value(QStringLiteral("collapsed")).toBool();
        group.style = StyleFromJson(object);
        group.expanded = StringsFromJson(object.value(QStringLiteral("expanded")));
        if (group.id.isEmpty() || group.tabs.isEmpty() ||
            !group.rect.isValid()) {
            continue;
        }
        maxId = std::max(maxId, IdNumber(group.id));
        tree.floating_.push_back(group);
    }
    tree.closed_ = StringsFromJson(json.value(QStringLiteral("closed")));
    tree.nextId_ = std::max(json.value(QStringLiteral("nextId")).toInt(1),
                            maxId + 1);
    // Empty tab groups can only come from a hand-edited file.
    std::vector<DockNode *> empty;
    Walk(tree.root_.get(), nullptr, [&](DockNode *node, DockNode *) {
        if (node->kind == DockNode::Kind::Tabs && node->tabs.isEmpty()) {
            empty.push_back(node);
        }
    });
    for (DockNode *node : empty) {
        tree.pruneEmpty(node);
    }
    return tree;
}

QJsonObject DockTree::toJson() const {
    QJsonArray floating;
    for (const DockFloatingGroup &group : floating_) {
        QJsonObject json{{QStringLiteral("id"), group.id},
                         {QStringLiteral("tabs"), QJsonArray::fromStringList(group.tabs)},
                         {QStringLiteral("current"), group.current},
                         {QStringLiteral("rect"), RectToJson(group.rect)},
                         {QStringLiteral("collapsed"), group.collapsed}};
        StyleToJson(group.style, group.expanded, json);
        floating.append(json);
    }
    return {{QStringLiteral("version"), kLayoutVersion},
            {QStringLiteral("nextId"), nextId_},
            {QStringLiteral("root"), NodeToJson(*root_)},
            {QStringLiteral("floating"), floating},
            {QStringLiteral("closed"), QJsonArray::fromStringList(closed_)}};
}

QString DockTree::newId() {
    return QStringLiteral("g%1").arg(nextId_++);
}

QString DockTree::reserveId() {
    return newId();
}

QStringList DockTree::panels() const {
    QStringList ids;
    Walk(root_.get(), nullptr, [&](DockNode *node, DockNode *) {
        if (node->kind == DockNode::Kind::Tabs) {
            ids.append(node->tabs);
        }
    });
    for (const DockFloatingGroup &group : floating_) {
        ids.append(group.tabs);
    }
    return ids;
}

DockNode *DockTree::findNode(const QString &id) const {
    DockNode *found = nullptr;
    Walk(root_.get(), nullptr, [&](DockNode *node, DockNode *) {
        if (node->id == id) {
            found = node;
        }
    });
    return found;
}

DockNode *DockTree::findParent(const DockNode *child) const {
    DockNode *found = nullptr;
    Walk(root_.get(), nullptr, [&](DockNode *node, DockNode *parent) {
        if (node == child) {
            found = parent;
        }
    });
    return found;
}

DockNode *DockTree::findTabs(const QString &panel) const {
    DockNode *found = nullptr;
    Walk(root_.get(), nullptr, [&](DockNode *node, DockNode *) {
        if (node->kind == DockNode::Kind::Tabs && node->tabs.contains(panel)) {
            found = node;
        }
    });
    return found;
}

const DockNode *DockTree::node(const QString &id) const {
    return findNode(id);
}

QStringList DockTree::floatingGroups() const {
    QStringList ids;
    for (const DockFloatingGroup &group : floating_) {
        ids.append(group.id);
    }
    return ids;
}

const DockFloatingGroup *DockTree::floatingGroup(const QString &id) const {
    for (const DockFloatingGroup &group : floating_) {
        if (group.id == id) {
            return &group;
        }
    }
    return nullptr;
}

QString DockTree::groupOf(const QString &panel) const {
    if (const DockNode *tabs = findTabs(panel)) {
        return tabs->id;
    }
    for (const DockFloatingGroup &group : floating_) {
        if (group.tabs.contains(panel)) {
            return group.id;
        }
    }
    return {};
}

bool DockTree::isFloating(const QString &group) const {
    return floatingGroup(group) != nullptr;
}

std::optional<DockGroup> DockTree::group(const QString &id) const {
    if (const DockNode *tabs = findNode(id);
        tabs != nullptr && tabs->kind == DockNode::Kind::Tabs) {
        return DockGroup{tabs->id, tabs->tabs, tabs->current, tabs->style, tabs->expanded};
    }
    if (const DockFloatingGroup *floating = floatingGroup(id)) {
        return DockGroup{floating->id, floating->tabs, floating->current, floating->style, floating->expanded};
    }
    return std::nullopt;
}

void DockTree::replaceNode(DockNode *oldNode,
                           std::unique_ptr<DockNode> newNode) {
    DockNode *const parent = findParent(oldNode);
    if (parent == nullptr) {
        root_ = std::move(newNode);
    } else if (parent->first.get() == oldNode) {
        parent->first = std::move(newNode);
    } else {
        parent->second = std::move(newNode);
    }
}

// An empty tab group leaves the tree; its sibling takes the split's place.
void DockTree::pruneEmpty(DockNode *tabs) {
    if (!tabs->tabs.isEmpty()) {
        return;
    }
    DockNode *const parent = findParent(tabs);
    if (parent == nullptr) {
        root_ = CenterNode();
        return;
    }
    std::unique_ptr<DockNode> sibling = std::move(
            parent->first.get() == tabs ? parent->second : parent->first);
    replaceNode(parent, std::move(sibling));
}

bool DockTree::removePanel(const QString &panel) {
    if (DockNode *tabs = findTabs(panel)) {
        tabs->tabs.removeAll(panel);
        tabs->expanded.removeAll(panel);
        if (tabs->current == panel) {
            tabs->current = tabs->tabs.value(0);
        }
        pruneEmpty(tabs);
        return true;
    }
    for (auto it = floating_.begin(); it != floating_.end(); ++it) {
        if (it->tabs.contains(panel)) {
            it->tabs.removeAll(panel);
            it->expanded.removeAll(panel);
            if (it->current == panel) {
                it->current = it->tabs.value(0);
            }
            if (it->tabs.isEmpty()) {
                floating_.erase(it);
            }
            return true;
        }
    }
    return false;
}

std::optional<DockGroup> DockTree::removeGroup(const QString &id) {
    if (DockNode *tabs = findNode(id);
        tabs != nullptr && tabs->kind == DockNode::Kind::Tabs) {
        DockGroup taken{tabs->id, tabs->tabs, tabs->current, tabs->style, tabs->expanded};
        tabs->tabs.clear();
        pruneEmpty(tabs);
        return taken;
    }
    for (auto it = floating_.begin(); it != floating_.end(); ++it) {
        if (it->id == id) {
            DockGroup taken{it->id, it->tabs, it->current, it->style, it->expanded};
            floating_.erase(it);
            return taken;
        }
    }
    return std::nullopt;
}

bool DockTree::dock(const DockGroup &group, const QString &target,
                    const QString &side, double share, double size) {
    if (group.tabs.isEmpty()) {
        return false;
    }
    const QString current =
            group.tabs.contains(group.current) ? group.current
                                               : group.tabs.first();
    if (side == QStringLiteral("center")) {
        if (DockNode *tabs = findNode(target);
            tabs != nullptr && tabs->kind == DockNode::Kind::Tabs) {
            tabs->tabs.append(group.tabs);
            tabs->current = current;
            if (!tabs->expanded.contains(current)) tabs->expanded.append(current);
            return true;
        }
        for (DockFloatingGroup &floating : floating_) {
            if (floating.id == target) {
                floating.tabs.append(group.tabs);
                floating.current = current;
                if (!floating.expanded.contains(current)) floating.expanded.append(current);
                return true;
            }
        }
        return false;
    }
    const bool horizontal = side == QStringLiteral("left") ||
                            side == QStringLiteral("right");
    const bool first = side == QStringLiteral("left") ||
                       side == QStringLiteral("top");
    if (!horizontal && side != QStringLiteral("top") &&
        side != QStringLiteral("bottom")) {
        return false;
    }
    DockNode *const targetNode = target.isEmpty() ? root_.get()
                                                  : findNode(target);
    if (targetNode == nullptr) {
        return false;
    }
    DockNode *const parent = findParent(targetNode);
    std::unique_ptr<DockNode> &slot =
            parent == nullptr ? root_
            : parent->first.get() == targetNode ? parent->first
                                                : parent->second;
    auto tabs = std::make_unique<DockNode>();
    tabs->kind = DockNode::Kind::Tabs;
    tabs->id = !group.id.isEmpty() && findNode(group.id) == nullptr &&
                               floatingGroup(group.id) == nullptr
                       ? group.id
                       : newId();
    tabs->tabs = group.tabs;
    tabs->current = current;
    tabs->style = group.style;
    tabs->expanded = group.expanded;

    auto split = std::make_unique<DockNode>();
    split->kind = DockNode::Kind::Split;
    split->id = newId();
    split->row = horizontal;
    split->ratio = std::clamp(first ? share : 1.0 - share, 0.08, 0.92);
    if (ContainsCenter(targetNode) && size > 0) {
        split->size = size;
    }
    std::unique_ptr<DockNode> taken = std::move(slot);
    split->first = first ? std::move(tabs) : std::move(taken);
    split->second = first ? std::move(taken) : std::move(tabs);
    slot = std::move(split);
    return true;
}

QString DockTree::addFloating(const DockGroup &group, const QRectF &rect) {
    DockFloatingGroup floating;
    floating.id = !group.id.isEmpty() && findNode(group.id) == nullptr &&
                                  floatingGroup(group.id) == nullptr
                          ? group.id
                          : newId();
    floating.tabs = group.tabs;
    floating.current = group.tabs.contains(group.current)
                               ? group.current
                               : group.tabs.value(0);
    floating.style = group.style;
    floating.expanded = group.expanded;
    floating.rect = rect;
    floating_.push_back(floating);
    return floating.id;
}

void DockTree::raise(const QString &floatingGroup) {
    const auto it = std::find_if(floating_.begin(), floating_.end(),
                                 [&](const DockFloatingGroup &group) {
                                     return group.id == floatingGroup;
                                 });
    if (it != floating_.end() && it + 1 != floating_.end()) {
        std::rotate(it, it + 1, floating_.end());
    }
}

bool DockTree::setRatio(const QString &split, double ratio, double total) {
    DockNode *const node = findNode(split);
    if (node == nullptr || node->kind != DockNode::Kind::Split) {
        return false;
    }
    node->ratio = std::clamp(ratio, 0.02, 0.98);
    const bool centerFirst = ContainsCenter(node->first.get());
    const bool centerSecond = ContainsCenter(node->second.get());
    if (centerFirst != centerSecond && total > 0) {
        node->size = (centerFirst ? 1.0 - node->ratio : node->ratio) * total;
    }
    return true;
}

bool DockTree::setCurrent(const QString &group, const QString &panel) {
    if (DockNode *tabs = findNode(group);
        tabs != nullptr && tabs->kind == DockNode::Kind::Tabs &&
        tabs->tabs.contains(panel)) {
        tabs->current = panel;
        return true;
    }
    for (DockFloatingGroup &floating : floating_) {
        if (floating.id == group && floating.tabs.contains(panel)) {
            floating.current = panel;
            return true;
        }
    }
    return false;
}

bool DockTree::moveTab(const QString &group, const QString &panel, int index) {
    QStringList *tabs = nullptr;
    if (DockNode *node = findNode(group); node != nullptr && node->kind == DockNode::Kind::Tabs) {
        tabs = &node->tabs;
    }
    for (DockFloatingGroup &floating : floating_) {
        if (floating.id == group) tabs = &floating.tabs;
    }
    if (tabs == nullptr) return false;
    const int from = static_cast<int>(tabs->indexOf(panel));
    const int to = std::clamp(index, 0, static_cast<int>(tabs->size()) - 1);
    if (from < 0 || from == to) return false;
    tabs->move(from, to);
    return true;
}

void DockTree::followArea(const QRectF &from, const QRectF &to, const QRectF &fromCenter,
                          const QRectF &toCenter) {
    if (from.isEmpty() || to.isEmpty()) {
        return;
    }
    // Along one axis: the start of a span of length size, kept from the
    // nearer edge, or centred when it sits in the middle third.
    const auto follow = [](qreal start, qreal size, qreal fromStart,
                           qreal fromLength, qreal toStart, qreal toLength) {
        const qreal centre = (start + size / 2 - fromStart) / fromLength;
        qreal moved = start - fromStart + toStart;
        if (centre > 2.0 / 3.0) {
            moved += toLength - fromLength;
        } else if (centre >= 1.0 / 3.0) {
            moved += (toLength - fromLength) / 2;
        }
        return moved;
    };
    // (without the race view's part, the whole area's)
    const bool centers = !fromCenter.isEmpty() && !toCenter.isEmpty();
    const QRectF reference = centers ? toCenter : to;
    for (DockFloatingGroup &floating : floating_) {
        if (floating.placedArea.isEmpty() || floating.placed.size() != floating.rect.size()) {
            floating.placed = floating.rect;
            floating.placedArea = from;
            floating.placedCenter = centers ? fromCenter : from;
        }
        const QRectF &placed = floating.placed;
        const QRectF &area = floating.placedCenter.isEmpty() ? floating.placedArea : floating.placedCenter;
        const qreal x = follow(placed.x(), placed.width(), area.x(), area.width(), reference.x(),
                               reference.width());
        const qreal y = follow(placed.y(), placed.height(), area.y(), area.height(), reference.y(),
                               reference.height());
        floating.rect.moveTo(std::clamp(x, to.x(), std::max(to.x(), to.right() - placed.width())),
                             std::clamp(y, to.y(), std::max(to.y(), to.bottom() - placed.height())));
    }
}

// The group's style and open sections, docked or floating.
static std::pair<QString *, QStringList *> StyleOf(DockNode *tabs, std::vector<DockFloatingGroup> &floating,
                                                   const QString &group) {
    if (tabs != nullptr && tabs->kind == DockNode::Kind::Tabs) return {&tabs->style, &tabs->expanded};
    for (DockFloatingGroup &entry : floating) {
        if (entry.id == group) return {&entry.style, &entry.expanded};
    }
    return {nullptr, nullptr};
}

bool DockTree::setStyle(const QString &group, const QString &style) {
    const std::optional<DockGroup> found = this->group(group);
    const auto [current, expanded] = StyleOf(findNode(group), floating_, group);
    if (!found || current == nullptr) return false;
    const QString value = style == QStringLiteral("side") || style == QStringLiteral("stacked") ? style : QString();
    if (*current == value) return false;
    *current = value;
    if (value == QStringLiteral("stacked") && expanded->isEmpty() && !found->current.isEmpty()) {
        expanded->append(found->current);
    }
    return true;
}

bool DockTree::setExpanded(const QString &group, const QString &panel, bool expanded) {
    const std::optional<DockGroup> found = this->group(group);
    const auto [style, open] = StyleOf(findNode(group), floating_, group);
    if (!found || open == nullptr || !found->tabs.contains(panel) || open->contains(panel) == expanded) return false;
    if (expanded) {
        open->append(panel);
    } else {
        open->removeAll(panel);
    }
    return true;
}

bool DockTree::collapseSections(const QString &group) {
    const auto [style, open] = StyleOf(findNode(group), floating_, group);
    if (open == nullptr || open->isEmpty()) return false;
    open->clear();
    return true;
}

bool DockTree::setCollapsed(const QString &floatingGroup, bool collapsed) {
    for (DockFloatingGroup &floating : floating_) {
        if (floating.id == floatingGroup) {
            floating.collapsed = collapsed;
            return true;
        }
    }
    return false;
}

bool DockTree::setFloatingRect(const QString &floatingGroup,
                               const QRectF &rect) {
    for (DockFloatingGroup &floating : floating_) {
        if (floating.id == floatingGroup) {
            floating.rect = rect;
            floating.placedArea = QRectF();
            floating.placedCenter = QRectF();
            return true;
        }
    }
    return false;
}

std::optional<DockPlace> DockTree::placeOf(const QString &group) const {
    DockNode *const node = findNode(group);
    if (node == nullptr || node->kind != DockNode::Kind::Tabs) {
        return std::nullopt;
    }
    DockNode *const parent = findParent(node);
    if (parent == nullptr) {
        return std::nullopt;
    }
    const bool first = parent->first.get() == node;
    const DockNode *const sibling =
            first ? parent->second.get() : parent->first.get();
    DockPlace place;
    place.target = sibling->id;
    place.side = parent->row
                         ? (first ? QStringLiteral("left")
                                  : QStringLiteral("right"))
                         : (first ? QStringLiteral("top")
                                  : QStringLiteral("bottom"));
    place.share = first ? parent->ratio : 1.0 - parent->ratio;
    place.size = parent->size;
    return place;
}

bool DockTree::isClosed(const QString &panel) const {
    return closed_.contains(panel);
}

void DockTree::setClosed(const QString &panel, bool closed) {
    closed_.removeAll(panel);
    if (closed) {
        closed_.append(panel);
    }
}

DockGeometry DockTree::compute(const QRectF &area, double gap,
                               const QSizeF &centerMinimum,
                               const PanelState &state) const {
    DockGeometry out;
    out.center = area;
    const Live live{state};

    std::function<void(const DockNode *, const QRectF &)> place =
            [&](const DockNode *node, const QRectF &rect) {
        if (!live(node)) {
            return;
        }
        if (node->kind == DockNode::Kind::Center) {
            out.center = rect;
            return;
        }
        if (node->kind == DockNode::Kind::Tabs) {
            DockGeometry::Group group;
            group.id = node->id;
            group.rect = rect;
            group.tabs = ShownTabs(node->tabs, state);
            group.current = group.tabs.contains(node->current)
                                    ? node->current
                                    : group.tabs.value(0);
            group.style = node->style;
            for (const QString &panel : node->expanded) {
                if (group.tabs.contains(panel)) group.expanded.append(panel);
            }
            out.groups.push_back(group);
            return;
        }
        const bool firstLive = live(node->first.get());
        const bool secondLive = live(node->second.get());
        if (!firstLive || !secondLive) {
            place(firstLive ? node->first.get() : node->second.get(), rect);
            return;
        }
        const double total =
                std::max(0.0, (node->row ? rect.width() : rect.height()) - gap);
        const QSizeF minimumFirst =
                MinimumOf(node->first.get(), live, gap, centerMinimum);
        const QSizeF minimumSecond =
                MinimumOf(node->second.get(), live, gap, centerMinimum);
        const double minFirst =
                node->row ? minimumFirst.width() : minimumFirst.height();
        const double minSecond =
                node->row ? minimumSecond.width() : minimumSecond.height();
        double sizeFirst = total * node->ratio;
        const bool centerFirst = ContainsCenter(node->first.get());
        const bool centerSecond = ContainsCenter(node->second.get());
        if (centerFirst != centerSecond && node->size > 0) {
            sizeFirst = centerFirst ? total - node->size : node->size;
        }
        if (minFirst + minSecond >= total) {
            sizeFirst = total * minFirst / std::max(1.0, minFirst + minSecond);
        } else {
            sizeFirst = std::clamp(sizeFirst, minFirst, total - minSecond);
        }
        sizeFirst = std::round(sizeFirst);
        const double sizeSecond = total - sizeFirst;
        DockGeometry::Splitter splitter;
        splitter.id = node->id;
        splitter.row = node->row;
        splitter.total = total;
        splitter.minimumFirst = minFirst;
        splitter.minimumSecond = minSecond;
        if (node->row) {
            place(node->first.get(),
                  QRectF(rect.x(), rect.y(), sizeFirst, rect.height()));
            place(node->second.get(),
                  QRectF(rect.x() + sizeFirst + gap, rect.y(), sizeSecond,
                         rect.height()));
            splitter.rect = QRectF(rect.x() + sizeFirst, rect.y(), gap,
                                   rect.height());
            splitter.start = rect.x();
        } else {
            place(node->first.get(),
                  QRectF(rect.x(), rect.y(), rect.width(), sizeFirst));
            place(node->second.get(),
                  QRectF(rect.x(), rect.y() + sizeFirst + gap, rect.width(),
                         sizeSecond));
            splitter.rect = QRectF(rect.x(), rect.y() + sizeFirst,
                                   rect.width(), gap);
            splitter.start = rect.y();
        }
        out.splitters.push_back(splitter);
    };
    place(root_.get(), area);

    for (const DockFloatingGroup &floating : floating_) {
        const QStringList tabs = ShownTabs(floating.tabs, state);
        if (tabs.isEmpty()) {
            continue;
        }
        // A floating group grows when its content needs more room.
        QSizeF minimum;
        for (const QString &panel : tabs) {
            minimum = minimum.expandedTo(state(panel).minimum);
        }
        QRectF rect = floating.rect;
        rect.setWidth(std::max(rect.width(), minimum.width()));
        rect.setHeight(std::max(rect.height(), minimum.height()));
        DockGeometry::Group group;
        group.id = floating.id;
        group.rect = ClampDockRect(rect, area);
        group.tabs = tabs;
        group.current = tabs.contains(floating.current) ? floating.current
                                                        : tabs.first();
        group.floating = true;
        group.collapsed = floating.collapsed;
        group.style = floating.style;
        for (const QString &panel : floating.expanded) {
            if (tabs.contains(panel)) group.expanded.append(panel);
        }
        out.groups.push_back(group);
    }
    return out;
}

void DockTree::reconcile(const QStringList &known, const DockTree &fallback) {
    // Bruteforce became Base, Target, Passes and Search (tabs where it was)
    // with Results under them.
    const QString bruteforce = groupOf(QStringLiteral("bruteforce"));
    if (!bruteforce.isEmpty() && groupOf(QStringLiteral("base")).isEmpty() &&
        known.contains(QStringLiteral("base"))) {
        const QStringList pages{QStringLiteral("base"), QStringLiteral("target"),
                                QStringLiteral("passes"), QStringLiteral("search")};
        if (dock(DockGroup{{}, pages, pages.first()}, bruteforce, QStringLiteral("center"), 0.0)) {
            dock(DockGroup{{}, {QStringLiteral("results")}, QStringLiteral("results")}, bruteforce,
                 QStringLiteral("bottom"), 0.42);
        }
    }
    // A repeated panel keeps its last place.
    QStringList seen;
    for (const QString &panel : panels()) {
        if (known.contains(panel) && !seen.contains(panel)) {
            seen.append(panel);
            continue;
        }
        removePanel(panel);
    }
    QStringList closed;
    for (const QString &panel : closed_) {
        if (known.contains(panel)) {
            closed.append(panel);
        }
    }
    closed_ = closed;
    for (const QString &panel : known) {
        if (!groupOf(panel).isEmpty()) {
            continue;
        }
        const QString fallbackGroup = fallback.groupOf(panel);
        // A new panel joins one it shares its default group with.
        QString sibling;
        if (const std::optional<DockGroup> defaults = fallback.group(fallbackGroup)) {
            for (const QString &other : defaults->tabs) {
                if (other != panel && !groupOf(other).isEmpty()) {
                    sibling = groupOf(other);
                    break;
                }
            }
        }
        if (!sibling.isEmpty() &&
            dock(DockGroup{{}, {panel}, panel}, sibling, QStringLiteral("center"), 0.0)) {
            if (fallback.isClosed(panel)) setClosed(panel, true);
            continue;
        }
        if (const DockFloatingGroup *floating =
                    fallback.floatingGroup(fallbackGroup)) {
            addFloating(DockGroup{{}, {panel}, panel}, floating->rect);
        } else {
            dock(DockGroup{{}, {panel}, panel}, {}, QStringLiteral("right"),
                 0.2);
        }
        if (fallback.isClosed(panel)) {
            setClosed(panel, true);
        }
    }
}

// ---- geometry helpers ---------------------------------------------------

QRectF ClampDockRect(const QRectF &rect, const QRectF &area) {
    const double width = std::min(rect.width(), area.width());
    const double height = std::min(rect.height(), area.height());
    return {std::clamp(rect.x(), area.x(), area.right() - width),
            std::clamp(rect.y(), area.y(), area.bottom() - height), width,
            height};
}

QRectF SnapDockMove(const QRectF &rect, const std::vector<QRectF> &others,
                    const QRectF &area, double gap, double reach) {
    std::optional<double> x;
    std::optional<double> y;
    Nearest(rect.x(), area.x(), reach, x);
    Nearest(rect.x(), area.right() - rect.width(), reach, x);
    Nearest(rect.y(), area.y(), reach, y);
    Nearest(rect.y(), area.bottom() - rect.height(), reach, y);
    for (const QRectF &other : others) {
        const bool overlapY = rect.top() < other.bottom() + reach &&
                              rect.bottom() > other.top() - reach;
        const bool overlapX = rect.left() < other.right() + reach &&
                              rect.right() > other.left() - reach;
        if (overlapY) {
            Nearest(rect.x(), other.right() + gap, reach, x);
            Nearest(rect.x(), other.left() - rect.width() - gap, reach, x);
            Nearest(rect.x(), other.left(), reach, x);
            Nearest(rect.x(), other.right() - rect.width(), reach, x);
        }
        if (overlapX) {
            Nearest(rect.y(), other.bottom() + gap, reach, y);
            Nearest(rect.y(), other.top() - rect.height() - gap, reach, y);
            Nearest(rect.y(), other.top(), reach, y);
            Nearest(rect.y(), other.bottom() - rect.height(), reach, y);
        }
    }
    return ClampDockRect(QRectF(x.value_or(rect.x()), y.value_or(rect.y()),
                                rect.width(), rect.height()),
                         area);
}

QRectF SnapDockResize(const QRectF &rect, Qt::Edges edges,
                      const std::vector<QRectF> &others, const QRectF &area,
                      double gap, double reach) {
    std::optional<double> left;
    std::optional<double> right;
    std::optional<double> top;
    std::optional<double> bottom;
    Nearest(rect.left(), area.left(), reach, left);
    Nearest(rect.right(), area.right(), reach, right);
    Nearest(rect.top(), area.top(), reach, top);
    Nearest(rect.bottom(), area.bottom(), reach, bottom);
    for (const QRectF &other : others) {
        if (rect.top() < other.bottom() && rect.bottom() > other.top()) {
            Nearest(rect.left(), other.right() + gap, reach, left);
            Nearest(rect.left(), other.left(), reach, left);
            Nearest(rect.right(), other.left() - gap, reach, right);
            Nearest(rect.right(), other.right(), reach, right);
        }
        if (rect.left() < other.right() && rect.right() > other.left()) {
            Nearest(rect.top(), other.bottom() + gap, reach, top);
            Nearest(rect.top(), other.top(), reach, top);
            Nearest(rect.bottom(), other.top() - gap, reach, bottom);
            Nearest(rect.bottom(), other.bottom(), reach, bottom);
        }
    }
    QRectF snapped = rect;
    if (edges.testFlag(Qt::LeftEdge)) {
        snapped.setLeft(std::max(area.left(), left.value_or(rect.left())));
    }
    if (edges.testFlag(Qt::RightEdge)) {
        snapped.setRight(std::min(area.right(), right.value_or(rect.right())));
    }
    if (edges.testFlag(Qt::TopEdge)) {
        snapped.setTop(std::max(area.top(), top.value_or(rect.top())));
    }
    if (edges.testFlag(Qt::BottomEdge)) {
        snapped.setBottom(
                std::min(area.bottom(), bottom.value_or(rect.bottom())));
    }
    return snapped;
}

// ---- DockLayoutModel ----------------------------------------------------

DockLayoutModel::DockLayoutModel(QObject *parent) : QObject(parent) {}

QRectF DockLayoutModel::area() const { return area_; }

void DockLayoutModel::setArea(const QRectF &value) {
    if (area_ == value) {
        return;
    }
    tree_.followArea(area_, value, geometry_.center, centerOf(tree_, value));
    area_ = value;
    emit areaChanged();
    recompute();
}

qreal DockLayoutModel::gap() const { return gap_; }

void DockLayoutModel::setGap(qreal value) {
    if (qFuzzyCompare(gap_, value)) {
        return;
    }
    gap_ = value;
    emit gapChanged();
    recompute();
}

qreal DockLayoutModel::headerHeight() const { return headerHeight_; }

void DockLayoutModel::setHeaderHeight(qreal value) {
    if (qFuzzyCompare(headerHeight_, value)) {
        return;
    }
    headerHeight_ = value;
    emit headerHeightChanged();
    recompute();
}

bool DockLayoutModel::hideAll() const { return hideAll_; }

void DockLayoutModel::setHideAll(bool value) {
    if (hideAll_ == value) {
        return;
    }
    hideAll_ = value;
    emit hideAllChanged();
    recompute();
}

QString DockLayoutModel::state() const {
    QJsonObject json = tree_.toJson();
    QJsonObject places;
    for (auto it = places_.cbegin(); it != places_.cend(); ++it) {
        places.insert(it.key(),
                      QJsonObject{{QStringLiteral("target"), it->target},
                                  {QStringLiteral("side"), it->side},
                                  {QStringLiteral("share"), it->share},
                                  {QStringLiteral("size"), it->size}});
    }
    json.insert(QStringLiteral("places"), places);
    // The area the floating panels were placed in, so a restore into a
    // different one moves them as a resize would.
    json.insert(QStringLiteral("area"),
                QJsonArray{area_.x(), area_.y(), area_.width(),
                           area_.height()});
    return QString::fromUtf8(
            QJsonDocument(json).toJson(QJsonDocument::Compact));
}

void DockLayoutModel::restoreFromJson(const QString &json) {
    const QJsonObject object =
            QJsonDocument::fromJson(json.toUtf8()).object();
    const QJsonObject defaultObject = QJsonDocument::fromJson(defaultState_.toUtf8()).object();
    const std::optional<DockTree> fallback = DockTree::FromJson(defaultObject);
    std::optional<DockTree> tree = DockTree::FromJson(object);
    const bool own = tree.has_value();
    if (!tree) {
        tree = fallback.value_or(DockTree());
    }
    tree->reconcile(order_, fallback.value_or(DockTree()));
    // (the area its floating panels were placed in: the saved layout's, or the one the default was made for)
    const QJsonArray saved = (own ? object : defaultObject).value(QStringLiteral("area")).toArray();
    if (saved.size() == 4) {
        const QRectF savedArea(saved.at(0).toDouble(), saved.at(1).toDouble(),
                               saved.at(2).toDouble(), saved.at(3).toDouble());
        if (area_.isEmpty()) {
            // Placed once the area is known.
            area_ = savedArea;
        } else {
            tree->followArea(savedArea, area_, centerOf(*tree, savedArea), centerOf(*tree, area_));
        }
    }
    // no layout of its own (a first start): the default, made again for the window's size while it settles (a
    // first start's window is maximized just after), until the user arranges something
    followsDefault_ = !own;
    if (followsDefault_ && shown_) settling_.start();
    tree_ = std::move(*tree);
    places_.clear();
    const QJsonObject places = object.value(QStringLiteral("places")).toObject();
    for (auto it = places.constBegin(); it != places.constEnd(); ++it) {
        const QJsonObject place = it.value().toObject();
        places_.insert(it.key(),
                       DockPlace{place.value(QStringLiteral("target")).toString(),
                                 place.value(QStringLiteral("side")).toString(),
                                 place.value(QStringLiteral("share")).toDouble(0.25),
                                 place.value(QStringLiteral("size")).toDouble(0)});
    }
}

void DockLayoutModel::setState(const QString &value) {
    if (drag_) {
        return;
    }
    restoreFromJson(value);
    changed();
}

QString DockLayoutModel::defaultState() const { return defaultState_; }

void DockLayoutModel::setShown(bool shown) {
    if (shown_ == shown) return;
    shown_ = shown;
    if (shown_ && !settling_.isValid()) settling_.start();   // (the window's size settles from its first showing)
    emit shownChanged();
}

void DockLayoutModel::setDefaultState(const QString &value) {
    if (defaultState_ == value) {
        return;
    }
    defaultState_ = value;
    emit defaultStateChanged();
    // The default made for the area as it is now (a first start's window maximized after the layout was made:
    // panels made for the larger one overlapped)
    if (followsDefault_ && !drag_ && settling_.isValid() && settling_.elapsed() < 2000) {
        restoreFromJson(QString());
        changed();
    }
}

void DockLayoutModel::resetLayout() {
    if (drag_) {
        return;
    }
    restoreFromJson(QString());   // (the default, which then follows the area)
    changed();
}

QVariantList DockLayoutModel::groups() const {
    QVariantList list;
    int order = 0;
    for (const DockGeometry::Group &group : geometry_.groups) {
        QRectF rect = group.rect;
        if (group.collapsed) {
            rect.setHeight(std::min(rect.height(), headerHeight_));
        }
        list.append(QVariantMap{{QStringLiteral("id"), group.id},
                                {QStringLiteral("x"), rect.x()},
                                {QStringLiteral("y"), rect.y()},
                                {QStringLiteral("width"), rect.width()},
                                {QStringLiteral("height"), rect.height()},
                                {QStringLiteral("tabs"), group.tabs},
                                {QStringLiteral("current"), group.current},
                                {QStringLiteral("floating"), group.floating},
                                {QStringLiteral("collapsed"), group.collapsed},
                                {QStringLiteral("style"), group.style.isEmpty() ? QStringLiteral("tabs") : group.style},
                                {QStringLiteral("expanded"), group.expanded},
                                {QStringLiteral("order"), order++}});
    }
    return list;
}

QVariantList DockLayoutModel::splitters() const {
    QVariantList list;
    for (const DockGeometry::Splitter &splitter : geometry_.splitters) {
        list.append(QVariantMap{
                {QStringLiteral("id"), splitter.id},
                {QStringLiteral("row"), splitter.row},
                {QStringLiteral("x"), splitter.rect.x()},
                {QStringLiteral("y"), splitter.rect.y()},
                {QStringLiteral("width"), splitter.rect.width()},
                {QStringLiteral("height"), splitter.rect.height()},
                {QStringLiteral("start"), splitter.start},
                {QStringLiteral("total"), splitter.total},
                {QStringLiteral("minimumFirst"), splitter.minimumFirst},
                {QStringLiteral("minimumSecond"), splitter.minimumSecond}});
    }
    return list;
}

QRectF DockLayoutModel::center() const { return geometry_.center; }

QRectF DockLayoutModel::freeCenter() const {
    // center minus every floating panel: each covered piece leaves up to four
    // full-width or full-height pieces around the panel; the biggest one wins
    std::vector<QRectF> free{geometry_.center};
    for (const DockGeometry::Group &group : geometry_.groups) {
        if (!group.floating) continue;
        QRectF panel = group.rect;
        if (group.collapsed) panel.setHeight(std::min(panel.height(), headerHeight_));
        std::vector<QRectF> pieces;
        for (const QRectF &piece : free) {
            if (!piece.intersects(panel)) {
                pieces.push_back(piece);
                continue;
            }
            if (panel.left() > piece.left())
                pieces.emplace_back(piece.left(), piece.top(), panel.left() - piece.left(), piece.height());
            if (panel.right() < piece.right())
                pieces.emplace_back(panel.right(), piece.top(), piece.right() - panel.right(), piece.height());
            if (panel.top() > piece.top())
                pieces.emplace_back(piece.left(), piece.top(), piece.width(), panel.top() - piece.top());
            if (panel.bottom() < piece.bottom())
                pieces.emplace_back(piece.left(), panel.bottom(), piece.width(), piece.bottom() - panel.bottom());
        }
        free.swap(pieces);
    }
    QRectF best;
    for (const QRectF &piece : free)
        if (piece.width() * piece.height() > best.width() * best.height()) best = piece;
    return best;
}

bool DockLayoutModel::dragging() const { return drag_.has_value(); }

QString DockLayoutModel::dragGroup() const {
    return drag_ ? drag_->id : QString();
}

QRectF DockLayoutModel::previewRect() const { return previewRect_; }

int DockLayoutModel::revision() const { return revision_; }

void DockLayoutModel::setPanel(const QString &panel, bool available,
                               qreal minimumWidth, qreal minimumHeight) {
    Panel &entry = panels_[panel];
    const bool known = order_.contains(panel);
    if (known && entry.available == available &&
        entry.minimum == QSizeF(minimumWidth, minimumHeight)) {
        return;
    }
    entry.available = available;
    entry.minimum = QSizeF(minimumWidth, minimumHeight);
    if (!known) {
        order_.append(panel);
        if (tree_.groupOf(panel).isEmpty() &&
            !(drag_ && drag_->tabs.contains(panel))) {
            const std::optional<DockTree> fallback = DockTree::FromJson(
                    QJsonDocument::fromJson(defaultState_.toUtf8()).object());
            QStringList known = tree_.panels();
            known.append(panel);
            tree_.reconcile(known, fallback.value_or(DockTree()));
            changed();
            return;
        }
    }
    recompute();
}

bool DockLayoutModel::isOpen(const QString &panel) const {
    return !tree_.isClosed(panel);
}

void DockLayoutModel::setOpen(const QString &panel, bool open) {
    followsDefault_ = false;   // (the user arranged it)
    if (isOpen(panel) == open) {
        return;
    }
    tree_.setClosed(panel, !open);
    if (open) {
        // Reopened panels come to the front of their group.
        const QString group = tree_.groupOf(panel);
        tree_.setCurrent(group, panel);
        tree_.raise(group);
    }
    changed();
}

bool DockLayoutModel::isShown(const QString &panel) const {
    return panelState(panel).shown;
}

QString DockLayoutModel::groupOf(const QString &panel) const {
    if (drag_ && drag_->tabs.contains(panel)) {
        return drag_->id;
    }
    return tree_.groupOf(panel);
}

bool DockLayoutModel::isFloating(const QString &group) const {
    return tree_.isFloating(group);
}

bool DockLayoutModel::isCollapsed(const QString &group) const {
    for (const QVariant &each : groups()) {
        const QVariantMap entry = each.toMap();
        if (entry.value(QStringLiteral("id")).toString() == group)
            return entry.value(QStringLiteral("collapsed")).toBool();
    }
    return false;
}

bool DockLayoutModel::headerShown(const QString &panel) const {
    return !hiddenHeaders_.contains(panel);
}

void DockLayoutModel::setHeaderShown(const QString &panel, bool shown) {
    followsDefault_ = false;   // (the user arranged it)
    if (headerShown(panel) == shown) return;
    if (shown) hiddenHeaders_.removeAll(panel);
    else hiddenHeaders_.push_back(panel);
    // a list (QSettings would read a one-item list back as a plain string)
    if (!headersKey_.isEmpty()) AppSettings::Instance().setValue(headersKey_, hiddenHeaders_.join(QLatin1Char(',')));
    emit headersChanged();
}

void DockLayoutModel::setHeadersKey(const QString &key) {
    if (headersKey_ == key) return;
    headersKey_ = key;
    if (!key.isEmpty()) {
        const QString saved = AppSettings::Instance().value(key, QString()).toString();
        hiddenHeaders_ = saved.split(QLatin1Char(','), Qt::SkipEmptyParts);
    }
    emit headersChanged();
}

DockPanelState DockLayoutModel::panelState(const QString &panel) const {
    const auto it = panels_.constFind(panel);
    DockPanelState state;
    state.shown = !hideAll_ && !tree_.isClosed(panel) &&
                  (it == panels_.cend() || it->available);
    state.minimum = it == panels_.cend() ? QSizeF(200, 120) : it->minimum;
    return state;
}

QRectF DockLayoutModel::centerOf(const DockTree &tree, const QRectF &area) const {
    if (area.isEmpty()) return {};
    return tree.compute(area, gap_, QSizeF(0, 0), [this](const QString &panel) { return panelState(panel); })
            .center;
}

void DockLayoutModel::recompute() {
    const auto state = [this](const QString &panel) {
        return panelState(panel);
    };
    // The race view fills the window behind the panels; the free area
    // between them may close entirely.
    const QSizeF centerMinimum(0, 0);
    previewRect_ = QRectF();
    // While a drop is previewed only the ghost shows the result; the other
    // panels stay put so the drop targets do not move under the pointer.
    if (drag_ && !previewSide_.isEmpty() &&
        previewSide_ != QStringLiteral("center")) {
        DockTree preview = tree_;
        if (preview.dock(*drag_, previewTarget_, previewSide_,
                         shareFor(previewSide_), sizeFor(previewSide_))) {
            const DockGeometry landedGeometry =
                    preview.compute(area_, gap_, centerMinimum, state);
            const QString landed = preview.groupOf(drag_->tabs.first());
            for (const DockGeometry::Group &group : landedGeometry.groups) {
                if (group.id == landed) {
                    previewRect_ = group.rect;
                }
            }
        }
    }
    geometry_ = tree_.compute(area_, gap_, centerMinimum, state);
    if (drag_ && previewSide_ == QStringLiteral("center")) {
        for (const DockGeometry::Group &group : geometry_.groups) {
            if (group.id == previewTarget_) {
                previewRect_ = group.rect;
            }
        }
    }
    if (drag_) {
        geometry_.splitters.clear();
    }
    emit geometryChanged();
}

void DockLayoutModel::changed() {
    ++revision_;
    recompute();
    emit stateChanged();
}

std::vector<QRectF> DockLayoutModel::otherRects(const QString &group) const {
    std::vector<QRectF> rects;
    for (const DockGeometry::Group &other : geometry_.groups) {
        if (other.id != group) {
            QRectF rect = other.rect;
            if (other.collapsed) {
                rect.setHeight(std::min(rect.height(), headerHeight_));
            }
            rects.push_back(rect);
        }
    }
    return rects;
}

// The rectangle of the hovered drop target.
QRectF DockLayoutModel::targetRect() const {
    if (previewTarget_.isEmpty()) {
        return area_;
    }
    const DockGeometry current = tree_.compute(
            area_, gap_, QSizeF(160, 120),
            [this](const QString &panel) { return panelState(panel); });
    if (previewTarget_ == kCenterId) {
        return current.center;
    }
    for (const DockGeometry::Group &group : current.groups) {
        if (group.id == previewTarget_) {
            return group.rect;
        }
    }
    return area_;
}

// How much of the target a dropped group takes: about its own size, never
// more than half.
double DockLayoutModel::shareFor(const QString &side) const {
    const bool horizontal = side == QStringLiteral("left") ||
                            side == QStringLiteral("right");
    const QRectF target = targetRect();
    const double size = horizontal ? dragSize_.width() : dragSize_.height();
    const double available = horizontal ? target.width() : target.height();
    if (available <= 0) {
        return 0.25;
    }
    return std::clamp(size / available, 0.15, 0.5);
}

double DockLayoutModel::sizeFor(const QString &side) const {
    const bool horizontal = side == QStringLiteral("left") ||
                            side == QStringLiteral("right");
    const QRectF target = targetRect();
    return shareFor(side) * (horizontal ? target.width() : target.height());
}

void DockLayoutModel::setCurrent(const QString &group, const QString &panel) {
    followsDefault_ = false;   // (the user arranged it)
    const std::optional<DockGroup> current = tree_.group(group);
    if (!current || current->current == panel) {
        return;
    }
    if (tree_.setCurrent(group, panel)) {
        changed();
    }
}

void DockLayoutModel::moveTab(const QString &group, const QString &panel, int index) {
    followsDefault_ = false;   // (the user arranged it)
    if (tree_.moveTab(group, panel, index)) {
        changed();
    }
}

void DockLayoutModel::setRatio(const QString &split, qreal ratio) {
    followsDefault_ = false;   // (the user arranged it)
    double total = 0;
    for (const DockGeometry::Splitter &splitter : geometry_.splitters) {
        if (splitter.id == split) {
            total = splitter.total;
        }
    }
    if (tree_.setRatio(split, ratio, total)) {
        changed();
    }
}

void DockLayoutModel::raise(const QString &group) {
    if (!tree_.isFloating(group)) {
        return;
    }
    const DockGeometry::Group *last =
            geometry_.groups.empty() ? nullptr : &geometry_.groups.back();
    if (last != nullptr && last->id == group) {
        return;
    }
    tree_.raise(group);
    changed();
}

void DockLayoutModel::setCollapsed(const QString &group, bool collapsed) {
    followsDefault_ = false;   // (the user arranged it)
    if (tree_.setCollapsed(group, collapsed)) {
        changed();
    }
}

void DockLayoutModel::setGroupStyle(const QString &group, const QString &style) {
    followsDefault_ = false;   // (the user arranged it)
    if (tree_.setStyle(group, style)) {
        changed();
    }
}

void DockLayoutModel::setSectionExpanded(const QString &group, const QString &panel, bool expanded) {
    followsDefault_ = false;   // (the user arranged it)
    if (tree_.setExpanded(group, panel, expanded)) {
        changed();
    }
}

void DockLayoutModel::collapseSections(const QString &group) {
    followsDefault_ = false;   // (the user arranged it)
    if (tree_.collapseSections(group)) {
        changed();
    }
}

void DockLayoutModel::movePanelTo(const QString &panel, const QString &group) {
    followsDefault_ = false;   // (the user arranged it)
    const QString from = tree_.groupOf(panel);
    if (drag_ || from.isEmpty() || from == group || !tree_.group(group)) {
        return;
    }
    rememberPlace(from, panel);
    tree_.removePanel(panel);
    tree_.dock(DockGroup{{}, {panel}, panel}, group, QStringLiteral("center"), 0.0);
    changed();
}

void DockLayoutModel::splitPanel(const QString &panel) {
    followsDefault_ = false;   // (the user arranged it)
    const QString from = tree_.groupOf(panel);
    const std::optional<DockGroup> source = tree_.group(from);
    if (drag_ || !source || source->tabs.size() < 2) {
        return;
    }
    rememberPlace(from, panel);
    const DockFloatingGroup *const floating = tree_.floatingGroup(from);
    const QRectF floatingRect = floating != nullptr ? floating->rect.translated(28, 28) : QRectF();
    tree_.removePanel(panel);
    const DockGroup alone{tree_.reserveId(), {panel}, panel};
    if (floating != nullptr) {
        tree_.addFloating(alone, ClampDockRect(floatingRect, area_));
    } else {
        // under the group it was in, sharing its height
        tree_.dock(alone, from, QStringLiteral("bottom"), 0.5);
    }
    changed();
}

QVariantMap DockLayoutModel::sections(const QString &group, qreal height) const {
    QVariantMap result;
    for (const DockGeometry::Group &entry : geometry_.groups) {
        if (entry.id != group) {
            continue;
        }
        // the open sections share what the headers leave
        const qsizetype count = entry.tabs.size();
        const qsizetype open = entry.expanded.size();
        const qreal headers = static_cast<qreal>(count) * kSectionHeight +
                              static_cast<qreal>(std::max<qsizetype>(0, count - 1)) * kSectionGap;
        const qreal share = open > 0 ? std::max<qreal>(0.0, height - headers - static_cast<qreal>(open) * kSectionGap) /
                                               static_cast<qreal>(open)
                                     : 0.0;
        qreal y = 0.0;
        for (const QString &panel : entry.tabs) {
            const bool expanded = entry.expanded.contains(panel);
            result.insert(panel, QVariantMap{{QStringLiteral("headerY"), y},
                                             {QStringLiteral("contentY"), y + kSectionHeight + kSectionGap},
                                             {QStringLiteral("contentHeight"), expanded ? share : 0.0},
                                             {QStringLiteral("expanded"), expanded}});
            y += kSectionHeight + kSectionGap + (expanded ? share + kSectionGap : 0.0);
        }
    }
    return result;
}

QRectF DockLayoutModel::moveFloating(const QString &group,
                                     const QRectF &rect) {
    followsDefault_ = false;   // (the user arranged it)
    const QRectF snapped =
            SnapDockMove(rect, otherRects(group), area_, gap_, 10);
    if (tree_.setFloatingRect(group, snapped)) {
        changed();
    }
    return snapped;
}

QRectF DockLayoutModel::resizeFloating(const QString &group,
                                       const QRectF &rect, int edges) {
    followsDefault_ = false;   // (the user arranged it)
    const DockFloatingGroup *floating = tree_.floatingGroup(group);
    if (floating == nullptr) {
        return rect;
    }
    // Just enough to keep the header in reach.
    QSizeF minimum(48, headerHeight_);
    for (const QString &panel : floating->tabs) {
        minimum = minimum.expandedTo(panelState(panel).minimum);
    }
    const Qt::Edges dragged(edges);
    QRectF snapped = SnapDockResize(rect, dragged, otherRects(group), area_,
                                    gap_, 10);
    // Grow back to the minimum from the edge being dragged.
    if (snapped.width() < minimum.width()) {
        if (dragged.testFlag(Qt::LeftEdge)) {
            snapped.setLeft(snapped.right() - minimum.width());
        } else {
            snapped.setWidth(minimum.width());
        }
    }
    if (snapped.height() < minimum.height()) {
        if (dragged.testFlag(Qt::TopEdge)) {
            snapped.setTop(snapped.bottom() - minimum.height());
        } else {
            snapped.setHeight(minimum.height());
        }
    }
    snapped = ClampDockRect(snapped, area_);
    tree_.setFloatingRect(group, snapped);
    changed();
    return snapped;
}

QRectF DockLayoutModel::placeFloating(const QString &group,
                                      const QRectF &rect) {
    followsDefault_ = false;   // (the user arranged it)
    if (tree_.floatingGroup(group) == nullptr) {
        return rect;
    }
    const QRectF placed = ClampDockRect(rect, area_);
    tree_.setFloatingRect(group, placed);
    changed();
    return placed;
}

void DockLayoutModel::rememberPlace(const QString &group,
                                    const QString &panel) {
    const std::optional<DockGroup> current = tree_.group(group);
    if (!current || tree_.isFloating(group)) {
        return;
    }
    if (!panel.isEmpty() && current->tabs.size() > 1) {
        places_.insert(panel, DockPlace{group, QStringLiteral("center"), 0});
        return;
    }
    if (const std::optional<DockPlace> place = tree_.placeOf(group)) {
        for (const QString &tab : current->tabs) {
            places_.insert(tab, *place);
        }
    }
}

void DockLayoutModel::toggleFloating(const QString &group) {
    followsDefault_ = false;   // (the user arranged it)
    if (drag_) {
        return;
    }
    if (!tree_.isFloating(group)) {
        QRectF rect;
        for (const DockGeometry::Group &candidate : geometry_.groups) {
            if (candidate.id == group) {
                rect = candidate.rect;
            }
        }
        rememberPlace(group, {});
        const std::optional<DockGroup> taken = tree_.removeGroup(group);
        if (!taken) {
            return;
        }
        // Pop out a little so it is clear the panel now floats.
        rect = QRectF(rect.x() + 28, rect.y() + 28,
                      std::min(rect.width(), area_.width() * 0.5),
                      std::min(rect.height(), area_.height() * 0.7));
        tree_.addFloating(*taken, ClampDockRect(rect, area_));
        changed();
        return;
    }
    const std::optional<DockGroup> taken = tree_.removeGroup(group);
    if (!taken) {
        return;
    }
    const DockPlace place = places_.value(
            taken->current,
            DockPlace{{}, QStringLiteral("right"), 0.25});
    const bool targetExists =
            place.target.isEmpty() || tree_.node(place.target) != nullptr ||
            (place.side == QStringLiteral("center") &&
             tree_.isFloating(place.target));
    if (!targetExists ||
        !tree_.dock(*taken, place.target, place.side, place.share,
                    place.size)) {
        tree_.dock(*taken, {}, QStringLiteral("right"), 0.25);
    }
    changed();
}

void DockLayoutModel::dockFloating() {
    for (const QString &group : tree_.floatingGroups()) {
        toggleFloating(group);
    }
}

QString DockLayoutModel::beginDrag(const QString &group, const QString &panel,
                                   const QRectF &rect) {
    if (drag_) {
        return drag_->id;
    }
    const std::optional<DockGroup> current = tree_.group(group);
    if (!current) {
        return {};
    }
    if (!panel.isEmpty() && current->tabs.size() > 1 &&
        current->tabs.contains(panel)) {
        rememberPlace(group, panel);
        tree_.removePanel(panel);
        // A fresh id: the group it came from keeps its own.
        drag_ = DockGroup{tree_.reserveId(), {panel}, panel};
    } else {
        rememberPlace(group, {});
        drag_ = tree_.removeGroup(group);
    }
    dragSize_ = rect.size();
    previewTarget_.clear();
    previewSide_.clear();
    emit draggingChanged();
    recompute();
    return drag_ ? drag_->id : QString();
}

void DockLayoutModel::previewDrop(const QString &target,
                                  const QString &side) {
    if (!drag_ || (target == previewTarget_ && side == previewSide_)) {
        return;
    }
    previewTarget_ = side.isEmpty() ? QString() : target;
    previewSide_ = side;
    recompute();
}

QString DockLayoutModel::endDrag(const QRectF &floatingRect) {
    followsDefault_ = false;   // (the user arranged it)
    if (!drag_) {
        return {};
    }
    const DockGroup group = *drag_;
    bool docked = false;
    if (!previewSide_.isEmpty()) {
        docked = tree_.dock(group, previewTarget_, previewSide_,
                            shareFor(previewSide_), sizeFor(previewSide_));
    }
    if (!docked) {
        tree_.addFloating(group, ClampDockRect(floatingRect, area_));
    }
    drag_.reset();
    previewTarget_.clear();
    previewSide_.clear();
    dropTargets_.clear();
    hoverTarget_ = QStringLiteral("-");
    hitKey_.clear();
    emit dropTargetsChanged();
    emit draggingChanged();
    changed();
    return tree_.groupOf(group.tabs.first());
}

QVariantMap DockLayoutModel::dragGrip(const QRectF &frame, bool floating, bool singleTab,
                                      const QPointF &press) const {
    const qreal width = floating && !singleTab ? frame.width() : std::min(frame.width(), area_.width() * 0.55);
    const qreal height = floating && !singleTab ? frame.height() : std::min(frame.height(), area_.height() * 0.7);
    const QPointF grab(std::max<qreal>(16, std::min(press.x() - frame.x(), width - 60)),
                       std::max<qreal>(8, std::min(press.y() - frame.y(), headerHeight_ - 8)));
    return {{QStringLiteral("size"), QSizeF(width, height)}, {QStringLiteral("grabOffset"), grab}};
}

QRectF DockLayoutModel::dragTo(const QPointF &pointer, const QPointF &grabOffset, const QSizeF &size,
                               const QSizeF &space, qreal edgeReach) {
    const QRectF rect(pointer - grabOffset, size);
    // the group under the pointer (the top one), else the race view
    QVariantMap over;
    const QVariantList all = groups();
    for (auto entry = all.crbegin(); entry != all.crend(); ++entry) {
        const QVariantMap group = entry->toMap();
        const QRectF bounds(group.value(QStringLiteral("x")).toReal(), group.value(QStringLiteral("y")).toReal(),
                            group.value(QStringLiteral("width")).toReal(), group.value(QStringLiteral("height")).toReal());
        if (pointer.x() >= bounds.left() && pointer.x() <= bounds.right() && pointer.y() >= bounds.top() &&
            pointer.y() <= bounds.bottom()) {
            over = group;
            break;
        }
    }
    const QRectF middle = center();
    const QString key = !over.isEmpty() ? over.value(QStringLiteral("id")).toString()
                      : pointer.x() >= middle.left() && pointer.x() <= middle.right() &&
                                pointer.y() >= middle.top() && pointer.y() <= middle.bottom()
                              ? QStringLiteral("center") : QString();
    if (key != hoverTarget_ || dropTargets_.isEmpty()) {
        hoverTarget_ = key;
        // targets 38 px across, 44 px apart
        static constexpr qreal kSize = 38;
        static constexpr qreal kStep = 44;
        const auto target = [](const QString &target, const QString &side, qreal x, qreal y, bool edge = false) {
            QVariantMap made{{QStringLiteral("target"), target}, {QStringLiteral("side"), side},
                             {QStringLiteral("x"), x}, {QStringLiteral("y"), y}, {QStringLiteral("size"), kSize}};
            if (edge) made.insert(QStringLiteral("edge"), true);
            return made;
        };
        QVariantList targets;
        if (!over.isEmpty() || key == QStringLiteral("center")) {
            const QRectF bounds = over.isEmpty() ? middle
                    : QRectF(over.value(QStringLiteral("x")).toReal(), over.value(QStringLiteral("y")).toReal(),
                             over.value(QStringLiteral("width")).toReal(), over.value(QStringLiteral("height")).toReal());
            const QPointF c = bounds.center();
            if (over.isEmpty() || !over.value(QStringLiteral("floating")).toBool()) {
                targets.push_back(target(key, QStringLiteral("left"), c.x() - kStep, c.y()));
                targets.push_back(target(key, QStringLiteral("right"), c.x() + kStep, c.y()));
                targets.push_back(target(key, QStringLiteral("top"), c.x(), c.y() - kStep));
                targets.push_back(target(key, QStringLiteral("bottom"), c.x(), c.y() + kStep));
            }
            if (!over.isEmpty()) targets.push_back(target(key, QStringLiteral("center"), c.x(), c.y()));
        }
        const QRectF &a = area_;
        targets.push_back(target({}, QStringLiteral("left"), a.x() + 26, a.y() + a.height() / 2, true));
        targets.push_back(target({}, QStringLiteral("right"), a.x() + a.width() - 26, a.y() + a.height() / 2, true));
        targets.push_back(target({}, QStringLiteral("top"), a.x() + a.width() / 2, a.y() + 26, true));
        targets.push_back(target({}, QStringLiteral("bottom"), a.x() + a.width() / 2, a.y() + a.height() - 26, true));
        dropTargets_ = targets;
        emit dropTargetsChanged();
    }
    QVariantMap hit;
    for (const QVariant &value : std::as_const(dropTargets_)) {
        const QVariantMap target = value.toMap();
        const qreal reach = target.value(QStringLiteral("size")).toReal() / 2 + 6;
        if (std::abs(pointer.x() - target.value(QStringLiteral("x")).toReal()) <= reach &&
            std::abs(pointer.y() - target.value(QStringLiteral("y")).toReal()) <= reach) {
            hit = target;
        }
    }
    // Pushing the pointer against a window edge docks there too: the edge
    // targets can be hard to reach past a large panel.
    if (hit.isEmpty()) {
        const QString side = pointer.x() <= edgeReach ? QStringLiteral("left")
                           : pointer.x() >= space.width() - edgeReach ? QStringLiteral("right")
                           : pointer.y() <= edgeReach ? QStringLiteral("top")
                           : pointer.y() >= space.height() - edgeReach ? QStringLiteral("bottom") : QString();
        for (const QVariant &value : std::as_const(dropTargets_)) {
            const QVariantMap target = value.toMap();
            if (!side.isEmpty() && target.value(QStringLiteral("edge")).toBool() &&
                target.value(QStringLiteral("side")).toString() == side) {
                hit = target;
            }
        }
    }
    const QString hitTarget = hit.value(QStringLiteral("target")).toString();
    const QString hitSide = hit.value(QStringLiteral("side")).toString();
    const QString hitKey = hit.isEmpty() ? QString() : hitTarget + QLatin1Char('|') + hitSide;
    if (hitKey != hitKey_) {
        hitKey_ = hitKey;
        emit dropTargetsChanged();
    }
    previewDrop(hitTarget, hitSide);
    // Never outside the window.
    const QRectF clamped(std::max(area_.x(), std::min(area_.x() + area_.width() - rect.width(), rect.x())),
                         std::max(area_.y(), std::min(area_.y() + area_.height() - rect.height(), rect.y())),
                         rect.width(), rect.height());
    return hit.isEmpty() ? snapDrag(clamped) : clamped;
}

QRectF DockLayoutModel::snapDrag(const QRectF &rect) const {
    return SnapDockMove(rect, otherRects(drag_ ? drag_->id : QString()),
                        area_, gap_, 10);
}

}  // namespace forevertas::app
