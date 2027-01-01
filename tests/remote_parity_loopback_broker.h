#pragma once

// A transport fixture, not a second search engine: it matches advertised
// capabilities and forwards the nested room packet unmodified. Production
// RemoteHub and RemoteWorker own dispatch, admission, scoring and replay I/O.
// The deployed relay implementation is NOT exercised by this fixture.
#include "remote_parity_fixtures.h"

#include <QCoreApplication>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>
#include <QWebSocket>
#include <QWebSocketServer>

#include <iostream>
#include <map>
#include <stdexcept>

namespace room_parity {
class LoopbackBroker {
public:
    LoopbackBroker() : server_("native-parity", QWebSocketServer::NonSecureMode) {
        Check(server_.listen(QHostAddress::LocalHost, 0), "cannot open private loopback broker");
        QObject::connect(&server_, &QWebSocketServer::newConnection, &server_, [this] {
            while (auto *ws = server_.nextPendingConnection()) {
                ws->setParent(&server_);
                if (!ws->peerAddress().isLoopback()) { ws->close(); continue; }
                const auto path = ws->requestUrl().path();
                const bool client = path == "/host";
                if ((!client && path != "/lender") || (client && host_)) { ws->close(); continue; }
                if (client) {
                    host_ = ws;
                    send(ws, {{"event", "searchCapabilities"}, {"protocol", 2}, {"orderedWire", true}});
                } else {
                    lenders_.emplace(ws, Peer{});
                }
                QObject::connect(ws, &QWebSocket::textMessageReceived, &server_, [this, ws, client](const QString &wire) {
                    try {
                        const auto json = QJsonDocument::fromJson(wire.toUtf8());
                        Check(json.isObject(), "broker received a non-object");
                        if (client) onHost(json.object());
                        else onLender(ws, json.object());
                    } catch (const std::exception &error) {
                        if (error_.isEmpty()) error_ = QString::fromUtf8(error.what());
                        if (host_) send(host_, {{"event", "error"}, {"search", search_}, {"message", error_}});
                    }
                });
            }
        });
    }

