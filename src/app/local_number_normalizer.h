#pragma once
#include <QString>
namespace forevertas::language {
// Engine-independent normalization. Unknown, contradictory and unconsumed words remain visible.
QString NormalizeSpoken(const QString &text);
}
