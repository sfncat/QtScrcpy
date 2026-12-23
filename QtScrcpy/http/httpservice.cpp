#include "httpservice.h"

#include <QCoreApplication>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTcpSocket>
#include <QTimer>

#include "../wirelessfix/wirelessfix.h"
#include "config.h"
#include "../QtScrcpyCore/include/adbprocess.h"

// HTTP 模式的日志走 stdout（与 CLI 一致，方便 systemd/journal 采集）
static void httpMessageHandler(QtMsgType, const QMessageLogContext &, const QString &msg)
{
    const QByteArray line = msg.toLocal8Bit() + '\n';
    fwrite(line.constData(), 1, line.size(), stdout);
    fflush(stdout);
}

bool HttpServer::start(quint16 port)
{
    m_server = new QTcpServer(this);
    connect(m_server, &QTcpServer::newConnection, this, [this]() {
        while (QTcpSocket *socket = m_server->nextPendingConnection()) {
            m_buffers.insert(socket, QByteArray());
            connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
                onReadyRead(socket);
            });
            connect(socket, &QTcpSocket::disconnected, socket, &QTcpSocket::deleteLater);
            connect(socket, &QTcpSocket::destroyed, this, [this, socket]() {
                m_buffers.remove(socket);
            });
        }
    });
    if (!m_server->listen(QHostAddress::Any, port)) {
        qWarning() << "HTTP server listen failed on port" << port << ":" << m_server->errorString();
        return false;
    }
    return true;
}

