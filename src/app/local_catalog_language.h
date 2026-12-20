#pragma once
#include <QString>
#include <QStringList>
#include <optional>
namespace forevertas::language {
struct CatalogShape { QString key; QStringList values; };
// Canonical, order-sensitive signature for a complete utterance. This is
// deliberately not bag-of-words similarity. Negation, direction and
// qualifiers survive as tokens, so omissions cannot flip a command.
CatalogShape ShapeOf(QString text);
}
