#include "app/setup_library.h"

#include "app/app_settings.h"
#include "app/built_in_setups.h"
#include "app/cuboid_target_model.h"
#include "app/custom_volume_target_model.h"
#include "app/pose_target_model.h"
#include "app/search_controller.h"
#include "app/setup_store.h"
#include "app/tab_manager.h"
#include "app/tab_session.h"
#include "app/tas.h"
#include "conditions/anti_trigger_rules.h"
#include "diagnostics/diagnostics_log.h"
#include "searches/algorithm_registry.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>

#include <algorithm>
#include <array>

namespace forevertas::app {
namespace {

constexpr char kOwnSetupsKey[] = "setups/own";
constexpr char kHiddenBuiltInsKey[] = "setups/hiddenBuiltIns";
constexpr char kUnreadableSetupsKey[] = "setups/unreadable";
// how long after an edit the setup is saved
constexpr int kSaveDelayMs = 300;

QString Plain(const std::string &text) { return QString::fromStdString(text); }

QString Seconds(const std::string &ms) {
    bool ok = false;
    const double value = QString::fromStdString(ms).toDouble(&ok);
    return ok ? QStringLiteral("%1 s").arg(value / 1000.0, 0, 'f', 2) : Plain(ms);
}

QString Capitalized(QString text) {
    if (!text.isEmpty()) text[0] = text[0].toUpper();
    return text;
}

// The parts a code holds: its target's kind, and its place when it sets one.
QStringList PartsOf(const share::ShareSettings &settings) {
    QStringList parts;
    if (settings.passes) parts << QStringLiteral("passes");
    if (settings.target) {
        bool place = !settings.targetShapeName.empty();
        for (const auto &entry : settings.target->settings) place |= SetupLibrary::PlaceSetting(entry.first);
        parts << QStringLiteral("target");
        if (place) parts << QStringLiteral("place");
    }
    if (settings.conditionScript) parts << QStringLiteral("conditions");
    if (settings.search) parts << QStringLiteral("search");
    if (settings.simulationHorizonMs) parts << QStringLiteral("end");
    return parts;
}

QVariantMap AutoRestartOf(const SearchController &controller) {
    return {{QStringLiteral("timeEnabled"), controller.autoRestartTimeEnabled()},
            {QStringLiteral("duration"), controller.autoRestartDuration()},
            {QStringLiteral("attemptsEnabled"), controller.autoRestartAttemptsEnabled()},
            {QStringLiteral("attempts"), controller.autoRestartAttempts()},
            {QStringLiteral("stallEnabled"), controller.autoRestartStallEnabled()},
            {QStringLiteral("stall"), controller.autoRestartStall()},
            {QStringLiteral("goalEnabled"), controller.autoRestartGoalEnabled()},
            {QStringLiteral("goalColumn"), controller.autoRestartGoalColumn()},
            {QStringLiteral("goal"), controller.autoRestartGoal()},
            {QStringLiteral("fromFirstValid"), controller.autoRestartFromFirstValid()}};
}

void ApplyAutoRestart(SearchController &controller, const QVariantMap &values) {
    controller.setAutoRestartDuration(values.value(QStringLiteral("duration")).toString());
    controller.setAutoRestartAttempts(values.value(QStringLiteral("attempts")).toString());
    controller.setAutoRestartStall(values.value(QStringLiteral("stall")).toString());
    controller.setAutoRestartGoalColumn(values.value(QStringLiteral("goalColumn")).toInt());
    controller.setAutoRestartGoal(values.value(QStringLiteral("goal")).toString());
    controller.setAutoRestartFromFirstValid(values.value(QStringLiteral("fromFirstValid")).toBool());
    controller.setAutoRestartTimeEnabled(values.value(QStringLiteral("timeEnabled")).toBool());
    controller.setAutoRestartAttemptsEnabled(values.value(QStringLiteral("attemptsEnabled")).toBool());
    controller.setAutoRestartStallEnabled(values.value(QStringLiteral("stallEnabled")).toBool());
    controller.setAutoRestartGoalEnabled(values.value(QStringLiteral("goalEnabled")).toBool());
}

// Setups saved by 0.5.1 and before had a physics part: {approximate, tolerance}.
bool WasApproximate(const QVariantMap &physics) { return physics.value(QStringLiteral("approximate")).toBool(); }

// One line per part, as the window lists them.
QVariantMap Summaries(const share::ShareSettings &settings, const QVariantMap &autorestart) {
    QVariantMap summaries;
    if (settings.passes) {
        QStringList names;
        for (const share::SharePass &pass : *settings.passes) {
            const ModifierRegistration *const found = FindModifier(pass.pass.id);
            names << (found != nullptr ? Plain(found->displayName) : Plain(pass.pass.id)) +
                             (pass.enabled ? QString() : QStringLiteral(" (off)"));
        }
        summaries.insert(QStringLiteral("passes"), names.isEmpty() ? QStringLiteral("None") : names.join(QStringLiteral(", ")));
    }
    if (settings.target) {
        const EvaluationTargetRegistration *const found = FindEvaluationTarget(settings.target->id);
        summaries.insert(QStringLiteral("target"),
                         found != nullptr ? Plain(found->displayName) : Plain(settings.target->id));
        QStringList place;
        if (!settings.targetShapeName.empty()) place << QStringLiteral("“%1”").arg(Plain(settings.targetShapeName));
        const OptionSettings &values = settings.target->settings;
        const auto value = [&values](const char *key) {
            const auto entry = values.find(key);
            return entry != values.end() ? entry->second : std::string();
        };
        if (!value("x").empty() && settings.targetShapeName.empty()) place << QStringLiteral("a place");
        if (!value("checkpointIndex").empty()) place << QStringLiteral("checkpoint %1").arg(Plain(value("checkpointIndex")));
        if (!value("directionX").empty()) place << QStringLiteral("a direction");
        if (!value("gates").empty()) place << QStringLiteral("gates");
        if (!value("minTimeMs").empty()) {
            place << (value("maxTimeMode") == "horizon" || value("maxTimeMs").empty()
                              ? QStringLiteral("from %1").arg(Seconds(value("minTimeMs")))
                              : QStringLiteral("%1 to %2").arg(Seconds(value("minTimeMs")), Seconds(value("maxTimeMs"))));
        }
        if (!value("targetTimeMs").empty()) place << QStringLiteral("at %1").arg(Seconds(value("targetTimeMs")));
        summaries.insert(QStringLiteral("place"), place.isEmpty() ? QStringLiteral("None") : Capitalized(place.join(QStringLiteral(", "))));
    }
    if (settings.conditionScript) {
        summaries.insert(QStringLiteral("conditions"),
                         Capitalized(QString::fromStdString(DescribeConditionScript(*settings.conditionScript))));
    }
    if (settings.search) {
        const SearchAlgorithmRegistration *const found = FindSearchAlgorithm(settings.search->id);
        summaries.insert(QStringLiteral("search"), found != nullptr ? Plain(found->displayName) : Plain(settings.search->id));
    }
    if (settings.simulationHorizonMs)
        summaries.insert(QStringLiteral("end"), Seconds(std::to_string(*settings.simulationHorizonMs)));
    if (!autorestart.isEmpty()) {
        QStringList limits;
        if (autorestart.value(QStringLiteral("timeEnabled")).toBool())
            limits << QStringLiteral("after %1").arg(autorestart.value(QStringLiteral("duration")).toString());
        if (autorestart.value(QStringLiteral("attemptsEnabled")).toBool())
            limits << QStringLiteral("after %1 attempts").arg(autorestart.value(QStringLiteral("attempts")).toString());
        if (autorestart.value(QStringLiteral("stallEnabled")).toBool())
            limits << QStringLiteral("after %1 without a better run").arg(autorestart.value(QStringLiteral("stall")).toString());
        if (autorestart.value(QStringLiteral("goalEnabled")).toBool())
            limits << QStringLiteral("when the best reaches %1").arg(autorestart.value(QStringLiteral("goal")).toString());
        summaries.insert(QStringLiteral("autorestart"), limits.isEmpty() ? QStringLiteral("Off") : Capitalized(limits.join(QStringLiteral(", "))));
    }
    return summaries;
}

}  // namespace

const QStringList &SetupLibrary::Parts() {
    static const QStringList parts{QStringLiteral("passes"),     QStringLiteral("target"), QStringLiteral("place"),
                                   QStringLiteral("conditions"), QStringLiteral("search"), QStringLiteral("end"),
                                   QStringLiteral("autorestart")};
    return parts;
}

bool SetupLibrary::PlaceSetting(const std::string &key) {
    static const std::array<const char *, 29> keys{
            "minTimeMs", "maxTimeMs", "maxTimeMode", "targetTimeMs", "x", "y", "z", "centerX", "centerY", "centerZ",
            "sizeX", "sizeY", "sizeZ", "originX", "originY", "originZ", "plane", "polygon", "depth", "pitchDegrees",
            "rollDegrees", "yawDegrees", "directionX", "directionY", "directionZ", "gates", "checkpointIndex",
            "checkpointSlot", "eventIndex"};
    return key == "lap" || std::find(keys.begin(), keys.end(), key) != keys.end();
}

SetupLibrary::SetupLibrary(TabManager &tabs, QObject *parent) : QObject(parent), tabs_(tabs) {
    connect(this, &SetupLibrary::setupsChanged, this, &SetupLibrary::shownChanged);
    connect(this, &SetupLibrary::editingChanged, this, &SetupLibrary::shownChanged);
    saveTimer_.setSingleShot(true);
    saveTimer_.setInterval(kSaveDelayMs);
    connect(&saveTimer_, &QTimer::timeout, this, &SetupLibrary::capture);
    for (const BuiltInSetup &setup : BuiltInSetups()) {
        Entry entry;
        entry.id = Plain(setup.id);
        entry.name = Plain(setup.name);
        entry.description = Plain(setup.description);
        entry.builtIn = true;
        entry.settings = setup.settings;
        entry.parts = PartsOf(setup.settings);
        builtIn_.push_back(std::move(entry));
    }
    load();
}

SetupLibrary::~SetupLibrary() {
    stopEditing();
}

void SetupLibrary::load() {
    const QString saved = AppSettings::Instance().value(QLatin1String(kOwnSetupsKey)).toString();
    const QJsonDocument document = QJsonDocument::fromJson(saved.toUtf8());
    if (!saved.isEmpty() && !document.isArray()) {
        diagnostics::Log("setups: the saved list can't be read: kept as %s", kUnreadableSetupsKey);
        AppSettings::Instance().setValue(QLatin1String(kUnreadableSetupsKey), saved);
    }
    const QJsonArray list = document.array();
    for (const QJsonValue &value : list) {
        const QJsonObject object = value.toObject();
        const share::DecodedShareCode decoded = share::DecodeShareCode(object.value(QStringLiteral("code")).toString().toStdString());
        if (!decoded.settings) {
            diagnostics::Log("setups: %s can't be read by this version: not shown, kept",
                             qUtf8Printable(object.value(QStringLiteral("name")).toString()));
            if (!object.isEmpty()) unread_.push_back({own_.size(), object});
            continue;
        }
        Entry entry;
        entry.id = object.value(QStringLiteral("id")).toString();
        entry.name = object.value(QStringLiteral("name")).toString();
        entry.description = object.value(QStringLiteral("description")).toString();
        entry.settings = *decoded.settings;
        entry.code = object.value(QStringLiteral("code")).toString();
        entry.parts = object.contains(QStringLiteral("parts"))
                ? object.value(QStringLiteral("parts")).toVariant().toStringList() : PartsOf(entry.settings);
        entry.autorestart = object.value(QStringLiteral("autorestart")).toObject().toVariantMap();
        // (the physics part of an older version: kept to say, when it is used, that approximate search is gone)
        entry.parts.removeAll(QStringLiteral("physics"));
        entry.wasApproximate = WasApproximate(object.value(QStringLiteral("physics")).toObject().toVariantMap());
        own_.push_back(std::move(entry));
    }
    hiddenBuiltIns_ = AppSettings::Instance().value(QLatin1String(kHiddenBuiltInsKey)).toStringList();
}

void SetupLibrary::save() {
    QJsonArray list;
    std::size_t shown = 0;
    auto unread = unread_.cbegin();
    for (Entry &entry : own_) {
        for (; unread != unread_.cend() && unread->after <= shown; ++unread) list.append(unread->saved);
        ++shown;
        const share::ShareEncodeResult encoded = share::EncodeSettingsCode(entry.settings);
        if (!encoded.problem) entry.code = Plain(encoded.text);
        QJsonObject saved{{QStringLiteral("id"), entry.id},
                                {QStringLiteral("name"), entry.name},
                                {QStringLiteral("description"), entry.description},
                                {QStringLiteral("code"), entry.code},
                                {QStringLiteral("parts"), QJsonArray::fromStringList(entry.parts)},
                                {QStringLiteral("autorestart"), QJsonObject::fromVariantMap(entry.autorestart)}};
        if (entry.wasApproximate)
            saved.insert(QStringLiteral("physics"), QJsonObject{{QStringLiteral("approximate"), true}});
        list.append(saved);
    }
    for (; unread != unread_.cend(); ++unread) list.append(unread->saved);
    AppSettings::Instance().setShared(QLatin1String(kOwnSetupsKey),
                                     QString::fromUtf8(QJsonDocument(list).toJson(QJsonDocument::Compact)));
    AppSettings::Instance().setShared(QLatin1String(kHiddenBuiltInsKey), hiddenBuiltIns_);
}

SetupLibrary::Entry *SetupLibrary::find(const QString &id) {
    for (std::vector<Entry> *list : {&own_, &builtIn_})
        for (Entry &entry : *list)
            if (entry.id == id) return &entry;
    return nullptr;
}

const SetupLibrary::Entry *SetupLibrary::find(const QString &id) const {
    return const_cast<SetupLibrary *>(this)->find(id);
}

QVariantMap SetupLibrary::row(const Entry &entry) const {
    QVariantMap ticked;
    for (const QString &part : Parts()) ticked.insert(part, entry.parts.contains(part));
    // a page is in the setup when any of its parts is (the target's: the target or its place)
    QVariantMap included;
    QStringList names;
    for (const QVariant &value : partPages()) {
        const QVariantMap page = value.toMap();
        const QString id = page.value(QStringLiteral("id")).toString();
        const bool in = entry.parts.contains(id) || (id == QLatin1String("target") && entry.parts.contains(QStringLiteral("place")));
        included.insert(id, in);
        if (in) names << page.value(QStringLiteral("label")).toString();
    }
    const bool place = entry.parts.contains(QStringLiteral("place"));
    return QVariantMap{{QStringLiteral("id"), entry.id},
                       {QStringLiteral("name"), entry.name},
                       {QStringLiteral("description"), entry.description},
                       {QStringLiteral("builtIn"), entry.builtIn},
                       {QStringLiteral("hidden"), hiddenBuiltIns_.contains(entry.id)},
                       {QStringLiteral("parts"), entry.parts},
                       {QStringLiteral("ticked"), ticked},
                       {QStringLiteral("included"), included},
                       {QStringLiteral("partsText"), names.isEmpty() ? tr("Sets nothing yet") : names.join(QStringLiteral(" · "))},
                       {QStringLiteral("summaries"), Summaries(entry.settings, entry.autorestart)},
                       {QStringLiteral("mapName"), place ? Plain(entry.settings.mapName) : QString()}};
}

QVariantList SetupLibrary::setups() const {
    return own() + builtIn();
}

QVariantList SetupLibrary::own() const {
    QVariantList list;
    for (const Entry &entry : own_) list.append(row(entry));
    return list;
}

QVariantList SetupLibrary::builtIn() const {
    QVariantList list;
    for (const Entry &entry : builtIn_) list.append(row(entry));
    return list;
}

QVariantList SetupLibrary::menuSetups() const {
    QVariantList list = own();
    for (const Entry &entry : builtIn_)
        if (!hiddenBuiltIns_.contains(entry.id)) list.append(row(entry));
    return list;
}

QVariantList SetupLibrary::partPages() const {
    const auto page = [](const QString &id, const QString &label, const QString &sets, const QString &on,
                         const QString &off) {
        return QVariantMap{{QStringLiteral("id"), id}, {QStringLiteral("label"), label}, {QStringLiteral("sets"), sets},
                           {QStringLiteral("on"), on}, {QStringLiteral("off"), off}};
    };
    QVariantMap target = page(QStringLiteral("target"), tr("Target"), tr("Sets the target"),
                              tr("Using this setup replaces the tab's target and its settings with this one."),
                              tr("Not in this setup: a tab using it keeps its own target."));
    target.insert(QStringLiteral("placeSets"), tr("Sets its place and time window"));
    target.insert(QStringLiteral("placeOn"), tr("Using this setup puts the target's box, point, pose, checkpoint or "
                                               "direction and its time window where they are here."));
    target.insert(QStringLiteral("placeOff"), tr("Not in this setup: a tab using it keeps the place and time window it has."));
    return {page(QStringLiteral("passes"), tr("Passes"), tr("Sets the passes"),
                 tr("Using this setup replaces the tab's passes with these."),
                 tr("Not in this setup: a tab using it keeps its own passes.")),
            target,
            page(QStringLiteral("conditions"), tr("Conditions"), tr("Sets the conditions"),
                 tr("Using this setup replaces the tab's conditions with these."),
                 tr("Not in this setup: a tab using it keeps its own conditions.")),
            page(QStringLiteral("search"), tr("Search"), tr("Sets the search"),
                 tr("Using this setup replaces the tab's search and its settings with this one."),
                 tr("Not in this setup: a tab using it keeps its own search.")),
            page(QStringLiteral("end"), tr("Search end"), tr("Sets the search end"),
                 tr("Using this setup sets the tab's search end to this."),
                 tr("Not in this setup: a tab using it keeps its own search end.")),
            page(QStringLiteral("autorestart"), tr("Autorestart"), tr("Sets autorestart"),
                 tr("Using this setup replaces the tab's autorestart with this."),
                 tr("Not in this setup: a tab using it keeps its own autorestart."))};
}

QVariantMap SetupLibrary::shown() const {
    const Entry *const entry = find(editingId_);
    if (entry == nullptr) return {};
    QVariantMap map = row(*entry);
    const auto at = std::find_if(own_.begin(), own_.end(), [this](const Entry &own) { return own.id == editingId_; });
    map.insert(QStringLiteral("canMoveUp"), at != own_.end() && at != own_.begin());
    map.insert(QStringLiteral("canMoveDown"), at != own_.end() && std::next(at) != own_.end());
    return map;
}

QObject *SetupLibrary::editor() const {
    return editor_.get();
}

bool SetupLibrary::editable() const {
    const Entry *const entry = find(editingId_);
    return entry != nullptr && !entry->builtIn;
}

QString SetupLibrary::freeName(const QString &name) const {
    const QString base = name.simplified().isEmpty() ? tr("New setup") : name.simplified();
    const auto taken = [this](const QString &candidate) {
        return std::any_of(own_.begin(), own_.end(), [&candidate](const Entry &entry) {
            return entry.name.compare(candidate, Qt::CaseInsensitive) == 0;
        });
    };
    QString candidate = base;
    for (int number = 2; taken(candidate); ++number) candidate = QStringLiteral("%1 %2").arg(base).arg(number);
    return candidate;
}

QString SetupLibrary::UnsavableReason(const share::ShareSettings &settings) {
    const share::ShareEncodeResult encoded = share::EncodeSettingsCode(settings);
    return encoded.problem ? Plain(share::ShareCodeErrorMessage(encoded.problem)) : QString();
}

QString SetupLibrary::add(Entry entry) {
    if (const QString reason = UnsavableReason(entry.settings); !reason.isEmpty()) {
        diagnostics::Log("setups: %s can't be saved: %s", qUtf8Printable(entry.name), qUtf8Printable(reason));
        emit refused(tr("This setup can't be saved. %1").arg(reason));
        return {};
    }
    entry.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    entry.name = freeName(entry.name);
    entry.builtIn = false;
    const QString id = entry.id;
    diagnostics::Log("setups: %s added", qUtf8Printable(entry.name));
    own_.push_back(std::move(entry));
    save();
    emit setupsChanged();
    return id;
}

QString SetupLibrary::createFromTab(int tabIndex, const QString &name) {
    const TabSession *const tab = tabs_.tabAt(tabIndex);
    if (tab == nullptr) return {};
    Entry entry;
    entry.name = name.simplified().isEmpty() ? tab->name() : name;
    entry.settings = tab->controller()->shareSettings();
    entry.parts = Parts();
    entry.autorestart = AutoRestartOf(*tab->controller());
    return add(std::move(entry));
}

QVariantMap SetupLibrary::SearchSetup(const SearchController &controller) {
    const share::ShareEncodeResult encoded = share::EncodeSettingsCode(controller.shareSettings());
    if (encoded.problem) return {};
    return {{QStringLiteral("code"), Plain(encoded.text)},
            {QStringLiteral("autorestart"), AutoRestartOf(controller)}};
}

std::optional<SetupLibrary::Entry> SetupLibrary::FromSearch(const QVariantMap &setup) {
    const share::DecodedShareCode decoded =
            share::DecodeShareCode(setup.value(QStringLiteral("code")).toString().toStdString());
    if (!decoded.settings) return std::nullopt;
    Entry entry;
    entry.name = setup.value(QStringLiteral("name")).toString();
    entry.settings = *decoded.settings;
    entry.parts = Parts();
    entry.autorestart = setup.value(QStringLiteral("autorestart")).toMap();
    entry.wasApproximate = WasApproximate(setup.value(QStringLiteral("physics")).toMap());
    return entry;
}

bool SetupLibrary::useSearchSetup(const QVariantMap &setup, int tabIndex) {
    const std::optional<Entry> entry = FromSearch(setup);
    if (!entry) {
        emit refused(tr("This search's setup wasn't saved: only searches started from this version on keep it."));
        return false;
    }
    return useEntry(*entry, tabIndex);
}

QString SetupLibrary::saveSearchSetup(const QVariantMap &setup) {
    std::optional<Entry> entry = FromSearch(setup);
    if (!entry) {
        emit refused(tr("This search's setup wasn't saved: only searches started from this version on keep it."));
        return {};
    }
    const QString id = add(std::move(*entry));
    if (id.isEmpty()) return {};
    emit used(tr("Saved as your setup “%1” (Edit > Setups).").arg(find(id)->name));
    return id;
}

bool SetupLibrary::copySearchSetupCode(const QVariantMap &setup) {
    const std::optional<Entry> entry = FromSearch(setup);
    if (!entry) {
        emit refused(tr("This search's setup wasn't saved: only searches started from this version on keep it."));
        return false;
    }
    return copyEntryCode(*entry);
}

QString SetupLibrary::duplicate(const QString &id) {
    const Entry *const source = find(id);
    if (source == nullptr) return {};
    Entry entry = *source;
    entry.name = tr("%1 (copy)").arg(source->name);
    return add(std::move(entry));
}

QString SetupLibrary::paste(const QString &text) {
    const share::ParsedShareText parsed = share::ParseShareText(text.toStdString());
    if (parsed.kind != share::ShareCodeKind::Settings || !parsed.code.settings) {
        emit refused(tr("The clipboard holds no settings code."));
        return {};
    }
    Entry entry;
    entry.name = tr("Pasted setup");
    entry.settings = *parsed.code.settings;
    entry.parts = PartsOf(entry.settings);
    return add(std::move(entry));
}

QString SetupLibrary::pasteClipboard() {
    const QClipboard *const clipboard = QGuiApplication::clipboard();
    return paste(clipboard != nullptr ? clipboard->text() : QString());
}

bool SetupLibrary::copyCode(const QString &id) {
    const Entry *const entry = find(id);
    return entry != nullptr && copyEntryCode(*entry);
}

bool SetupLibrary::copyEntryCode(const Entry &entry) {
    share::ShareSettings settings = entry.settings;
    const auto ticked = [&entry](const char *part) { return entry.parts.contains(QLatin1String(part)); };
    if (!ticked("passes")) settings.passes.reset();
    if (!ticked("conditions")) settings.conditionScript.reset();
    if (!ticked("search")) settings.search.reset();
    if (!ticked("end")) settings.simulationHorizonMs.reset();
    if (settings.target && !ticked("target") && !ticked("place")) settings.target.reset();
    if (settings.target) {
        OptionSettings kept;
        for (const auto &[key, value] : settings.target->settings)
            if (PlaceSetting(key) ? ticked("place") : ticked("target")) kept[key] = value;
        settings.target->settings = kept;
        if (!ticked("place")) settings.targetShapeName.clear();
    }
    const share::ShareEncodeResult encoded = share::EncodeSettingsCode(settings);
    QClipboard *const clipboard = QGuiApplication::clipboard();
    if (encoded.problem || clipboard == nullptr) {
        emit refused(tr("This setup can't be put in a settings code."));
        return false;
    }
    clipboard->setText(Plain(encoded.text));
    emit used(tr("Settings code of “%1” copied. Codes leave out autorestart.").arg(entry.name));
    return true;
}

void SetupLibrary::remove(const QString &id) {
    auto found = std::find_if(own_.begin(), own_.end(), [&id](const Entry &entry) { return entry.id == id; });
    if (found == own_.end()) return;
    if (editingId_ == id) {
        // the next one shown first (the one after, else before, else the first built-in): the window's editors
        // always have one
        saveTimer_.stop();
        const Entry *const next = std::next(found) != own_.end() ? &*std::next(found)
                : found != own_.begin()                        ? &*std::prev(found)
                : !builtIn_.empty()                            ? &builtIn_.front()
                                                               : nullptr;
        if (next != nullptr) openEditor(*next, editingTab_);
        else stopEditing();
        found = std::find_if(own_.begin(), own_.end(), [&id](const Entry &entry) { return entry.id == id; });
    }
    diagnostics::Log("setups: %s deleted", qUtf8Printable(found->name));
    own_.erase(found);
    save();
    emit setupsChanged();
}

void SetupLibrary::moveBy(const QString &id, int step) {
    const auto found = std::find_if(own_.begin(), own_.end(), [&id](const Entry &entry) { return entry.id == id; });
    if (found == own_.end()) return;
    const auto from = std::distance(own_.begin(), found);
    const auto to = from + step;
    if (step == 0 || to < 0 || to >= static_cast<std::ptrdiff_t>(own_.size())) return;
    std::swap(own_[static_cast<std::size_t>(from)], own_[static_cast<std::size_t>(to)]);
    save();
    emit setupsChanged();
}

void SetupLibrary::setHidden(const QString &id, bool hidden) {
    const Entry *const entry = find(id);
    if (entry == nullptr || !entry->builtIn || hiddenBuiltIns_.contains(id) == hidden) return;
    if (hidden) hiddenBuiltIns_ << id;
    else hiddenBuiltIns_.removeAll(id);
    save();
    emit setupsChanged();
}

void SetupLibrary::setName(const QString &id, const QString &name) {
    Entry *const entry = find(id);
    if (entry == nullptr || entry->builtIn || name.simplified().isEmpty() || entry->name == name.simplified()) return;
    entry->name = name.simplified();
    save();
    emit setupsChanged();
}

void SetupLibrary::setDescription(const QString &id, const QString &description) {
    Entry *const entry = find(id);
    if (entry == nullptr || entry->builtIn || entry->description == description) return;
    entry->description = description;
    save();
    emit setupsChanged();
}

void SetupLibrary::setPart(const QString &id, const QString &part, bool ticked) {
    Entry *const entry = find(id);
    if (entry == nullptr || entry->builtIn || !Parts().contains(part) || entry->parts.contains(part) == ticked) return;
    if (ticked) {
        entry->parts << part;
        // in the window's order
        std::sort(entry->parts.begin(), entry->parts.end(), [](const QString &a, const QString &b) {
            return Parts().indexOf(a) < Parts().indexOf(b);
        });
    } else {
        entry->parts.removeAll(part);
    }
    // a part ticked takes what its editor shows
    if (ticked && editingId_ == id) capture();
    save();
    emit setupsChanged();
}

bool SetupLibrary::use(const QString &id, int tabIndex) {
    const Entry *const entry = find(id);
    return entry != nullptr && useEntry(*entry, tabIndex);
}

bool SetupLibrary::useEntry(const Entry &entry, int tabIndex) {
    TabSession *const tab = tabs_.tabAt(tabIndex);
    if (tab == nullptr) return false;
    SearchController *const controller = tab->controller();
    if (controller->running()) {
        emit refused(tr("This tab is searching: stop it first."));
        return false;
    }
    const auto ticked = [&entry](const char *part) { return entry.parts.contains(QLatin1String(part)); };
    share::ShareSettings settings = entry.settings;
    if (!ticked("passes")) settings.passes.reset();
    if (!ticked("conditions")) settings.conditionScript.reset();
    if (!ticked("search")) settings.search.reset();
    if (!ticked("end")) settings.simulationHorizonMs.reset();
    // the place and window belong to the map they were made on
    const QString tabMap = tab->tas() != nullptr ? tab->tas()->mapKey() : QString();
    const bool placeHere = ticked("place") && (settings.mapKey.empty() || Plain(settings.mapKey) == tabMap);
    QString note;
    if (ticked("place") && !placeHere)
        note = tr(" Its target's place and time window were made on %1, so this tab kept its own.").arg(Plain(settings.mapName));
    if (settings.target) {
        const bool sameTarget = controller->evaluationTargetId() == Plain(settings.target->id);
        if (!ticked("target") && !(placeHere && sameTarget)) {
            settings.target.reset();
        } else {
            OptionSettings kept;
            for (const auto &[key, value] : settings.target->settings)
                if (PlaceSetting(key) ? placeHere : ticked("target")) kept[key] = value;
            settings.target->settings = kept;
            if (!placeHere) settings.targetShapeName.clear();
        }
    }
    if (!controller->applyShareSettings(settings)) {
        emit refused(tr("This tab's setup can't change now."));
        return false;
    }
    if (ticked("autorestart") && !entry.autorestart.isEmpty()) ApplyAutoRestart(*controller, entry.autorestart);
    if (entry.wasApproximate) {
        note += QLatin1Char(' ') + SearchController::ApproximateGoneText();
        // said: not again for this setup
        if (Entry *const own = find(entry.id); own != nullptr && !own->builtIn) {
            own->wasApproximate = false;
            save();
        }
    }
    diagnostics::Log("setups: %s used in tab %s", qUtf8Printable(entry.name), qUtf8Printable(tab->name()));
    emit used(tr("Setup “%1” used in this tab.%2").arg(entry.name, note));
    return true;
}

bool SetupLibrary::edit(const QString &id, int tabIndex) {
    const Entry *const entry = find(id);
    if (entry == nullptr || tabs_.tabAt(tabIndex) == nullptr) return false;
    if (editingId_ == id && editingTab_ == tabIndex && editor_) return true;
    if (saveTimer_.isActive()) capture();
    openEditor(*entry, tabIndex);
    return true;
}

// The setup's editor on a copy of the tab's setup and map (the parts the
// setup leaves out show as the tab has them). The new one is made before the
// one shown goes: the window never has none between two.
void SetupLibrary::openEditor(const Entry &entry, int tabIndex) {
    const TabSession *const tab = tabs_.tabAt(tabIndex);
    auto setup = std::make_unique<SetupStore>(tab->setup()->values());
    auto tas = std::make_unique<Tas>(Tas::NewId());
    if (const Tas *const shown = tab->tas()) {
        tas->setMap(shown->scenarioPath(), shown->mapKey(), shown->mapName());
        tas->setBase(shown->baseScript(), {QStringLiteral("edit"), {}, {}, {}, {}});
    }
    auto editor = std::make_unique<SearchController>(setup.get(), tas.get());
    std::unique_ptr<SearchController> previous = std::move(editor_);
    std::unique_ptr<SetupStore> previousSetup = std::move(editorSetup_);
    std::unique_ptr<Tas> previousTas = std::move(editorTas_);
    editor_ = std::move(editor);
    editorSetup_ = std::move(setup);
    editorTas_ = std::move(tas);
    editingId_ = entry.id;
    editingTab_ = tabIndex;
    original_ = std::make_unique<Entry>(entry);
    loadEditor(entry);
    const auto changed = [this] {
        if (!loading_) saveTimer_.start();
    };
    SearchController *const shown = editor_.get();
    for (const auto signal : {&SearchController::modifierPassesChanged, &SearchController::evaluationTargetIdChanged,
                              &SearchController::evaluationTargetSettingsChanged, &SearchController::conditionScriptChanged,
                              &SearchController::searchAlgorithmIdChanged, &SearchController::searchAlgorithmSettingsChanged,
                              &SearchController::simulationHorizonMsChanged, &SearchController::autoRestartChanged,
                              &SearchController::windowChainsChanged})
        connect(shown, signal, this, changed);
    connect(shown->cuboidTargets(), &CuboidTargetModel::targetsChanged, this, changed);
    connect(shown->customVolumeTargets(), &CustomVolumeTargetModel::targetsChanged, this, changed);
    connect(shown->poseTargets(), &PoseTargetModel::targetsChanged, this, changed);
    emit editingChanged();
    if (previous) {
        disconnect(previous.get(), nullptr, this, nullptr);
        previous->requestShutdown();
        previous.reset();
    }
}

void SetupLibrary::loadEditor(const Entry &entry) {
    loading_ = true;
    editor_->applyShareSettings(entry.settings);
    if (!entry.autorestart.isEmpty()) ApplyAutoRestart(*editor_, entry.autorestart);
    loading_ = false;
    unsavableSaid_ = false;
    loadedPlace_.reset();
    if (PartsOf(entry.settings).contains(QStringLiteral("place")))
        loadedPlace_ = Place{entry.settings.mapKey, entry.settings.mapName, editor_->shareSettings()};
}

// The target where it is, its time window aside (a time says nothing of the map).
bool SetupLibrary::SamePlace(const share::ShareSettings &first, const share::ShareSettings &second) {
    if (!first.target || !second.target) return !first.target && !second.target;
    if (first.target->id != second.target->id || first.targetShapeName != second.targetShapeName) return false;
    const auto placeOf = [](const share::ShareSettings &settings) {
        OptionSettings place;
        for (const auto &[key, value] : settings.target->settings) {
            if (PlaceSetting(key) && key != "minTimeMs" && key != "maxTimeMs" && key != "maxTimeMode" &&
                key != "targetTimeMs")
                place[key] = value;
        }
        return place;
    };
    return placeOf(first) == placeOf(second);
}

void SetupLibrary::capture() {
    saveTimer_.stop();
    Entry *const entry = find(editingId_);
    if (entry == nullptr || entry->builtIn || !editor_) return;
    entry->settings = editor_->shareSettings();
    // the place it came with is still on the map it was made on, whatever the tab's
    if (loadedPlace_ && SamePlace(loadedPlace_->settings, entry->settings)) {
        entry->settings.mapKey = loadedPlace_->mapKey;
        entry->settings.mapName = loadedPlace_->mapName;
    }
    entry->autorestart = AutoRestartOf(*editor_);
    const QString reason = UnsavableReason(entry->settings);
    if (!reason.isEmpty() && !unsavableSaid_)
        emit refused(tr("“%1” can't be saved as it is now, so what was saved before is kept. %2").arg(entry->name, reason));
    unsavableSaid_ = !reason.isEmpty();
    save();
    emit setupsChanged();
}

void SetupLibrary::stopEditing() {
    if (saveTimer_.isActive()) capture();
    if (!editor_) return;
    // the window lets go of the editor before it goes
    std::unique_ptr<SearchController> editor = std::move(editor_);
    std::unique_ptr<SetupStore> setup = std::move(editorSetup_);
    std::unique_ptr<Tas> tas = std::move(editorTas_);
    editingId_.clear();
    original_.reset();
    emit editingChanged();
    editor->requestShutdown();
    editor.reset();
}

void SetupLibrary::revert() {
    Entry *const entry = find(editingId_);
    if (entry == nullptr || entry->builtIn || !original_ || !editor_) return;
    saveTimer_.stop();
    *entry = *original_;
    save();
    emit setupsChanged();
    // its editor made again from it (a setup may hold only some parts)
    openEditor(*entry, editingTab_);
}

}  // namespace forevertas::app