void HttpServer::onReadyRead(QTcpSocket *socket)
{
    QByteArray &buf = m_buffers[socket];
    buf.append(socket->readAll());

    // 请求头未收完（没出现空行）就继续等
    const int headerEnd = buf.indexOf("\r\n\r\n");
    if (headerEnd < 0) {
        return;
    }
    // 解析 Content-Length，等 body 收完再处理
    const QByteArray header = buf.left(headerEnd);
    qint64 contentLength = 0;
    const QRegularExpression lenRe("Content-Length:\\s*(\\d+)",
                                   QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch lenMatch = lenRe.match(QString::fromLatin1(header));
    if (lenMatch.hasMatch()) {
        contentLength = lenMatch.captured(1).toLongLong();
    }
    const QByteArray body = buf.mid(headerEnd + 4);
    if (body.size() < contentLength) {
        return;
    }

    const QByteArray requestLine = header.split('\r').value(0);
    const QList<QByteArray> parts = requestLine.split(' ');
    const QByteArray method = parts.value(0);
    QByteArray path = parts.value(1);
    const int queryIdx = path.indexOf('?');
    if (queryIdx >= 0) {
        path.truncate(queryIdx); // 暂不处理查询参数
    }

    handleRequest(socket, method, path, body.left(contentLength));
    m_buffers[socket].clear(); // 一请求一连接，不做管线化
    // 注意：这里不要 disconnectFromHost——/devices、/fix-port 的响应是 adb
    // 完成后异步写回的，连接的关闭统一由 sendJson 负责
}

void HttpServer::handleRequest(QTcpSocket *socket, const QByteArray &method,
                               const QByteArray &path, const QByteArray &body)
{
    const QString p = QString::fromLatin1(path);

    if (method == "OPTIONS") {
        // CORS 预检
        QByteArray resp = "HTTP/1.1 204 No Content\r\n"
                          "Access-Control-Allow-Origin: *\r\n"
                          "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
                          "Access-Control-Allow-Headers: Content-Type\r\n"
                          "Connection: close\r\n\r\n";
        socket->write(resp);
        socket->disconnectFromHost();
        return;
    }

    if (p == "/health") {
        QJsonObject out;
        out.insert("ok", true);
        out.insert("service", QStringLiteral("QtScrcpy HTTP API"));
        out.insert("version", QStringLiteral("1.0"));
        sendJson(socket, 200, out);
        return;
    }

    if (p == "/devices") {
        if (method != "GET") {
            sendJson(socket, 405, QJsonObject{{"error", QStringLiteral("method not allowed, use GET")}});
            return;
        }
        handleDevices(socket);
        return;
    }

    if (p == "/connect") {
        if (method != "POST") {
            sendJson(socket, 405, QJsonObject{{"error", QStringLiteral("method not allowed, use POST")}});
            return;
        }
        const QJsonObject args = QJsonDocument::fromJson(body).object();
        handleConnect(socket, args);
        return;
    }

    if (p == "/fix-port") {
        if (method != "POST") {
            sendJson(socket, 405, QJsonObject{{"error", QStringLiteral("method not allowed, use POST")}});
            return;
        }
        const QJsonObject args = QJsonDocument::fromJson(body).object();
        handleFixPort(socket, args);
        return;
    }

    sendJson(socket, 404, QJsonObject{
        {"error", QStringLiteral("not found")},
        {"routes", QJsonArray{"/health", "/devices", "POST /connect", "POST /fix-port"}}});
}

void HttpServer::sendJson(QTcpSocket *socket, int status, const QJsonObject &body)
{
    const QByteArray json = QJsonDocument(body).toJson(QJsonDocument::Compact);
    const QByteArray statusText = status == 200 ? "OK"
        : status == 400 ? "Bad Request"
        : status == 404 ? "Not Found"
        : status == 405 ? "Method Not Allowed"
        : status == 409 ? "Conflict"
        : status == 500 ? "Internal Server Error"
        : "Error";
    QByteArray resp;
    resp += QByteArray("HTTP/1.1 ") + QByteArray::number(status) + ' ' + statusText + "\r\n";
    resp += "Content-Type: application/json; charset=utf-8\r\n";
    resp += "Access-Control-Allow-Origin: *\r\n";
    resp += "Connection: close\r\n";
    resp += "Content-Length: " + QByteArray::number(json.size()) + "\r\n\r\n";
    resp += json;
    socket->write(resp);
    socket->disconnectFromHost();
}

void HttpServer::handleDevices(QTcpSocket *socket)
{
    // 同步跑一条 adb devices（本地事件循环等结果，15s 兜底）
    auto *adb = new qsc::AdbProcess(this);
    const auto done = std::make_shared<bool>(false);
    const auto fire = [this, socket, adb, done](qsc::AdbProcess::ADB_EXEC_RESULT r) {
        if (*done) {
            return;
        }
        *done = true;
        adb->deleteLater();
        QJsonObject out;
        if (r == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            QJsonArray devices;
            const QStringList lines = adb->getStdOut().split('\n');
            for (const QString &line : lines) {
                const QStringList cols = line.split('\t');
                if (cols.size() == 2 && !cols.first().trimmed().isEmpty()
                    && cols.first() != QStringLiteral("List of devices attached")) {
                    QJsonObject item;
                    item.insert("serial", cols.first().trimmed());
                    item.insert("state", cols.last().trimmed());
                    devices.append(item);
                }
            }
            out.insert("ok", true);
            out.insert("devices", devices);
            out.insert("count", devices.size());
        } else {
            out.insert("ok", false);
            out.insert("error", QStringLiteral("adb devices failed"));
        }
        sendJson(socket, r == qsc::AdbProcess::AER_SUCCESS_EXEC ? 200 : 500, out);
    };
    connect(adb, &qsc::AdbProcess::adbProcessResult, this,
            [fire](qsc::AdbProcess::ADB_EXEC_RESULT r) {
        if (r == qsc::AdbProcess::AER_SUCCESS_START) {
            return;
        }
        fire(r);
    });
    auto *timer = new QTimer(adb);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [fire]() {
        fire(qsc::AdbProcess::AER_ERROR_EXEC);
    });
    timer->start(15000);
    adb->execute(QString(), QStringList() << QStringLiteral("devices"));
}

