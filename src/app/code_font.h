#pragma once

#include <QFont>
#include <QString>
#include <QStringList>

namespace forevertas::app {

// "monospace" (the code boxes, the figures): Windows has no font by that name
// and fell back on a proportional one, where Up and Down landed a letter off
// in the text above or below. Called once the application object is there.
inline void UseCodeFont() {
#if defined(Q_OS_WIN)
    QFont::insertSubstitutions(QStringLiteral("monospace"),
                               {QStringLiteral("Consolas"), QStringLiteral("Cascadia Mono"),
                                QStringLiteral("Courier New")});
#endif
}

} // namespace forevertas::app
