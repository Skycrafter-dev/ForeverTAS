#ifndef FOREVERTAS_APP_REMOTE_PEER_TEXT_H
#define FOREVERTAS_APP_REMOTE_PEER_TEXT_H

#include <QChar>
#include <QString>

#include <limits>

namespace forevertas::app::remote {

// A name or line another person chose, as plain text for the window: without control characters or marks that turn
// the writing direction, and no "<" (a label given markup would show it: a picture is loaded from any server).
inline QString PeerText(const QString &text, qsizetype length = std::numeric_limits<qsizetype>::max()) {
    QString plain;
    for (const QChar character : text) {
        if (plain.size() >= length) break;
        const char16_t code = character.unicode();
        if (character.category() == QChar::Other_Control || code == 0x061c || code == 0x200e || code == 0x200f ||
            (code >= 0x202a && code <= 0x202e) || (code >= 0x2066 && code <= 0x2069))
            continue;
        plain += code == u'<' ? QChar(0x2039) : character;
    }
    if (!plain.isEmpty() && plain.back().isHighSurrogate()) plain.chop(1);
    return plain;
}

}  // namespace forevertas::app::remote

#endif
