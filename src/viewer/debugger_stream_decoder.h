#pragma once

#include <QByteArrayView>
#include <QString>
#include <QStringDecoder>

namespace forevertas::viewer {

// A transport stream spans QProcess reads. Begin a fresh decoder for each session.
class DebuggerStreamDecoder {
public:
    void reset(bool utf8Pipe) {
        decoder_ = QStringDecoder(utf8Pipe ? QStringDecoder::Utf8 : QStringDecoder::System);
    }
    QString append(QByteArrayView bytes) { return decoder_(bytes); }

private:
    QStringDecoder decoder_{QStringDecoder::System};
};

}
