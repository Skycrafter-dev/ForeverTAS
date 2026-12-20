#pragma once
#include <QString>
namespace forevertas::language {
// Compile a complete, explicitly requested semantic frame to the native typed
// grammar. No nearest-neighbour decision, default target, or inferred number.
QString CompileSemanticGoal(const QString& utterance);
}
