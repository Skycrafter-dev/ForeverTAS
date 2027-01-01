#include "app/local_option_discovery.h"

#include "app/search_configuration_model.h"
#include "input_timeline_time.h"
#include "searches/algorithm_registry.h"
#include "searches/setting_labels.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace forevertas::app {
namespace {

constexpr int kPassBudget=1024, kChoiceBudget=12;
constexpr qint64 kHorizonLimit=kMaximumSimulationHorizonMs;
bool SafeLabel(const QString &label) {
    return label.size()<=192 && !label.contains(u'\n') && !label.contains(u'\r') &&
           !label.contains(QChar::Null) && !label.contains(QChar::LineSeparator) &&
           !label.contains(QChar::ParagraphSeparator);
}
QString NormalName(const QString &s) { return s.simplified().toCaseFolded(); }
bool Named(const QString &wanted,const QString &id,const QString &label) {
    return wanted.isEmpty() || wanted==id || (!label.isEmpty() && NormalName(wanted)==NormalName(label));
}
bool KnownQueryKinds(const LocalOptionQuery &q) {
    switch (q.owner) {
    case LocalOptionOwner::Strategy:
    case LocalOptionOwner::Target:
    case LocalOptionOwner::ModifierPass: break;
    default: return false;
    }
    switch (q.field) {
    case LocalOptionField::All:
    case LocalOptionField::Named:
    case LocalOptionField::WindowStart:
    case LocalOptionField::WindowEnd:
    case LocalOptionField::WindowEndMode: break;
    default: return false;
    }
    if (!q.passEffect) return true;
    const auto &p=*q.passEffect;
    if (p.access!=ModifierAccess::Reads && p.access!=ModifierAccess::Writes) return false;
    switch (p.channel) {
    case ModifierChannel::Steering:
    case ModifierChannel::Accelerate:
    case ModifierChannel::Brake:
    case ModifierChannel::Gas: return true;
    default: return false;
    }
}
OptionSettings Options(const QVariantMap &current) {
    OptionSettings result;
    for (auto it=current.cbegin();it!=current.cend();++it)
        result.emplace(it.key().toStdString(),it.value().toString().toStdString());
    return result;
}

// Never echo free-form custom programs, shapes, paths or opaque strings
// into an assistant explanation. Registry keys and native labels are data,
// and small simple stored scalar tokens are shown as values, not commands.
bool OpaqueKey(const QString &key) {
    const auto name=key.toCaseFolded();
    return name.contains(QStringLiteral("script")) || name.contains(QStringLiteral("path")) ||
           name.contains(QStringLiteral("file")) || name.contains(QStringLiteral("command")) ||
           name==QLatin1String("polygon") || name==QLatin1String("gates") ||
           name==QLatin1String("triggers");
}
std::optional<QString> SmallScalar(const QString &key,const QVariant &value) {
    if (!value.isValid() || OpaqueKey(key)) return {};
    const auto s=value.toString();
    if (s.isEmpty() || s.size()>64) return {};
    for (const auto c:s) {
        const auto v=c.unicode();
        if (!((v>='a' && v<='z') || (v>='A' && v<='Z') ||
              (v>='0' && v<='9') || v=='_' || v=='+' || v=='-' || v=='.')) return {};
    }
    return s;
}
LocalOptionValueKind Meaning(const QString &key,LocalOptionOwner owner) {
    if (OpaqueKey(key)) return LocalOptionValueKind::Opaque;
    if (key==QLatin1String("maxTimeMode")) return LocalOptionValueKind::HorizonMode;
    if (owner==LocalOptionOwner::ModifierPass && IsInputTimelineTimeSetting(key.toStdString()))
        return LocalOptionValueKind::InputClockMs;
    if (owner==LocalOptionOwner::Target &&
        (key==QLatin1String("minTimeMs") || key==QLatin1String("maxTimeMs") || key==QLatin1String("targetTimeMs")))
        return LocalOptionValueKind::TargetClockMs;
    if (key==QLatin1String("radiusMs") || key==QLatin1String("maxTimeShiftMs") ||
        key==QLatin1String("steerMinHoldMs") || key==QLatin1String("steerMaxHoldMs") ||
        key==QLatin1String("accelerateMaxHoldMs") ||
        key==QLatin1String("brakeMaxHoldMs"))
        return LocalOptionValueKind::MillisecondDuration;
    if (key==QLatin1String("migrationSeconds")) return LocalOptionValueKind::SecondDuration;
    if (key==QLatin1String("autoPromoteBest") || key==QLatin1String("alignmentEnabled") ||
        key==QLatin1String("brakeEnabled") || key==QLatin1String("steerEnabled") ||
        key==QLatin1String("accelerateEnabled") || key==QLatin1String("toggleAccelerate") ||
        key==QLatin1String("toggleBrake")) return LocalOptionValueKind::Boolean;
    return LocalOptionValueKind::NativeScalar;
}

struct Owner {
    LocalOptionOwnerRef identity;
    OptionSettings defaults;
    QVariantMap configured;
};

template<typename Registration>
Owner FromRegistration(LocalOptionOwner kind,const Registration &reg,const QVariantMap &configured) {
    Owner r;
    r.identity.kind=kind;
    r.identity.id=QString::fromStdString(reg.id);
    r.identity.label=QString::fromStdString(reg.displayName);
    r.defaults=reg.defaultSettings;
    // SearchConfigurationModel owns this application-level end policy.
    if (kind!=LocalOptionOwner::Strategy && r.defaults.count("maxTimeMs"))
        r.defaults.emplace("maxTimeMode","fixed");
    r.configured=configured;
    return r;
}

void ReadValue(LocalOptionValue &value,const Owner &owner,const LocalOptionContext &context) {
    const auto key=value.key.toStdString();
    const auto native=owner.defaults.find(key);
    const auto saved=owner.configured.value(value.key);
    if (native!=owner.defaults.end())
        value.nativeDefault=SmallScalar(value.key,QString::fromStdString(native->second));
    value.configured=SmallScalar(value.key,saved);
    value.configuredPresent=saved.isValid();
    value.configuredWithheld=value.configuredPresent && !value.configured;
    if (value.kind==LocalOptionValueKind::Boolean && value.configured)
        value.configuredBool=ParseBoolean(value.configured->toStdString());
    const bool input=value.kind==LocalOptionValueKind::InputClockMs;
    if (!input && value.kind!=LocalOptionValueKind::TargetClockMs) return;

    value.windowState=LocalOptionWindowState::Invalid;
    // Use the same time-only helpers used by validation. Avoid loading
    // unrelated target strings or asserting that a validated search exists.
    OptionSettings window;
    for (const auto k : {"minTimeMs","maxTimeMs","maxTimeMode","targetTimeMs"}) {
        const auto config=owner.configured.value(QString::fromLatin1(k));
        if (config.isValid()) window.emplace(k,config.toString().toStdString());
    }
    const auto mode=window.find("maxTimeMode");
    const bool needsHorizon=key=="maxTimeMs" && mode!=window.end() && mode->second=="horizon";
    const auto horizon=context.horizonSimulationMs;
    constexpr auto tick=kInputTimelineTickDurationMs;
    const bool validHorizon=horizon && *horizon>=tick && *horizon<=kHorizonLimit &&
                            *horizon%tick==0;
    if (needsHorizon && !validHorizon) {
        value.windowState=LocalOptionWindowState::MissingHorizon;
        return;
    }
    auto resolved=ResolveHorizonWindowSettings(window,tick,validHorizon?*horizon:0,input);
    if (!resolved) {
        // The start can still be described if the horizon-ended upper
        // bound is unknown. A malformed mode, however, isn't valid time.
        if (key!="maxTimeMs" && mode!=window.end() && mode->second=="horizon" && !validHorizon) {
            window.erase("maxTimeMode");
            resolved=window;
        } else {
            return;
        }
    }
    const auto number=resolved->find(key);
    if (number==resolved->end()) return;
    const auto parsed=ParseSignedDecimal(number->second);
    if (!parsed || *parsed%tick!=0 || *parsed>kHorizonLimit) return;
    value.resolvedOwnerMs=*parsed;
    if (!input) {
        value.windowState=LocalOptionWindowState::Resolved;
        value.projectedSimulationMs=*parsed;
        return;
    }
    if (!validHorizon) {
        value.windowState=LocalOptionWindowState::MissingHorizon;
        return;
    }
    const auto clamped=ClampInputWindowToSimulationHorizon(*resolved,tick,*horizon);
    const auto used=clamped.find(key);
    if (used==clamped.end()) return;
    const auto executionInputMs=ParseSignedDecimal(used->second);
    if (!executionInputMs) return;
    value.clampedToHorizon=*executionInputMs!=*parsed;
    value.projectedSimulationMs=SimulationTimelineTimeFromUserTime(*executionInputMs,tick);
    if (value.projectedSimulationMs) value.windowState=LocalOptionWindowState::Resolved;
}

} // namespace

