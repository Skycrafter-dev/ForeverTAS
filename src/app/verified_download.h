#pragma once

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <functional>
#include <utility>

namespace forevertas::app {
// Shared by the GPU module, app updater and optional speech model. Bytes do
// not become visible at the destination before their checksum has matched.
class VerifiedDownload {
public:
    using RedirectCheck = std::function<bool(const QUrl &)>;
    VerifiedDownload(QNetworkAccessManager &network, const QUrl &url, const QString &path,
                     QByteArray sha256, std::function<void(int)> progress,
                     std::function<void(const QString &)> done, qint64 expectedBytes = -1,
                     bool sameOrigin = false, RedirectCheck approvedAssetRedirect = {})
        : m_file(path), m_sha256(std::move(sha256)), m_done(std::move(done)), m_expected(expectedBytes) {
        if (!QDir().mkpath(QFileInfo(path).absolutePath()) || !m_file.open(QIODevice::WriteOnly)) {
            m_failed = QObject::tr("cannot write %1").arg(path);
            return;
        }
        QNetworkRequest request(url);
        request.setTransferTimeout(60000);
        request.setRawHeader("User-Agent", "ForeverTAS-updater");
        if (approvedAssetRedirect)
            request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::UserVerifiedRedirectPolicy);
        else if (sameOrigin) request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                              QNetworkRequest::SameOriginRedirectPolicy);
        m_reply = network.get(request);
        if(approvedAssetRedirect){
            QObject::connect(m_reply,&QNetworkReply::redirected,m_reply,[this,check=std::move(approvedAssetRedirect),used=false](const QUrl &to) mutable {
                if(!used&&check(to)){used=true;m_reply->redirectAllowed();return;}
                m_failed=QObject::tr("unexpected download location");m_reply->abort();
            });
        }
        m_reply->setReadBufferSize(512 * 1024);
        QObject::connect(m_reply, &QIODevice::readyRead, m_reply, [this]() { take(m_reply); });
        QObject::connect(m_reply, &QNetworkReply::downloadProgress, m_reply,
                         [progress, expectedBytes](qint64 received, qint64 total) {
            if (expectedBytes > 0) total = expectedBytes;
            if (total > 0) progress(static_cast<int>(100.0 * qBound<qint64>(0, received, total) / total));
        });
        QObject::connect(m_reply, &QNetworkReply::finished, m_reply, [this]() { finish(); });
    }
    ~VerifiedDownload() {
        if (m_reply) { m_reply->disconnect(); m_reply->abort(); m_reply->deleteLater(); }
    }
    QString startError() const { return m_failed; }
    void abort() { if (m_reply) m_reply->abort(); }
private:
    void take(QNetworkReply *reply) {
        const int status=reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if(status<200||status>=300)return; // never append a redirect/error page to the artifact
        char buf[64 * 1024];
        while (m_failed.isEmpty() && reply->bytesAvailable() > 0) {
            auto n = reply->read(buf, sizeof(buf));
            if (n <= 0) { m_failed = QObject::tr("the download could not be read"); break; }
            if (m_expected >= 0 && n > m_expected - m_written) {
                m_failed = QObject::tr("the file was larger than expected"); break;
            }
            if (m_file.write(buf, n) != n) { m_failed = QObject::tr("the download could not be saved"); break; }
            m_written += n; m_hash.addData(QByteArrayView(buf, n));
        }
        if (!m_failed.isEmpty() && reply->isRunning()) reply->abort();
    }
    void finish() {
        QNetworkReply *const reply = std::exchange(m_reply, nullptr);
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() == QNetworkReply::NoError && status >= 200 && status < 300) take(reply);
        QString error = m_failed;
        if (error.isEmpty() && (reply->error() != QNetworkReply::NoError || status < 200 || status >= 300))
            error = reply->error() == QNetworkReply::OperationCanceledError ? QObject::tr("cancelled")
                                                                          : reply->errorString();
        reply->deleteLater();
        if (error.isEmpty() && m_expected >= 0 && m_written != m_expected) error = QObject::tr("the download was incomplete");
        if (error.isEmpty() && m_hash.result() != m_sha256) error = QObject::tr("the checksum did not match");
        if (error.isEmpty() && !m_file.commit()) error = QObject::tr("the download could not be saved");
        if (!error.isEmpty()) m_file.cancelWriting();
        const auto done = m_done; // completion may retire the owning operation
        done(error);
    }
    QSaveFile m_file;
    QByteArray m_sha256;
    std::function<void(const QString &)> m_done;
    QNetworkReply *m_reply = nullptr;
    QCryptographicHash m_hash{QCryptographicHash::Sha256};
    QString m_failed;
    qint64 m_expected, m_written = 0;
};
} // namespace forevertas::app
