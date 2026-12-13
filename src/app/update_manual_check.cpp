#include "app/update_manual_check.h"

#include <QCoreApplication>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

namespace forevertas::app {

void CheckLatestRelease(QObject *context, std::function<void(ManualUpdateCheck)> done) {
    // (its own, deleted with its one request: no connection kept or shared)
    auto *const network = new QNetworkAccessManager(context);
    QNetworkRequest request(QUrl(QStringLiteral(
            "https://github.com/Skycrafter-dev/ForeverTAS/releases/latest/download/updates.json")));
    request.setTransferTimeout(20000);
    request.setRawHeader("User-Agent", "ForeverTAS-updater");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    QNetworkReply *const reply = network->get(request);
    QObject::connect(reply, &QNetworkReply::finished, context, [network, reply, done = std::move(done)] {
        ManualUpdateCheck check;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError || status < 200 || status >= 300) {
            check.failure = reply->errorString();
        } else {
            const QByteArray data = reply->read(2 * 1024 * 1024 + 1);
            if (data.size() <= 2 * 1024 * 1024)
                check.catalog = ParseUpdateCatalog(data, QStringLiteral(FOREVERTAS_UPDATE_PLATFORM),
                                                   QStringLiteral(FOREVERTAS_UPDATE_ARCH));
            if (!check.catalog)
                check.failure = QCoreApplication::translate("ManualUpdateCheck",
                                                            "the latest release's list of downloads could not be read");
        }
        network->deleteLater();
        done(check);
    });
}

} // namespace forevertas::app