    QUrl address(const QString &path) const {
        return QUrl(QStringLiteral("ws://127.0.0.1:%1%2").arg(server_.serverPort()).arg(path));
    }
    bool ready() const {
        if (!host_ || lenders_.size() != 2u) return false;
        for (const auto &item : lenders_) if (item.second.hello.isEmpty()) return false;
        return true;
    }
    bool complete() const {
        if (!stopped_) return false;
        for (const auto &item : lenders_)
            if (item.second.reserved && !item.second.final) return false;
        return true;
    }
    bool failed() const { return !error_.isEmpty(); }
    void checkTransport() const {
        if (failed()) throw std::runtime_error("loopback broker: " + error_.toStdString());
    }
    void verify(std::size_t nativeCount) const {
        checkTransport();
        Check(complete() && !search_.isEmpty(), "broker stop/final handshake did not finish");
        std::size_t native = 0, legacy = 0;
        for (const auto &[socket, peer] : lenders_) {
            (void)socket;
            if (peer.name == "legacy-control") {
                ++legacy;
                Check(!peer.reserved && !peer.ready && !peer.jobs && !peer.commands && !peer.events && !peer.stopSent,
                      "the limited peer received a reservation, job or command");
                continue;
            }
            ++native;
            Check(peer.reserved && peer.ready && peer.jobs == 1 && peer.leases && peer.rows &&
                  peer.results == 1 && peer.final && peer.finalIterations > 0,
                  "missing native broker dispatch, ordered rows, result or final");
            std::cout << "broker " << peer.name.toStdString() << ": " << peer.jobs
                      << " native job, " << peer.rows << " attempt packets, " << peer.finalIterations
                      << " completed iterations, stop/final acknowledged\n";
        }
        Check(native == nativeCount && legacy == 2 - nativeCount, "wrong real/limited broker membership");
    }

private:
    struct Peer {
        QJsonObject hello;
        QString name;
        bool reserved = false, ready = false, stopSent = false, final = false;
        int jobs = 0, commands = 0, events = 0, leases = 0, rows = 0, results = 0;
        qint64 finalIterations = 0;
    };
    static void send(QWebSocket *socket, const QJsonObject &message) {
        socket->sendTextMessage(QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact)));
    }
    bool compatible(const Peer &peer, const QJsonObject &need) const {
        const auto offered = peer.hello.value("searchCapabilities").toObject();
        if (peer.hello.value("version").toString() != QCoreApplication::applicationVersion() ||
            !peer.hello.value("searchFamiliesV2").toBool() ||
            offered.value("protocol") != need.value("protocol") || offered.value("abi") != need.value("abi"))
            return false;
        const auto advertised = offered.value("features").toArray();
        for (const auto flag : need.value("features").toArray())
            if (!advertised.contains(flag)) return false;
        return true;
    }
    void onHost(const QJsonObject &m) {
        const auto type = m.value("type").toString();
        if (type == "search") {
            Check(search_.isEmpty() && ready(), "broker search arrived before its peers or more than once");
            search_ = m.value("id").toString();
            const auto job = m.value("job").toObject();
            const auto need = job.value("requiresSearch").toObject();
            Check(!search_.isEmpty() && job.value("orderedWire").toBool() && need.value("protocol").toInt() == 2 &&
                  !need.value("abi").toString().isEmpty() && need.value("features").toArray().contains("lastImprovementCar") &&
                  !job.value("replay").toString().isEmpty(), "host omitted ordered negotiation, replay or Last Improvement requirement");
            for (auto &[socket, peer] : lenders_) {
                if (!compatible(peer, need)) continue;
                peer.reserved = true;
                send(socket, {{"type", "ordered-reserve"}, {"search", search_}});
            }
            return;
        }
        Check(m.value("search").toString() == search_ && !search_.isEmpty(), "host used the wrong broker search ID");
        if (type == "stop") {
            Check(!stopped_, "host stopped the broker search twice");
            stopped_ = true;
            for (auto &[socket, peer] : lenders_) {
                if (!peer.reserved) continue;
                peer.stopSent = true;
                send(socket, {{"type", "stop"}, {"search", search_}});
            }
            return;
        }
        Check(type == "ordered-command", "unexpected host message on ordered broker");
        const auto recipient = m.value("worker").toString();
        const auto packet = m.value("message").toObject();
        for (auto &[socket, peer] : lenders_) {
            if (peer.name != recipient) continue;
            Check(peer.ready && peer.reserved && !peer.stopSent && !packet.isEmpty(),
                  "command sent outside a ready worker reservation");
            ++peer.commands;
            const auto operation = packet.value("type").toString();
            if (operation == "job") {
                Check(packet.value("ordered").toBool(), "broker job lost its ordered control");
                ++peer.jobs;
            }
            if (operation == "ordered-lease") ++peer.leases;
            send(socket, m); // complete inner direct-room packet; never decode or fabricate a search row
            return;
        }
        throw std::runtime_error("host addressed an unknown broker worker");
    }
    void onLender(QWebSocket *socket, const QJsonObject &m) {
        auto &peer = lenders_.at(socket);
        const auto type = m.value("type").toString();
        if (type == "hello") {
            Check(peer.hello.isEmpty(), "duplicate lender hello");
            peer.name = m.value("machine").toString();
            Check(!peer.name.isEmpty(), "lender hello was anonymous");
            for (const auto &entry : lenders_)
                Check(entry.first == socket || entry.second.name != peer.name, "duplicate lender identity");
            peer.hello = m;
            return;
        }
        Check(peer.reserved && !search_.isEmpty() && m.value("search").toString() == search_,
              "lender event used a wrong or unreserved search");
        if (type == "ordered-ready") {
            Check(!peer.ready, "duplicate reservation acknowledgement");
            peer.ready = true;
            send(host_, {{"event", "ordered-worker"}, {"search", search_}, {"worker", peer.name},
                         {"hello", peer.hello}});
        } else if (type == "ordered-event") {
            const auto packet = m.value("message").toObject();
            Check(peer.ready && !packet.isEmpty(), "empty or unreserved lender packet");
            ++peer.events;
            const auto operation = packet.value("type").toString();
            if (operation == "ordered-attempt") ++peer.rows;
            if (operation == "result") ++peer.results;
            send(host_, {{"event", "ordered-event"}, {"search", search_}, {"worker", peer.name}, {"message", packet}});
        } else if (type == "final") {
            Check(peer.stopSent && !peer.final, "lender final was not a response to group stop");
            peer.final = true;
            peer.finalIterations = m.value("iterations").toInteger();
        } else {
            throw std::runtime_error("unexpected native broker lender message: " + type.toStdString());
        }
    }

    QWebSocket *host_ = nullptr;
    std::map<QWebSocket *, Peer> lenders_;
    QString search_, error_;
    bool stopped_ = false;
    QWebSocketServer server_;
};
}  // namespace room_parity
