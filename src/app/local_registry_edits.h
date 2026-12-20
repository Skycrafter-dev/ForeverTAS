#ifndef FOREVERTAS_APP_LOCAL_REGISTRY_EDITS_H
#define FOREVERTAS_APP_LOCAL_REGISTRY_EDITS_H

// Pure helpers of the typed registry commands (docs/LOCAL_REGISTRY_COMMANDS.md):
// option names and values, and whole-line edits of an input script. No app
// state: callers pass the live lists and the base script. Each returns an
// error text (empty when it succeeded) or an empty optional.

#include "app/local_option_discovery.h"

#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include <optional>

namespace forevertas::app {

// A name compared as spoken: lower case, every non-alphanumeric run one space.
QString OptionKey(QString text);

// A spoken name picks one entry of the live option list, by its label or id.
std::optional<QVariantMap> ResolveOption(const QVariantList &options, const QString &spoken, QStringList &labels, bool uniqueWords = false);

QString OptionLabel(const QVariantList &options, const QString &id);

// Drops whole script lines whose every input comes after `afterMs`. A line
// that straddles the time (a held range) is refused rather than split.
QString InputsUpTo(const QString &base, qint64 afterMs, QString &candidate, int &removed);

// Drops whole lines whose every input is in (fromMs, toMs]; a line with
// inputs on both sides of either bound is refused rather than split.
QString InputsOutside(const QString &base, qint64 fromMs, qint64 toMs, QString &candidate, int &removed);

// A spoken option value typed by the field's registered kind and default.
// Opaque, mode and free-text fields are left to the app's own controls.
std::optional<QString> TypedOptionValue(const LocalOptionValue &field, const QString &spoken, QString &problem);

// Lines whose every input is after `afterMs` move by `deltaMs`, rewritten in
// the script's canonical form; everything else is kept as typed. Refuses a
// line across the time, a move to or before it, and a collision with an
// input of the same control at the same time.
QString ShiftInputsAfter(const QString &base, qint64 afterMs, qint64 deltaMs, QString &candidate, int &moved);

// The one line holding a single steer/gas input at `atMs` gets `value`; its
// own time text is kept. Anything else (none, several, a range) is refused.
QString ChangeAnalogAt(const QString &base, qint64 atMs, const QString &verb, int value, QString &candidate, QString &before);

}  // namespace forevertas::app

#endif
