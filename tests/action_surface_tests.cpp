#include "searches/release_search_features.h"
// The action surface: one table, complete, and the exported document is the
// one a voice module reads (docs/VOICE_MODULES.md).
#include "app/action_surface.h"

#include <cstdio>

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>

#include <iostream>

using namespace forevertas::app;

namespace {
int failures = 0;
void Check(bool ok, const QString &what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what.toStdString() << "\n";
    }
}
}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const auto &surface = ActionSurface();

    // Every voice action has exactly one capability, under its own id.
    QSet<QString> names;
    static const QRegularExpression shape(QStringLiteral("^[a-z_]+(\\.[a-z_0-9]+)+$"));
    for (const auto &c : surface) {
        Check(!names.contains(c.name), QStringLiteral("duplicate capability ") + c.name);
        names.insert(c.name);
        Check(shape.match(c.name).hasMatch(), QStringLiteral("capability name ") + c.name);
        Check(c.undo == QLatin1String("none") || c.undo == QLatin1String("step") || c.undo == QLatin1String("own"),
              QStringLiteral("undo of ") + c.name);
        if (c.action) {
            Check(c.name == QString::fromLatin1(LocalActionId(*c.action)), QStringLiteral("id of ") + c.name);
            Check(c.safety == LocalActionEffect(*c.action), QStringLiteral("safety of ") + c.name);
        }
        if (c.safety == LocalEffect::Read || c.safety == LocalEffect::View)
            Check(c.undo == QLatin1String("none"), QStringLiteral("a read or view changes nothing to undo: ") + c.name);
        for (const auto &a : c.args) Check(!a.name.isEmpty() && !a.type.isEmpty(), QStringLiteral("arg of ") + c.name);
    }
    for (int i = 0; i <= static_cast<int>(LocalAction::UndoExport); ++i) {
        const auto id = QString::fromLatin1(LocalActionId(static_cast<LocalAction>(i)));
        Check(FindCapability(id) != nullptr, QStringLiteral("voice action without capability: ") + id);
    }
    for (const auto &c : surface)
        if (c.kind == CapabilityKind::Member)
            Check(c.name.startsWith(QStringLiteral("app.") + c.object + u'.'), QStringLiteral("member name ") + c.name);
    Check(FindCapability(QStringLiteral("search.apply_plan")) != nullptr, QStringLiteral("search.apply_plan"));
    for (const char *setup : {"setup.box_target", "setup.box_place", "setup.box_size", "setup.input_window", "setup.condition"})
        Check(FindCapability(QString::fromLatin1(setup)) != nullptr, QStringLiteral("missing ") + QString::fromLatin1(setup));

    for (const auto *name : {"setup.velocity_hold_v1", "setup.steering_hold_v1", "setup.trigger_weight_v1",
             "setup.anti_trigger_v1", "setup.pose_secondary_v1", "setup.last_improvement_condition_v1",
             "setup.trajectory_tail_v1", "setup.comparison_offset_v1", "setup.comparison_shift_v1"}) {
        const auto *c = FindCapability(QString::fromLatin1(name));
        const auto id = QLatin1String(name);
        if (id == QLatin1String("setup.last_improvement_condition_v1") && !forevertas::release_search::kLastImprovementCar) {
            Check(c == nullptr, QStringLiteral("held setting published a capability: ") + QString::fromLatin1(name));
            continue;
        }
        Check(c && c->kind == CapabilityKind::Setup && c->safety == LocalEffect::Undoable && c->undo == QLatin1String("step"),
              QStringLiteral("new setting must be a typed undoable setup: ") + QString::fromLatin1(name));
    }

    // The document.
    const auto doc = CapabilitiesDocument(QStringLiteral("9.9.9"));
    Check(doc.value(QStringLiteral("schema")).toString() == QLatin1String("forevertas.capabilities/1"), QStringLiteral("schema"));
    Check(doc.value(QStringLiteral("interface")).toInt() == kVoiceInterface, QStringLiteral("interface"));
    Check(doc.value(QStringLiteral("app_version")).toString() == QLatin1String("9.9.9"), QStringLiteral("app_version"));
    Check(doc.value(QStringLiteral("capabilities")).toArray().size() == surface.size(), QStringLiteral("capability count"));
    Check(!doc.value(QStringLiteral("mcp_tools")).toArray().isEmpty(), QStringLiteral("MCP tools listed"));
    Check(!doc.value(QStringLiteral("context")).toArray().isEmpty(), QStringLiteral("context listed"));
    static const QRegularExpression hex(QStringLiteral("^[0-9a-f]{64}$"));
    Check(hex.match(SurfaceHash()).hasMatch(), QStringLiteral("surface hash"));
    Check(doc.value(QStringLiteral("surface")).toString() == SurfaceHash(), QStringLiteral("surface in document"));
    bool installerExplained = false;
    for (const auto &value : doc.value(QStringLiteral("excluded")).toArray())
        if (value.toObject().value(QStringLiteral("what")).toString() == QLatin1String("VoiceModelInstaller"))
            installerExplained = true;
    Check(installerExplained, QStringLiteral("optional speech installer absent from this test surface needs an exclusion"));
    // Whether commands run without a card is the user's own choice: no voice module or MCP client may change it.
    for (const auto &c : surface)
        Check(!c.name.contains(QStringLiteral("run_clear_commands"), Qt::CaseInsensitive) &&
                      !c.name.contains(QStringLiteral("RunClearCommands"), Qt::CaseInsensitive),
              QStringLiteral("a capability changes the run-clear-commands choice: ") + c.name);
    std::printf("surface: %d capabilities, %s\n", static_cast<int>(surface.size()), qPrintable(SurfaceHash().left(16)));

    // The export writes exactly that document, the same bytes every time.
    QTemporaryDir dir;
    QString problem;
    const auto a = dir.filePath(QStringLiteral("a.json")), b = dir.filePath(QStringLiteral("b.json"));
    Check(ExportCapabilities(a, QStringLiteral("9.9.9"), &problem) && ExportCapabilities(b, QStringLiteral("9.9.9"), &problem),
          QStringLiteral("export: ") + problem);
    QFile fa(a), fb(b);
    Check(fa.open(QIODevice::ReadOnly) && fb.open(QIODevice::ReadOnly), QStringLiteral("export readable"));
    const auto bytes = fa.readAll();
    Check(bytes == fb.readAll(), QStringLiteral("export is deterministic"));
    Check(QJsonDocument::fromJson(bytes).object() == doc, QStringLiteral("export equals the document"));
    Check(!ExportCapabilities(dir.filePath(QStringLiteral("no/such/dir/x.json")), QStringLiteral("9.9.9"), &problem),
          QStringLiteral("export into a missing folder fails"));

    std::cout << surface.size() << " capabilities, surface " << SurfaceHash().left(16).toStdString() << ", "
              << (failures ? "FAILED" : "passed") << "\n";
    return failures ? 1 : 0;
}
