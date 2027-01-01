#include "app/action_surface.h"
#include "searches/release_search_features.h"

#include "app/app_preferences.h"
#include "app/app_settings.h"
#include "app/attempt_preview.h"
#include "app/condition_browser.h"
#include "app/cuboid_target_model.h"
#include "app/custom_volume_target_model.h"
#include "app/dock_layout.h"
#include "app/edit_history.h"
#include "app/guided_run.h"
#include "app/help_catalog.h"
#include "app/history_model.h"
#include "app/manual_catalog.h"
#include "app/mcp_protocol.h"
#include "app/pose_target_model.h"
#include "app/remote/remote_search.h"
#include "app/remote/together_session.h"
#include "app/result_table.h"
#include "app/script_bank.h"
#include "app/search_controller.h"
#include "app/setup_library.h"
#include "app/share_codes.h"
#include "app/tab_manager.h"
#include "app/tab_session.h"
#include "app/tas.h"
#include "app/tas_library.h"
#include "app/together_link.h"
#include "viewer/gamepad_input.h"
#include "viewer/race_controls.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/simulation_debugger_model.h"
#include "viewer/video_export_controller.h"
#include "viewer/visual_layers.h"
#include "viewer/whiteboard_model.h"

#include <QCryptographicHash>
#include <QHash>
#include <QJsonDocument>
#include <QMetaEnum>
#include <QMetaMethod>
#include <QMetaProperty>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

