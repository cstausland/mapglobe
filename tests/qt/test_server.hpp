// What the Qt layer's tests share: a small HTTP server in the test, so that nothing goes
// out, and a wait that runs the event loop.

#pragma once

#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <map>
#include <string>

namespace mapglobe_test {

/// Wait (running the event loop) until `done`, at most `ms`.
template <typename Done>
bool wait_until(Done done, int ms = 10000) {
    QElapsedTimer timer;
    timer.start();
    while (!done() && timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(2);
    }
    return done();
}

/// A small HTTP server: each path's answer, else 404. One request per connection.
class TileServer : public QObject {
public:
    struct Response {
        int status = 200;
        QByteArray headers; // "Name: value\r\n" lines
        QByteArray body;
    };
    std::map<QByteArray, Response> responses;
    int requests = 0;
    std::map<QByteArray, int> asked; // requests for each path

    TileServer() {
        server_.listen(QHostAddress::LocalHost);
        connect(&server_, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket* socket = server_.nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, this, [this, socket] { serve(socket); });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
    }

    std::string url(const char* path) const {
        return "http://127.0.0.1:" + std::to_string(server_.serverPort()) + path;
    }

private:
    QTcpServer server_;
    std::map<QTcpSocket*, QByteArray> received_;

    void serve(QTcpSocket* socket) {
        QByteArray& request = received_[socket];
        request += socket->readAll();
        if (!request.contains("\r\n\r\n")) {
            return;
        }
        const QByteArray path = request.split(' ').value(1);
        received_.erase(socket);
        requests += 1;
        asked[path] += 1;
        const auto it = responses.find(path);
        const Response response = it != responses.end() ? it->second : Response{404, {}, {}};
        QByteArray answer = "HTTP/1.1 " + QByteArray::number(response.status) +
                            (response.status == 200 ? " OK\r\n" : " Not Found\r\n");
        answer += response.headers;
        answer += "Content-Length: " + QByteArray::number(response.body.size()) + "\r\n";
        answer += "Connection: close\r\n\r\n";
        answer += response.body;
        socket->write(answer);
        socket->disconnectFromHost();
    }
};

} // namespace mapglobe_test
