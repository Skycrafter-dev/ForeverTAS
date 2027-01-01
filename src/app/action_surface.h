#pragma once
// The action surface: what the app can do, for voice modules and MCP clients.
//
// Three kinds of capability, one table:
// - member, app.<object>.<member>: every public Q_INVOKABLE method and writable Q_PROPERTY of the
//   app's controllers (action_surface.cpp, kObjects), read from their Qt
//   meta-objects, so a new controller method appears here by itself. A
//   member nobody has classified yet asks for confirmation (safety review).
// - action: the voice actions of today's in-app voice control (LocalAction),
//   under their own ids (viewer.seek, ...), plus search.apply_plan; interface 1
//   passes their arguments as one codec object (args_encoding).
// - setup: the program setup steps (box target, placement, size, input
//   window, condition; voice-interface 5.2).
// Whatever must never be reachable is excluded by name with a reason
// (kDeniedClasses, kDeniedMembers, argument type rules): exclusions are part
// of the exported document, never silent.
//
// `--export-capabilities FILE` writes the document (forevertas.capabilities/1,
// docs/VOICE_MODULES.md); the app checks every step a module or client
// returns against this table before running anything.
#include "app/local_intent.h"
#include "app/voice_answer_check.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

struct QMetaObject;

namespace forevertas::app {

inline constexpr int kVoiceInterface = 1;

struct SurfaceArg {
    QString name;
    // string, name, integer, number, time_ms, ticks, percent, rate, bool, enum, ref, expr
    QString type;
    bool required = true;
    std::optional<double> min;
    std::optional<double> max;
    QStringList values;  // enum
    QString of;          // ref: the context list the value names an item of
};

enum class CapabilityKind { Member, Action, Setup };

struct Capability {
    QString name;          // <object>.<member> | <area>.<verb>
    CapabilityKind kind = CapabilityKind::Member;
    LocalEffect safety = LocalEffect::Review;
    QString undo;          // none, step, own
    QList<SurfaceArg> args;
    QStringList context;   // context values its checks read
    bool argsPending = false;   // arguments not described yet (exported, never run from a program)
    // kind Action: args is one object in this encoding (interface 1: cc-engine's lossless
    // LocalIntent codec, src/app/local_voice_codec.h), checked by its decoder before anything runs.
    QString argsEncoding;
    bool reviewed = true;       // members: classified by hand (else: review, no undo)
    std::optional<LocalAction> action;  // kind Action: the voice action it runs
    // kind Member: where it lives
    QString object;        // surface object name ("search", "viewer", ...)
    QString scope;         // app (one for the window) or tab (the shown tab's)
    QString member;        // C++ method or property name
    bool property = false; // a writable property (one argument: value)
    QString result;        // a method's return type ("" for void)
};

struct Exclusion {
    QString what;    // Class, Class::member, or a rule
    QString reason;
};

struct ContextValue {
    QString name;
    QString type;          // list, object, bool, integer, number, time_ms, string
    QJsonObject item;      // list item / object: field -> type
};

// The surface objects: name, meta-object, scope.
struct SurfaceObject {
    const char *name;
    const QMetaObject *meta;
    const char *scope;
};
const QList<SurfaceObject> &SurfaceObjects();
// Controllers that live in the app executable itself (updates, logs, the
// speech model download), added by main() before the surface is first used.
void AddSurfaceObjects(const QList<SurfaceObject> &objects);

const QList<Capability> &ActionSurface();
const Capability *FindCapability(const QString &name);
const QList<Exclusion> &SurfaceExclusions();
const QList<ContextValue> &SurfaceContext();
QString SafetyName(LocalEffect effect);
QString KindName(CapabilityKind kind);

QJsonArray CapabilitiesJson();
// SHA-256 (hex) of the compact capabilities array: the surface's identity.
QString SurfaceHash();
// The whole document: schema, app_version, interface, surface, capabilities,
// context, excluded, and the MCP tools.
QJsonObject CapabilitiesDocument(const QString &appVersion);
bool ExportCapabilities(const QString &path, const QString &appVersion, QString *problem);
// The answer rules of this app's own surface (src/app/voice_answer_check.h).
const VoiceAnswerRules &AppAnswerRules();

}  // namespace forevertas::app