bool LocalOptionScope::operator==(const LocalOptionScope &other) const {
    return tabId==other.tabId && tasId==other.tasId && mapKey==other.mapKey && runId==other.runId &&
           setupRevision==other.setupRevision && baseRevision==other.baseRevision;
}

LocalOptionSnapshot ReadLocalOptionsFromModel(const SearchConfigurationModel &config,
                                              const LocalOptionContext &context) {
    return {context,config.searchAlgorithmId(),config.evaluationTargetId(),
            config.searchAlgorithmSettings(),config.evaluationTargetSettings(),config.modifierPasses()};
}

LocalOptionReply DiscoverLocalOptions(const LocalOptionSnapshot &snapshot,
                                      const LocalOptionQuery &query) {
    LocalOptionReply out;
    out.context=snapshot.context;
    const auto finish=[&](LocalOptionStatus status,const QString &why) {
        out.status=status;
        out.message=why;
        if (status!=LocalOptionStatus::Ok && status!=LocalOptionStatus::Ambiguous) {
            out.owner.reset();
            out.choices.clear();
            out.choiceCount=0;
            out.matchingKeys.clear();
            out.fields.clear();
        }
        return out;
    };
    if (snapshot.context.scope.tabId.isEmpty() || snapshot.context.scope.tasId.isEmpty())
        return finish(LocalOptionStatus::Unavailable,QStringLiteral("There is no active TAS setup to inspect."));
    if (query.expected && !(*query.expected==snapshot.context.scope))
        return finish(LocalOptionStatus::Stale,QStringLiteral("The tab, run, base or setup changed. Ask about the current setup again."));
    if (!KnownQueryKinds(query) || !SafeLabel(query.ownerIdOrLabel) || !SafeLabel(query.fieldName) ||
        ((query.field==LocalOptionField::Named)!=(!query.fieldName.isEmpty())) ||
        (query.owner!=LocalOptionOwner::ModifierPass && (query.oneBasedPass || query.passEffect)))
        return finish(LocalOptionStatus::Invalid,QStringLiteral("Use one explicit option owner and a valid field selector."));

    std::optional<Owner> owner;
    if (query.owner==LocalOptionOwner::Strategy) {
        const auto *r=FindSearchAlgorithm(snapshot.strategyId.toStdString());
        if (!r) return finish(LocalOptionStatus::Unavailable,QStringLiteral("The current search strategy is not registered."));
        owner=FromRegistration(query.owner,*r,snapshot.strategySettings);
    } else if (query.owner==LocalOptionOwner::Target) {
        const auto *r=FindEvaluationTarget(snapshot.targetId.toStdString());
        if (!r) return finish(LocalOptionStatus::Unavailable,QStringLiteral("The current target is not registered."));
        owner=FromRegistration(query.owner,*r,snapshot.targetSettings);
    } else {
        if (snapshot.passes.size()>kPassBudget)
            return finish(LocalOptionStatus::Unavailable,QStringLiteral("Too many passes to resolve as one local query."));
        if (query.oneBasedPass && (*query.oneBasedPass<1 || *query.oneBasedPass>snapshot.passes.size()))
            return finish(LocalOptionStatus::Missing,QStringLiteral("There is no such pass in this setup."));
        const auto first=query.oneBasedPass?*query.oneBasedPass-1:0;
        const auto end=query.oneBasedPass?*query.oneBasedPass:snapshot.passes.size();
        for (auto i=first;i<end;++i) {
            const auto pass=snapshot.passes.at(i).toMap();
            const auto raw=pass.value(QStringLiteral("id")).toString();
            const auto *r=FindModifier(raw.toStdString());
            if (!r) {
                if (query.oneBasedPass || query.passEffect || Named(query.ownerIdOrLabel,raw,{}))
                    return finish(LocalOptionStatus::Unavailable,QStringLiteral("A matching pass does not have known native metadata."));
                continue;
            }
            if (!Named(query.ownerIdOrLabel,QString::fromStdString(r->id),QString::fromStdString(r->displayName))) continue;
            const auto configured=pass.value(QStringLiteral("settings")).toMap();
            if (query.passEffect) {
                const auto accesses=r->accesses(Options(configured),query.passEffect->channel,query.passEffect->access);
                if (!accesses)
                    return finish(LocalOptionStatus::Unavailable,QStringLiteral("Cannot determine a pass's configured input access."));
                if (!*accesses) continue;
            }
            auto match=FromRegistration(query.owner,*r,configured);
            match.identity.oneBasedPass=i+1;
            match.identity.enabled=pass.value(QStringLiteral("enabled"),true).toBool();
            match.identity.linkedWindow=pass.value(QStringLiteral("chain")).toMap().value(QStringLiteral("linked")).toBool();
            ++out.choiceCount;
            if (out.choices.size()<kChoiceBudget) out.choices.push_back(match.identity);
            if (!owner) owner=std::move(match);
        }
        if (out.choiceCount>1)
            return finish(LocalOptionStatus::Ambiguous,QStringLiteral("Which pass? More than one current row matches."));
    }

    if (!owner || !Named(query.ownerIdOrLabel,owner->identity.id,owner->identity.label))
        return finish(LocalOptionStatus::Missing,QStringLiteral("No matching option owner in the requested active scope."));
    out.owner=owner->identity;
    const auto keyFor=[&]() -> QString {
        switch (query.field) {
        case LocalOptionField::WindowStart: return QStringLiteral("minTimeMs");
        case LocalOptionField::WindowEnd: return QStringLiteral("maxTimeMs");
        case LocalOptionField::WindowEndMode: return QStringLiteral("maxTimeMode");
        default: return {};
        }
    };
    for (const auto &setting:owner->defaults) {
        LocalOptionValue value;
        value.key=QString::fromStdString(setting.first);
        value.label=QString::fromStdString(SettingLabel(owner->identity.id.toStdString(),setting.first));
        if (value.key==QLatin1String("maxTimeMode") && value.label.isEmpty())
            value.label=QStringLiteral("Maximum time mode");
        if (query.field==LocalOptionField::Named && !Named(query.fieldName,value.key,value.label)) continue;
        if (const auto key=keyFor(); !key.isEmpty() && key!=value.key) continue;
        value.kind=Meaning(value.key,query.owner);
        ReadValue(value,*owner,snapshot.context);
        out.matchingKeys.push_back(value.key);
        out.fields.push_back(std::move(value));
    }
    if (out.fields.empty())
        return finish(LocalOptionStatus::Missing,QStringLiteral("That field is not registered on the selected owner."));
    if (query.field==LocalOptionField::Named && out.fields.size()>1) {
        out.fields.clear();
        return finish(LocalOptionStatus::Ambiguous,QStringLiteral("Which option? More than one native field has that name."));
    }
    return finish(LocalOptionStatus::Ok,QStringLiteral("Read current registered settings; no change was made."));
}

} // namespace forevertas::app