namespace forevertas::app {
namespace {

using A = LocalAction;

// ---------------------------------------------------------------------------
// Reviewed lists. Change them with care: they decide what a voice module or an
// MCP client can ask the app to do.

// Controllers whose public invokables and writable properties are capabilities.
// scope "tab": the shown tab's instance; "app": the window's one instance.
QList<SurfaceObject> kObjects{
    {"viewer", &viewer::RaceViewerController::staticMetaObject, "tab"},
    {"race", &viewer::RaceControls::staticMetaObject, "tab"},
    {"layers", &viewer::VisualLayers::staticMetaObject, "tab"},
    {"whiteboard", &viewer::WhiteboardModel::staticMetaObject, "tab"},
    {"debugger", &viewer::SimulationDebuggerModel::staticMetaObject, "tab"},
    {"video", &viewer::VideoExportController::staticMetaObject, "tab"},
    {"search", &SearchController::staticMetaObject, "tab"},
    {"results", &ResultTableModel::staticMetaObject, "tab"},
    {"volume_target", &CustomVolumeTargetModel::staticMetaObject, "tab"},
    {"pose_target", &PoseTargetModel::staticMetaObject, "tab"},
    {"box_targets", &CuboidTargetModel::staticMetaObject, "tab"},
    {"attempts", &AttemptPreview::staticMetaObject, "tab"},
    {"edits", &EditHistory::staticMetaObject, "tab"},
    {"tab", &TabSession::staticMetaObject, "tab"},
    {"tas", &Tas::staticMetaObject, "tab"},
    {"tabs", &TabManager::staticMetaObject, "app"},
    {"layout", &DockLayoutModel::staticMetaObject, "app"},
    {"preferences", &AppPreferences::staticMetaObject, "app"},
    {"settings", &AppSettings::staticMetaObject, "app"},
    {"history", &HistoryModel::staticMetaObject, "app"},
    {"history_searches", &HistorySearchesModel::staticMetaObject, "app"},
    {"setups", &SetupLibrary::staticMetaObject, "app"},
    {"share", &ShareCodes::staticMetaObject, "app"},
    {"scripts", &ScriptBank::staticMetaObject, "app"},
    {"tases", &TasLibrary::staticMetaObject, "app"},
    {"conditions", &ConditionBrowser::staticMetaObject, "app"},
    {"guide", &GuidedRun::staticMetaObject, "app"},
    {"help", &HelpCatalog::staticMetaObject, "app"},
    {"manual", &ManualCatalog::staticMetaObject, "app"},
    {"gamepad", &viewer::GamepadInput::staticMetaObject, "app"},
    {"together", &TogetherLink::staticMetaObject, "app"},
    {"together_session", &remote::TogetherSession::staticMetaObject, "app"},
    {"remote", &remote::RemoteSearch::staticMetaObject, "app"},
};

// QObject classes with invokables or writable properties that are not
// capabilities at all (tools/action_surface_audit.py checks that every such
// class in src/app and src/viewer is either in kObjects or here).
const QList<Exclusion> kDeniedClasses{
    {"LocalControl", "the voice front end itself: a module answers it, it never drives it"},
    {"LocalVoice", "the microphone and speech recognizer: started and stopped by the user's own push-to-talk"},
    {"VoiceModules", "which voice module is used is the user's own choice in Preferences, never a module's"},
    {"McpBridge", "turns the MCP socket on and off; a module or client never opens a control channel"},
    {"ShutdownController", "closes or kills ForeverTAS; only the window's own close does that"},
    {"ScriptEditor", "on-screen text editor item: its methods serve typing, selection and drawing"},
    {"RenderModuleView", "on-screen In-game item: frames, pointer and focus handling"},
    {"WindowTrackItem", "on-screen item: drawing and pointer handling"},
    {"ManualDiagram", "on-screen item: drawing of a manual figure"},
    {"ModuleRunPreview", "on-screen item: drawing of a run preview"},
    {"AngleDialItem", "on-screen item: drawing and pointer handling"},
    {"RaceOverviewItem", "on-screen item: drawing and pointer handling"},
    {"RaceTimelineItem", "on-screen item: drawing and pointer handling"},
    {"WheelPickerItem", "on-screen item: drawing and pointer handling"},
    {"WhiteboardCanvasItem", "on-screen item: drawing and pointer handling (the drawing itself is whiteboard.*)"},
    {"PanelWheelRedirector", "on-screen helper: routes mouse-wheel events between panels"},
    {"Density", "on-screen helper: spacing of the layout (attached property)"},
    {"DockDefaults", "the window's built-in panel arrangement, applied at start (changing panels is layout.*)"},
    {"FlatMap", "the In-game map data the view loads for the shown map (opening maps is viewer.* / tab.*)"},
    {"TargetReadout", "formats a target's values for the screen; no effect"},
    {"ResultFormat", "formats result values for the screen; no effect"},
    {"HistoryFormat", "formats History values for the screen; no effect"},
    {"DurationDisplay", "formats durations for the screen; no effect"},
    {"SteeringDisplay", "formats steering values for the screen; no effect"},
    {"NumberDisplay", "formats numbers for the screen; no effect"},
    {"KeyedListModel", "base class of the History lists (their members are history.* and history_searches.*)"},
    {"TogetherListModel", "a list the window reads (its content reaches a module as context)"},
    {"TasListModel", "a list the window reads (its content reaches a module as context)"},
};

// Members of kObjects that are not capabilities.
const QList<Exclusion> kDeniedMembers{
    {"TogetherLink::start", "shares this computer's TAS work with other people: only by the user's own click"},
    {"TogetherLink::join", "connects to other people's computers: only by the user's own click"},
    {"TogetherLink::closeForEveryone", "ends a shared session for other people"},
    {"TogetherLink::copyInvite", "puts an invite to this computer's session on the clipboard"},
    {"TogetherLink::setPosition", "follow-me camera sync, driven by the view itself"},
    {"TogetherLink::publishNow", "network housekeeping of a shared session"},
    {"RemoteSearch::setOpen", "opens this computer to remote searches: only by the user's own click"},
    {"RemoteSearch::createGroup", "creates a network group: only by the user's own click"},
    {"RemoteSearch::joinGroup", "connects to other people's computers: only by the user's own click"},
    {"RemoteSearch::newInvite", "makes an invite to this computer"},
    {"RemoteSearch::setLending", "lends this computer's GPU or CPU to other people"},
    {"RemoteSearch::setLendGpu", "lends this computer's GPU to other people"},
    {"RemoteSearch::setLendCpuThreads", "lends this computer's CPU to other people"},
    {"RemoteSearch::setMemberName", "the name other people see"},
    {"RemoteSearch::hidden", "masks invite codes for the screen"},
    {"RemoteSearch::copyText", "puts arbitrary text on the clipboard"},
    {"TogetherLink::copyText", "puts arbitrary text on the clipboard"},
    {"DiagnosticsLogs::note", "writes arbitrary text into the log"},
    {"UpdateController::downloadAndInstall", "installs a new ForeverTAS: only by the user's own click"},
    {"VoiceModelInstaller::accept", "the speech model download needs the user's own consent"},
    {"AppPreferences::voiceRunClearCommands", "whether voice and typed commands run without a card first: only by the user's own choice"},
    {"AppPreferences::setVoiceRunClearCommands", "whether voice and typed commands run without a card first: only by the user's own choice"},
#include "app/action_surface_denied.inc"
};

// Hand classification of members: safety, undo. Members not listed here ask
// for confirmation (review) and have no undo.
struct Policy {
    LocalEffect safety;
    const char *undo;
};
const QHash<QString, Policy> &Reviewed();

// ---------------------------------------------------------------------------

QString Snake(const QByteArray &name) {
    QString out;
    for (const char c : name) {
        if (c >= 'A' && c <= 'Z') {
            if (!out.isEmpty() && !out.endsWith(u'_')) out += u'_';
            out += QChar(c - 'A' + 'a');
        } else {
            out += QChar::fromLatin1(c);
        }
    }
    return out;
}

QString ShortClass(const QMetaObject *meta) {
    const QString name = QString::fromLatin1(meta->className());
    return name.mid(name.lastIndexOf(u':') + 1);
}

// A parameter as a capability argument, or the reason it cannot be one.
std::optional<SurfaceArg> ArgFor(const QMetaType &type, const QByteArray &rawName, QString *why,
                                 const QByteArray &meaning = {}) {
    SurfaceArg a;
    a.name = rawName.isEmpty() ? QStringLiteral("value") : Snake(rawName);
    const QByteArray &named = meaning.isEmpty() ? rawName : meaning;
    static const QRegularExpression fileName(QStringLiteral("(path|file|folder|directory|url|dir)$"),
                                             QRegularExpression::CaseInsensitiveOption);
    if (type.flags() & QMetaType::IsEnumeration) {
        const QMetaObject *scope = type.metaObject();
        const QByteArray enumName = QByteArray(type.name()).mid(QByteArray(type.name()).lastIndexOf(':') + 1);
        if (scope) {
            const int index = scope->indexOfEnumerator(enumName.constData());
            if (index >= 0) {
                const QMetaEnum e = scope->enumerator(index);
                a.type = QStringLiteral("enum");
                for (int i = 0; i < e.keyCount(); ++i) a.values.append(QString::fromLatin1(e.key(i)));
                return a;
            }
        }
        *why = QStringLiteral("an enumeration Qt does not describe");
        return std::nullopt;
    }
    switch (type.id()) {
    case QMetaType::Bool: a.type = QStringLiteral("bool"); return a;
    case QMetaType::Int: case QMetaType::Long: case QMetaType::LongLong: case QMetaType::Short:
        a.type = QStringLiteral("integer"); return a;
    case QMetaType::UInt: case QMetaType::ULong: case QMetaType::ULongLong: case QMetaType::UShort:
        a.type = QStringLiteral("integer"); a.min = 0; return a;
    case QMetaType::Double: case QMetaType::Float: a.type = QStringLiteral("number"); return a;
    case QMetaType::QString:
        if (fileName.match(QString::fromLatin1(named)).hasMatch()) {
            *why = QStringLiteral("names a file, folder or address: only the user picks those");
            return std::nullopt;
        }
        a.type = QStringLiteral("string");
        return a;
    case QMetaType::QUrl:
        *why = QStringLiteral("names a file, folder or address: only the user picks those");
        return std::nullopt;
    case QMetaType::QPointF: case QMetaType::QPoint: case QMetaType::QRectF: case QMetaType::QRect:
    case QMetaType::QSizeF: case QMetaType::QSize: case QMetaType::QColor:
        *why = QStringLiteral("screen geometry or colour from the window's own pointer handling");
        return std::nullopt;
    default:
        *why = QStringLiteral("takes a %1 (a structured value or an object): not expressible as typed arguments")
                       .arg(QString::fromLatin1(type.name()));
        return std::nullopt;
    }
}

struct Built {
    QList<Capability> capabilities;
    QList<Exclusion> exclusions;
    QList<ContextValue> context;
};

void AddMembers(const SurfaceObject &object, Built &out) {
    const QMetaObject *meta = object.meta;
    const QString cls = ShortClass(meta);
    QSet<QString> denied;
    for (const auto &d : kDeniedMembers)
        if (d.what.startsWith(cls + QStringLiteral("::"))) denied.insert(d.what.mid(cls.size() + 2));

    // Methods: the full form of each (default arguments make Qt add "cloned"
    // shorter forms; their extra parameters are optional).
    QHash<QByteArray, int> fewest;
    for (int i = meta->methodOffset(); i < meta->methodCount(); ++i) {
        const QMetaMethod m = meta->method(i);
        if (m.access() != QMetaMethod::Public) continue;
        if (m.methodType() != QMetaMethod::Method && m.methodType() != QMetaMethod::Slot) continue;
        const int n = m.parameterCount();
        fewest[m.name()] = fewest.contains(m.name()) ? std::min(fewest[m.name()], n) : n;
    }
    QHash<QString, int> used;
    for (int i = meta->methodOffset(); i < meta->methodCount(); ++i) {
        const QMetaMethod m = meta->method(i);
        if (m.access() != QMetaMethod::Public || (m.attributes() & QMetaMethod::Cloned)) continue;
        if (m.methodType() != QMetaMethod::Method && m.methodType() != QMetaMethod::Slot) continue;
        const QString member = QString::fromLatin1(m.name());
        if (member.startsWith(QLatin1String("_q_"))) continue;
        if (denied.contains(member)) continue;
        Capability c;
        c.kind = CapabilityKind::Member;
        c.object = QString::fromLatin1(object.name);
        c.scope = QString::fromLatin1(object.scope);
        c.member = member;
        c.result = m.returnMetaType().id() == QMetaType::Void ? QString() : QString::fromLatin1(m.typeName());
        if (c.result.contains(u'*') || c.result.startsWith(QLatin1String("std::")) || c.result.startsWith(QLatin1String("QQuick"))) {
            out.exclusions.append({cls + QStringLiteral("::") + member,
                                   QStringLiteral("returns an object or an internal value (%1), not data").arg(c.result)});
            continue;
        }
        c.name = QStringLiteral("app.") + c.object + u'.' + Snake(m.name());
        if (used[c.name]++) c.name += QStringLiteral("_%1").arg(m.parameterCount());
        QString why;
        const auto names = m.parameterNames();
        for (int p = 0; p < m.parameterCount() && why.isEmpty(); ++p) {
            // A setter's "value" means what the setter names (setPacksDirectory(value)).
            const QByteArray meaning = names.value(p) == "value" ? m.name() : names.value(p);
            if (auto arg = ArgFor(m.parameterMetaType(p), names.value(p), &why, meaning)) {
                arg->required = p < fewest.value(m.name());
                c.args.append(*arg);
            }
        }
        if (!why.isEmpty()) {
            out.exclusions.append({cls + QStringLiteral("::") + member, why});
            continue;
        }
        out.capabilities.append(c);
    }
    // Writable properties: <object>.set_<property>(value).
    for (int i = meta->propertyOffset(); i < meta->propertyCount(); ++i) {
        const QMetaProperty p = meta->property(i);
        const QString setter = QStringLiteral("set") + QString::fromLatin1(p.name()).left(1).toUpper() +
                               QString::fromLatin1(p.name()).mid(1);
        const QString contextName = QString::fromLatin1(object.name) + u'.' + Snake(p.name());
        QString why;
        const auto arg = ArgFor(p.metaType(), QByteArray("value"), &why, QByteArray(p.name()));
        if (arg && p.isReadable())
            out.context.append(ContextValue{contextName, arg->type == QLatin1String("enum") ? QStringLiteral("string") : arg->type, {}});
        if (!p.isWritable() || p.isConstant()) continue;
        if (denied.contains(QString::fromLatin1(p.name())) || denied.contains(setter)) continue;
        if (!arg) {
            out.exclusions.append({cls + QStringLiteral("::") + QString::fromLatin1(p.name()), why});
            continue;
        }
        Capability c;
        c.kind = CapabilityKind::Member;
        c.object = QString::fromLatin1(object.name);
        c.scope = QString::fromLatin1(object.scope);
        c.member = QString::fromLatin1(p.name());
        c.property = true;
        c.name = QStringLiteral("app.") + c.object + QStringLiteral(".set_") + Snake(p.name());
        if (used.contains(c.name)) continue;  // its setter is also an invokable: listed once, as the method
        c.args.append(*arg);
        c.context.append(contextName);
        out.capabilities.append(c);
    }
}

QString UndoForAction(A action) {
    switch (LocalActionEffect(action)) {
    case LocalEffect::Read: case LocalEffect::View: case LocalEffect::Create: return QStringLiteral("none");
    default: break;
    }
    switch (action) {
    case A::PassDisable: case A::PassEnable: case A::PassWindow: case A::ExportBest: return QStringLiteral("own");
    case A::PassUndo: case A::UndoVoiceEdit: case A::RedoVoiceEdit: case A::UndoExport: case A::UndoBase:
    case A::Start: case A::Stop: case A::EvaluateBase: case A::CancelEvaluation:
    case A::AttemptAlert: case A::RemoveAttemptAlert: case A::TabClose: case A::TasOpen: case A::ResetLayout:
        return QStringLiteral("none");
    default: return QStringLiteral("step");
    }
}

SurfaceArg Number(const char *name, std::optional<double> min = std::nullopt, bool required = true) {
    return SurfaceArg{QString::fromLatin1(name), QStringLiteral("number"), required, min, std::nullopt, {}, {}};
}

Built Build() {
    Built out;
    for (const auto &object : kObjects) AddMembers(object, out);
    for (auto &c : out.capabilities) {
        const auto key = ShortClass([&] {
            for (const auto &o : kObjects) if (QLatin1String(o.name) == c.object) return o.meta;
            return kObjects.first().meta;
        }()) + QStringLiteral("::") + c.member;
        if (const auto it = Reviewed().constFind(key); it != Reviewed().cend()) {
            c.safety = it->safety;
            c.undo = QString::fromLatin1(it->undo);
        } else {
            c.safety = LocalEffect::Review;
            c.undo = QStringLiteral("none");
            c.reviewed = false;
        }
    }
    for (int i = 0; i <= static_cast<int>(A::UndoExport); ++i) {
        const auto action = static_cast<A>(i);
        Capability c;
        c.kind = CapabilityKind::Action;
        c.name = QString::fromLatin1(LocalActionId(action));
        c.safety = LocalActionEffect(action);
        c.undo = UndoForAction(action);
        c.argsEncoding = QStringLiteral("local_voice_codec/1");
        c.action = action;
        out.capabilities.append(c);
    }
    {
        // A composed speed search (LocalSearchPlan): today's prepareComposed path.
        Capability c;
        c.kind = CapabilityKind::Action;
        c.name = QStringLiteral("search.apply_plan");
        c.safety = LocalEffect::Review;
        c.undo = QStringLiteral("none");
        c.argsEncoding = QStringLiteral("local_voice_codec/1");
        out.capabilities.append(c);
        // Same typed arguments; unlike the legacy plan this must never
        // change strategy. The live controller enforces the precondition.
        c.name = QStringLiteral("search.apply_plan_if_basic_v1");
        out.capabilities.append(c);
    }
    const auto setup = [&](const char *name, QList<SurfaceArg> args, QStringList context) {
        Capability c;
        c.kind = CapabilityKind::Setup;
        c.name = QString::fromLatin1(name);
        c.safety = LocalEffect::Undoable;
        c.undo = QStringLiteral("step");
        c.args = std::move(args);
        c.context = std::move(context);
        out.capabilities.append(c);
    };
    const auto enumeration = [](const char *name, QStringList values) {
        return SurfaceArg{QString::fromLatin1(name),QStringLiteral("enum"),true,{},{},std::move(values),{}};
    };
    const auto meters = [](const char *name, double limit) {
        auto a=Number(name,-limit,false);a.max=limit;return a;
    };
    const auto geometryArgs = [&](double worldLimit) {
        return QList<SurfaceArg>{enumeration("frame",{"world","car"}),meters("x_m",worldLimit),meters("y_m",worldLimit),
            meters("z_m",worldLimit),meters("ahead_m",2000),meters("left_m",2000),meters("up_m",2000)};
    };
    setup("setup.point_place_v1",geometryArgs(1000000),{"viewer.loaded","viewer.time_ms"});
    auto translationArgs=geometryArgs(2000);
    auto targetKind=enumeration("target_kind",{"point","box"});targetKind.required=false;
    translationArgs.append(targetKind);
    setup("setup.target_translate_v1",translationArgs,{"viewer.time_ms"});
    auto radialMeters=Number("distance_m",0.0001);radialMeters.max=2000;
    setup("setup.target_radial_v1",{enumeration("direction",{"closer","further"}),radialMeters},{"viewer.loaded","viewer.time_ms"});
    setup("setup.target_resize_v1",{enumeration("mode",{"add","set"}),meters("length_m",2000),meters("width_m",2000),meters("height_m",2000)},{"viewer.time_ms"});
    setup("setup.box_target", {}, {});
    setup("setup.box_place", {Number("ahead_m"), Number("left_m", std::nullopt, false), Number("up_m", std::nullopt, false)},
          {QStringLiteral("viewer.loaded"), QStringLiteral("viewer.time_ms")});
    setup("setup.box_size", {Number("length_m", 0.01), Number("width_m", 0.01), Number("height_m", 0.01, false)}, {});
    setup("setup.input_window",
          {SurfaceArg{QStringLiteral("from_ms"), QStringLiteral("time_ms"), true, 0, std::nullopt, {}, {}},
           SurfaceArg{QStringLiteral("to_ms"), QStringLiteral("time_ms"), true, 0, std::nullopt, {}, {}}},
          {QStringLiteral("viewer.duration_ms")});
    setup("setup.distance_to_finish_v1",
          {SurfaceArg{QStringLiteral("at_ms"),QStringLiteral("time_ms"),true,10,36000000,{}, {}}},
          {QStringLiteral("viewer.loaded")});
    setup("setup.gpu_basic_v1", {enumeration("backend", {"cuda", "hip"})}, {QStringLiteral("local_gpu_setter_v1")});
    // A Basic strategy step is not itself a launch. The runner requires an
    // adjacent search.start in the same closed program.
    setup("setup.basic_start_v1", {}, {QStringLiteral("viewer.loaded")});
    setup("setup.distance_to_finish_configure_v1",
          {SurfaceArg{QStringLiteral("at_ms"),QStringLiteral("time_ms"),true,10,36000000,{},{}},
           SurfaceArg{QStringLiteral("basic"),QStringLiteral("bool"),true,{},{},{},{}}},
          {QStringLiteral("viewer.loaded")});
    setup("setup.condition", {SurfaceArg{QStringLiteral("expr"), QStringLiteral("expr"), true, {}, {}, {}, {}}}, {});
    const auto integer = [](const char *name, int min, int max, bool required = true) {
        return SurfaceArg{QString::fromLatin1(name), QStringLiteral("integer"), required, min, max, {}, {}};
    };
    setup("setup.velocity_hold_v1", {enumeration("kind", {"speed"}), integer("ticks", 1, 16)}, {});
    setup("setup.steering_hold_v1", {integer("pass_number", 1, 128), integer("minimum_ms", 0, 10000, false),
                                  integer("maximum_ms", 0, 10000, false)}, {});
    setup("setup.trigger_weight_v1", {integer("speed_percent", 0, 100)}, {});
    setup("setup.anti_trigger_v1", {integer("box_number", 1, 128), integer("from_ms", 0, 36000000),
                                  integer("to_ms", 10, 36000000)}, {});
    setup("setup.pose_secondary_v1", {enumeration("goal", {"speed","time"})}, {});
    if (release_search::kLastImprovementCar)
        setup("setup.last_improvement_condition_v1",
              {SurfaceArg{QStringLiteral("expr"), QStringLiteral("expr"), true, {}, {}, {}, {}}}, {});
    setup("setup.trajectory_tail_v1", {integer("tail_ms", 0, AppPreferences::kMaxTrajectoryTailMs)}, {});
    const SurfaceArg graphicsEnabled{QStringLiteral("enabled"), QStringLiteral("bool"), true, {}, {}, {}, {}};
    setup("setup.ingame_wireframe_v1", {graphicsEnabled}, {QStringLiteral("ingame_wireframe_ready_v1")});
    setup("setup.simplified_real_car_v1", {graphicsEnabled}, {QStringLiteral("simplified_real_car_ready_v1")});
    setup("setup.comparison_inputs_v1", {SurfaceArg{QStringLiteral("source_id"), QStringLiteral("ref"), true, {}, {}, {},
                 QStringLiteral("comparison_input_sources_v1")}}, {QStringLiteral("comparison_input_sources_v1")});
    setup("setup.comparison_offset_v1", {integer("offset_ms", -36000000, 36000000)}, {QStringLiteral("viewer.loaded")});
    setup("setup.comparison_shift_v1", {integer("delta_ms", -36000000, 36000000)}, {QStringLiteral("viewer.loaded")});
    setup("setup.checkpoint_collision_distance_v1",
          {enumeration("relation", {"lt","lte","gt","gte"}), integer("millimetres", 0, 10000000),
           integer("checkpoint", 0, 1023, false)}, {QStringLiteral("viewer.loaded")});
    setup("setup.race_goal_v1", {enumeration("goal", {"stunt-points"})},
          {QStringLiteral("race_goal_choices_v1")});
    setup("setup.search_controls_panel_v1", {enumeration("operation", {"show","hide"})},
          {QStringLiteral("search_controls_panel_ready_v1")});

    // Context lists a module resolves names against (voice-interface 4).
    const QList<ContextValue> lists{
        {QStringLiteral("comparison_input_sources_v1"), QStringLiteral("list"),
         QJsonObject{{QStringLiteral("id"),QStringLiteral("string")},{QStringLiteral("kind"),QStringLiteral("string")},
                     {QStringLiteral("name"),QStringLiteral("string")}}},
        {QStringLiteral("tabs"), QStringLiteral("list"),
         QJsonObject{{QStringLiteral("id"), QStringLiteral("string")}, {QStringLiteral("name"), QStringLiteral("string")},
                     {QStringLiteral("index"), QStringLiteral("integer")}, {QStringLiteral("shown"), QStringLiteral("bool")}}},
        {QStringLiteral("setups"), QStringLiteral("list"),
         QJsonObject{{QStringLiteral("id"), QStringLiteral("string")}, {QStringLiteral("name"), QStringLiteral("string")}}},
        {QStringLiteral("triggers"), QStringLiteral("list"),
         QJsonObject{{QStringLiteral("id"), QStringLiteral("string")}, {QStringLiteral("name"), QStringLiteral("string")}}},
        {QStringLiteral("viewer.loaded"), QStringLiteral("bool"), {}},
        {QStringLiteral("viewer.time_ms"), QStringLiteral("time_ms"), {}},
        {QStringLiteral("viewer.duration_ms"), QStringLiteral("time_ms"), {}},
        {QStringLiteral("local_gpu_setter_v1"), QStringLiteral("object"),
         QJsonObject{{QStringLiteral("available"), QStringLiteral("array<string>")},
                     {QStringLiteral("selected"), QStringLiteral("string|null")},
                     {QStringLiteral("editable"), QStringLiteral("bool")}}},
        {QStringLiteral("choice_reply_readings_v1"), QStringLiteral("bool"), {}},
        {QStringLiteral("search_controls_panel_ready_v1"), QStringLiteral("bool"), {}},
        {QStringLiteral("ingame_wireframe_ready_v1"), QStringLiteral("bool"), {}},
        {QStringLiteral("simplified_real_car_ready_v1"), QStringLiteral("bool"), {}},
        {QStringLiteral("condition_search_windows_v1"), QStringLiteral("bool"), {}},
        {QStringLiteral("race_goal_choices_v1"), QStringLiteral("object"),
         QJsonObject{{QStringLiteral("available"), QStringLiteral("array<string>")},
                     {QStringLiteral("selected"), QStringLiteral("string")},
                     {QStringLiteral("editable"), QStringLiteral("bool")}}},
    };
    QSet<QString> names;
    for (const auto &v : out.context) names.insert(v.name);
    for (const auto &v : lists)
        if (!names.contains(v.name)) out.context.prepend(v);
    // Builds without the speech SDK do not register this optional object.
    // Explain the missing surface in that configuration; don't expose the
    // installer, and don't mislabel a registered installer as missing.
    bool hasVoiceModelInstaller = false;
    for (const auto &object : kObjects)
        if (ShortClass(object.meta) == QLatin1String("VoiceModelInstaller")) hasVoiceModelInstaller = true;
    if (!hasVoiceModelInstaller)
        out.exclusions.append({QStringLiteral("VoiceModelInstaller"), QStringLiteral("local speech installer is not built")});
    for (const auto &d : kDeniedClasses) out.exclusions.prepend(d);
    for (const auto &d : kDeniedMembers) out.exclusions.append(d);
    return out;
}

const Built &Surface() {
    static const Built built = Build();
    return built;
}

QJsonObject ArgJson(const SurfaceArg &a) {
    QJsonObject o{{QStringLiteral("name"), a.name}, {QStringLiteral("type"), a.type},
                  {QStringLiteral("required"), a.required}};
    if (a.min) o.insert(QStringLiteral("min"), *a.min);
    if (a.max) o.insert(QStringLiteral("max"), *a.max);
    if (!a.values.isEmpty()) o.insert(QStringLiteral("values"), QJsonArray::fromStringList(a.values));
    if (!a.of.isEmpty()) o.insert(QStringLiteral("of"), a.of);
    return o;
}

}  // namespace

QString SafetyName(LocalEffect effect) {
    switch (effect) {
    case LocalEffect::Read: return QStringLiteral("read");
    case LocalEffect::View: return QStringLiteral("view");
    case LocalEffect::Undoable: return QStringLiteral("undoable");
    case LocalEffect::Review: return QStringLiteral("review");
    case LocalEffect::Create: return QStringLiteral("create");
    }
    return {};
}

QString KindName(CapabilityKind kind) {
    switch (kind) {
    case CapabilityKind::Member: return QStringLiteral("member");
    case CapabilityKind::Action: return QStringLiteral("action");
    case CapabilityKind::Setup: return QStringLiteral("setup");
    }
    return {};
}

const QList<SurfaceObject> &SurfaceObjects() { return kObjects; }

void AddSurfaceObjects(const QList<SurfaceObject> &objects) { kObjects += objects; }
const QList<Capability> &ActionSurface() { return Surface().capabilities; }
const QList<Exclusion> &SurfaceExclusions() { return Surface().exclusions; }
const QList<ContextValue> &SurfaceContext() { return Surface().context; }

const Capability *FindCapability(const QString &name) {
    static const QHash<QString, const Capability *> index = [] {
        QHash<QString, const Capability *> out;
        for (const auto &c : ActionSurface()) out.insert(c.name, &c);
        return out;
    }();
    return index.value(name, nullptr);
}

QJsonArray CapabilitiesJson() {
    QJsonArray out;
    for (const auto &c : ActionSurface()) {
        QJsonArray args;
        for (const auto &a : c.args) args.append(ArgJson(a));
        QJsonObject o{{QStringLiteral("name"), c.name}, {QStringLiteral("kind"), KindName(c.kind)},
                      {QStringLiteral("safety"), SafetyName(c.safety)}, {QStringLiteral("undo"), c.undo},
                      {QStringLiteral("args"), args}, {QStringLiteral("context"), QJsonArray::fromStringList(c.context)}};
        if (c.argsPending) o.insert(QStringLiteral("args_pending"), true);
        if (!c.argsEncoding.isEmpty()) o.insert(QStringLiteral("args_encoding"), c.argsEncoding);
        if (c.kind == CapabilityKind::Member) {
            o.insert(QStringLiteral("scope"), c.scope);
            o.insert(QStringLiteral("reviewed"), c.reviewed);
            if (!c.result.isEmpty()) o.insert(QStringLiteral("returns"), c.result);
        }
        out.append(o);
    }
    return out;
}

QString SurfaceHash() {
    static const QString hash = QString::fromLatin1(
            QCryptographicHash::hash(QJsonDocument(CapabilitiesJson()).toJson(QJsonDocument::Compact),
                                     QCryptographicHash::Sha256)
                    .toHex());
    return hash;
}

QJsonObject CapabilitiesDocument(const QString &appVersion) {
    QJsonArray context, excluded, objects;
    for (const auto &v : SurfaceContext()) {
        QJsonObject o{{QStringLiteral("name"), v.name}, {QStringLiteral("type"), v.type}};
        if (!v.item.isEmpty()) o.insert(QStringLiteral("item"), v.item);
        context.append(o);
    }
    for (const auto &e : SurfaceExclusions())
        excluded.append(QJsonObject{{QStringLiteral("what"), e.what}, {QStringLiteral("reason"), e.reason}});
    for (const auto &o : kObjects)
        objects.append(QJsonObject{{QStringLiteral("name"), QString::fromLatin1(o.name)},
                                   {QStringLiteral("class"), ShortClass(o.meta)},
                                   {QStringLiteral("scope"), QString::fromLatin1(o.scope)}});
    return QJsonObject{{QStringLiteral("schema"), QStringLiteral("forevertas.capabilities/1")},
                       {QStringLiteral("app_version"), appVersion},
                       {QStringLiteral("interface"), kVoiceInterface},
                       {QStringLiteral("min_interface"), kVoiceInterface},
                       {QStringLiteral("surface"), SurfaceHash()},
                       {QStringLiteral("capabilities"), CapabilitiesJson()},
                       {QStringLiteral("context"), context},
                       {QStringLiteral("objects"), objects},
                       {QStringLiteral("excluded"), excluded},
                       {QStringLiteral("mcp_tools"), McpToolCatalog()}};
}

const VoiceAnswerRules &AppAnswerRules() {
    static const VoiceAnswerRules rules(CapabilitiesDocument(QString()));
    return rules;
}

bool ExportCapabilities(const QString &path, const QString &appVersion, QString *problem) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (problem) *problem = file.errorString();
        return false;
    }
    file.write(QJsonDocument(CapabilitiesDocument(appVersion)).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (problem) *problem = file.errorString();
        return false;
    }
    return true;
}

namespace {
const QHash<QString, Policy> &Reviewed() {
    static const QHash<QString, Policy> reviewed{
#include "app/action_surface_reviewed.inc"
    };
    return reviewed;
}
}  // namespace

}  // namespace forevertas::app
