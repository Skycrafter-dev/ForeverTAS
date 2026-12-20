#pragma once
#include <QString>
#include <QStringList>
namespace forevertas::language {
// Consumes one whole utterance and produces the existing typed command grammar.
// Empty means no supported paraphrase. Never guesses a missing operand.
QString CanonicalCommand(const QString &utterance);
QStringList CommandHints();
}