void HttpServer::handleConnect(QTcpSocket *socket, const QJsonObject &args)
{
    QString address = args.value("address").toString().trimmed();
    if (address.isEmpty()) {
        sendJson(socket, 400, QJsonObject{{"error", QStringLiteral("missing 'address' param")}});
        return;
    }
    if (!address.contains(':')) {
        address += QStringLiteral(":5555");
    }

    auto *adb = new qsc::AdbProcess(this);
    const auto done = std::make_shared<bool>(false);
    const auto fire = [this, socket, adb, done, address](qsc::AdbProcess::ADB_EXEC_RESULT r) {
        if (*done) {
            return;
        }
        *done = true;
        // 先取输出再释放 adb
        const QString out = adb->getStdOut();
        const QString errOut = adb->getErrorOut();
        adb->deleteLater();
        const bool success = r == qsc::AdbProcess::AER_SUCCESS_EXEC
            && (out.contains("connected to", Qt::CaseInsensitive)
                || out.contains("already connected", Qt::CaseInsensitive));
        QJsonObject resp;
        resp.insert("connected", success);
        resp.insert("address", address);
        resp.insert("stdout", out.trimmed());
        if (!success) {
            resp.insert("error", errOut.isEmpty()
                ? QStringLiteral("adb connect failed") : errOut.trimmed());
        }
        sendJson(socket, success ? 200 : 502, resp);
    };
    connect(adb, &qsc::AdbProcess::adbProcessResult, this,
            [fire](qsc::AdbProcess::ADB_EXEC_RESULT r) {
        if (r == qsc::AdbProcess::AER_SUCCESS_START) {
            return;
        }
        fire(r);
    });
    auto *timer = new QTimer(adb);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [fire]() {
        fire(qsc::AdbProcess::AER_ERROR_EXEC);
    });
    timer->start(30000);
    adb->execute(QString(), QStringList() << QStringLiteral("connect") << address);
}

void HttpServer::handleFixPort(QTcpSocket *socket, const QJsonObject &args)
{
    const QString ip = args.value("ip").toString().trimmed();
    if (ip.isEmpty()) {
        sendJson(socket, 400, QJsonObject{{"error", QStringLiteral("missing 'ip' param")}});
        return;
    }
    if (m_fixBusy || (m_fixService && m_fixService->isRunning())) {
        sendJson(socket, 409, QJsonObject{{"error", QStringLiteral("a fix-port task is already running, try later")}});
        return;
    }

    const int scanFrom = args.value("scanFrom").toInt(30000);
    const int scanTo = args.value("scanTo").toInt(65535);
    qInfo() << "[http] fix-port" << ip << "scan" << scanFrom << "-" << scanTo;

    m_fixBusy = true;
    if (!m_fixService) {
        m_fixService = new WirelessFixService(this);
    }
    // 断开旧连接再接，避免重复响应
    disconnect(m_fixService, &WirelessFixService::finished, this, nullptr);
    connect(m_fixService, &WirelessFixService::finished, this,
            [this, socket](const QJsonObject &result) {
        m_fixBusy = false;
        sendJson(socket, result.value("ok").toBool() ? 200 : 502, result);
    });
    m_fixService->start(ip, scanFrom, scanTo);
}

int runHttp(int argc, char *argv[])
{
    qInstallMessageHandler(httpMessageHandler);

    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("QtScrcpy HTTP"));
    app.setOrganizationName(QStringLiteral("QtScrcpy"));

    // 与 CLI 一致：Config 依赖 organization/app name，先设置再取单例
    qsc::AdbProcess::setAdbPath(Config::getInstance().getAdbPath());

    quint16 port = 28080;
    for (int i = 1; i < argc; ++i) {
        const QByteArray arg(argv[i]);
        if (arg == "--port" && i + 1 < argc) {
            bool ok = false;
            const quint16 p = QByteArray(argv[i + 1]).toUShort(&ok);
            if (ok && p != 0) {
                port = p;
            } else {
                qWarning() << "invalid --port value:" << argv[i + 1];
                return 2;
            }
        } else if (arg == "--adb" && i + 1 < argc) {
            qsc::AdbProcess::setAdbPath(QString::fromLocal8Bit(argv[i + 1]));
        }
    }

    HttpServer server;
    if (!server.start(port)) {
        return 1;
    }
    qInfo() << "QtScrcpy HTTP API listening on 0.0.0.0:" << port;
    qInfo() << "routes: GET /health | GET /devices | POST /connect | POST /fix-port";
    return app.exec();
}
