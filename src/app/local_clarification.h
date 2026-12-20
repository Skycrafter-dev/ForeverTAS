#pragma once
#include <QString>
namespace forevertas::language {
// Non-executing, native clarification for recognizable requests missing a
// required object/value/referent. Empty string means unsupported, not an
// excuse to guess or to ask a generic question for every refusal.
QString ClarifyCommand(const QString &utterance);
}
