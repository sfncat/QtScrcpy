#ifndef WIRELESSFIX_H
#define WIRELESSFIX_H

#include <QElapsedTimer>
#include <QHostAddress>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QTcpSocket>
#include <QTimer>
#include <QVector>

#include "../QtScrcpyCore/include/adbprocess.h"

// ---- 端口扫描器（主线程事件驱动）----
// 一波 QTcpSocket 靠 Qt 事件循环同时推进，不逐个阻塞等待；
// 对「丢 SYN 不回 RST」的设备（实测约 2.8s 才报失败），每个连接按
// 年龄 600ms 就放弃，不等系统级超时。LAN 内开放端口 SYN-ACK 毫秒级返回，
// 600ms 判死绰绰有余。
class PortScanner : public QObject
{
    Q_OBJECT
public:
    PortScanner(const QString &ip, int fromPort, int toPort, QObject *parent = nullptr)
        : QObject(parent), m_ip(ip), m_from(fromPort), m_to(toPort) {}

    quint16 foundPort() const { return m_foundPort; }

    void start()
    {
        if (!m_timer) {
            m_timer = new QTimer(this);
            connect(m_timer, &QTimer::timeout, this, &PortScanner::onTick);
        }
        m_timer->start(50);
        qInfo() << "[adddev] scan start" << m_from << "-" << m_to;
        launchNextWave();
    }

signals:
    void scanProgress(int tried, int total);
    void finished();

private slots:
    void onTick()
    {
        if (m_foundPort != 0) {
            finishScan();
            return;
        }
        // 清理本波中已失败（RST 拒绝）或超龄（丢包型设备）的连接
        const bool waveExpired = m_waveAge.elapsed() > kGiveUpMs;
        for (int i = m_sockets.size() - 1; i >= 0; --i) {
            QTcpSocket *s = m_sockets[i];
            const bool failed = s->state() == QAbstractSocket::UnconnectedState
                && s->error() != QAbstractSocket::UnknownSocketError;
            if (failed || waveExpired) {
                s->deleteLater();
                m_sockets.remove(i);
            }
        }
        if (!m_sockets.isEmpty()) {
            return; // 本波还在推进，等下一个 tick
        }
        emit scanProgress(m_waveEnd - m_from + 1, m_to - m_from + 1);
        if (m_waveEnd >= m_to) {
            finishScan(); // 整个范围扫完仍无开放端口
            return;
        }
        launchNextWave();
    }

private:
    void launchNextWave()
    {
        const int batchEnd = qMin(m_nextPort + kBatchSize - 1, m_to);
        m_waveAge.start();
        for (int port = m_nextPort; port <= batchEnd; ++port) {
            auto *s = new QTcpSocket(this);
            s->setProperty("port", port);
            connect(s, &QTcpSocket::connected, this, [this, s]() {
                m_foundPort = s->property("port").toInt();
            });
            s->connectToHost(QHostAddress(m_ip), static_cast<quint16>(port));
            m_sockets.append(s);
        }
        m_waveEnd = batchEnd;
        m_nextPort = batchEnd + 1;
        qInfo() << "[adddev] scan wave" << m_from << "->" << m_waveEnd;
    }

    void finishScan()
    {
        m_timer->stop();
        for (auto *s : m_sockets) s->deleteLater();
        m_sockets.clear();
        emit finished();
    }

    static constexpr int kBatchSize = 1024;
    static constexpr int kGiveUpMs = 600;
    QString m_ip;
    int m_from, m_to;
    int m_nextPort = 0;
    int m_waveEnd = 0;
    quint16 m_foundPort = 0;
    QTimer *m_timer = nullptr;
    QElapsedTimer m_waveAge;
    QVector<QTcpSocket *> m_sockets;
};

// ---- 单播 mDNS 查询 QThread ----
// 直接向设备 5353 端口发 DNS 查询包，不依赖本机 mDNS 守护进程
// （浏览器占着 UDP 5353 时 adb mdns 失效，但单播查询照样能拿到端口）
class MdnsQueryWorker : public QThread
{
    Q_OBJECT
public:
    explicit MdnsQueryWorker(const QString &ip, QObject *parent = nullptr)
        : QThread(parent), m_ip(ip) {}

    quint16 foundPort() const { return m_port; }

protected:
    void run() override;

private:
    QString m_ip;
    quint16 m_port = 0;
};

// ---- 无线设备端口修复完整流程（GUI Add 流程 / HTTP fix-port 服务共用）----
// 按 docs/ADB_PORT.md 的决策顺序执行：
// 已连接检查 → adb mDNS → 单播 mDNS → 连 5555 → 扫描实际端口
// → 连实际端口 → tcpip 5555 → 连 5555。
// 结果 JSON：{ok, connected, fixed, serial, foundPort, via, steps} /
// 失败时 {ok:false, connected:false, error, steps}
class WirelessFixService : public QObject
{
    Q_OBJECT
public:
    explicit WirelessFixService(QObject *parent = nullptr);

    void start(const QString &ip, int scanFrom = 30000, int scanTo = 65535);
    bool isRunning() const { return m_running; }

signals:
    void finished(const QJsonObject &result);

private:
    using AdbCallback = std::function<void(qsc::AdbProcess::ADB_EXEC_RESULT, qsc::AdbProcess *)>;
    // 异步执行一条 adb 命令；START 信号被过滤，超时以 AER_ERROR_EXEC 兜底回调
    void adbExec(const QStringList &args, const QString &serial,
                 const AdbCallback &onDone, int timeoutMs = 15000);

    void stepCheckConnected();
    void stepMdnsDiscover();
    void stepUnicastMdns();
    void stepTryConnect5555();
    void stepScan(int resumeFrom);
    void stepConnectFoundPort(quint16 port);
    void stepFixTo5555(quint16 foundPort);
    void stepConnect5555(quint16 foundPort);
    void resolveConnectedState(quint16 lookupPort, int resolveMode, quint16 contextPort);
    void pollAuthPending(qsc::AdbProcess *connectAdb, const std::function<void()> &abortAuth, quint16 port);
    bool checkDeadline();
    void emitSuccess(bool fixed, const QString &serial, quint16 foundPort, const QString &via);
    void emitFailure(const QString &error);
    void appendStep(const QString &text);

    // resolveConnectedState 的场景：决定校验通过/失败后的走向
    enum ResolveMode { ResolveDirect5555 = 0, ResolveFoundPort = 1, ResolveAfterFix = 2 };
    static constexpr int kMaxConnectAttempts = 8;   // connect 总尝试上限
    static constexpr qint64 kDeadlineMs = 150000;   // 全流程死线 150s

    QString m_ip;
    int m_scanFrom = 30000;
    int m_scanTo = 65535;
    bool m_running = false;
    QStringList m_steps;
    QElapsedTimer m_deadline;      // 全流程死线，防止单飞行被异常设备独占
    int m_connectAttempts = 0;     // 已发起的 adb connect 次数（含失败续扫）
    QString m_currentVia;          // 当前 connect 的路径标记（成功时写入 via）
};

#endif // WIRELESSFIX_H
