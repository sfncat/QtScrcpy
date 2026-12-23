#ifndef HTTPSERVICE_H
#define HTTPSERVICE_H

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QTcpServer>

class QTcpSocket;
class WirelessFixService;

// `QtScrcpy http [--port N] [--adb path]`：HTTP API 服务（无 GUI，可后台跑）
//
// 路由：
//   GET  /health                      存活检查
//   GET  /devices                     adb 设备列表（serial + state）
//   POST /connect   {"address"}       adb connect（缺省端口 5555）
//   POST /fix-port  {"ip", "scanFrom"?, "scanTo"?, "port"?}
//                                     无线设备端口发现+修复全流程（单飞行，
//                                     进行中再请求返回 409）
// 其余 404；响应均为 application/json，带 CORS 头（Connection: close）。
class HttpServer : public QObject
{
    Q_OBJECT
public:
    bool start(quint16 port);

private:
    void onReadyRead(QTcpSocket *socket);
    void handleRequest(QTcpSocket *socket, const QByteArray &method,
                       const QByteArray &path, const QByteArray &body);
    void sendJson(QTcpSocket *socket, int status, const QJsonObject &body);
    void handleDevices(QTcpSocket *socket);
    void handleConnect(QTcpSocket *socket, const QJsonObject &args);
    void handleFixPort(QTcpSocket *socket, const QJsonObject &args);

    QTcpServer *m_server = nullptr;
    QHash<QTcpSocket *, QByteArray> m_buffers; // 每连接的未解析请求字节
    WirelessFixService *m_fixService = nullptr;
    bool m_fixBusy = false;
};

int runHttp(int argc, char *argv[]);

#endif // HTTPSERVICE_H
