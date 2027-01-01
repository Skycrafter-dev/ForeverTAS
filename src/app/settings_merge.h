#pragma once

#include <QVariant>

namespace forevertas::app {

// A list or a set of named values two windows save in one setting: what this
// window changed (from known to mine) put on what is saved now (theirs, with
// what another window added, changed or removed). Values are JSON texts or
// lists of texts; anything else is mine. A list's entries go by their "id",
// else by their "kind" and "name", else by what they are. An invalid value is
// a setting that is not there.
QVariant MergeSetting(const QVariant &known, const QVariant &mine, const QVariant &theirs);

}  // namespace forevertas::app
