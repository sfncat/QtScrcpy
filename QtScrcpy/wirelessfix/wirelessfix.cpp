#include "wirelessfix.h"

#include <QHostAddress>
#include <QJsonArray>
#include <QPointer>
#include <QRegularExpression>
#include <QUdpSocket>

#include <functional>

// ---- 单播 mDNS 包构造/解析（原 dialog.cpp 内部实现，抽出来共用）----
namespace {

// 构造 _adb-tls-connect._tcp.local 的 PTR 查询包（QCLASS 0x8001 = QU 单播位 + IN）
QByteArray buildMdnsQuery()
{
    static const QByteArray nameLabels[] = {
        "_adb-tls-connect", "_tcp", "local"
    };
    QByteArray pkt;
    pkt.append('\x00').append('\x00'); // transaction ID = 0
    pkt.append('\x00').append('\x00'); // flags
    pkt.append('\x00').append('\x01'); // QDCOUNT = 1
    pkt.append('\x00').append('\x00'); // ANCOUNT
    pkt.append('\x00').append('\x00'); // NSCOUNT
    pkt.append('\x00').append('\x00'); // ARCOUNT
    for (const QByteArray &label : nameLabels) {
        pkt.append(static_cast<char>(label.size()));
        pkt.append(label);
    }
    pkt.append('\x00');             // 根标签结束
    pkt.append('\x00').append('\x0C'); // QTYPE = 12 (PTR)
    pkt.append('\x80').append('\x01'); // QCLASS = 0x8001 (QU + IN)
    return pkt;
}

// 跳过 DNS 域名（含压缩指针 0xC0 开头）
int skipDnsName(const QByteArray &data, int off)
{
    while (off < data.size()) {
        const char len = data.at(off);
        if (len == 0) {
            return off + 1;
        }
        if ((static_cast<quint8>(len) & 0xC0) == 0xC0) {
            return off + 2; // 压缩指针：2 字节
        }
        off += 1 + static_cast<quint8>(len);
    }
    return off;
}

// 从 mDNS 应答里解析 SRV 记录（TYPE=33）中的端口
quint16 parseMdnsSrvPort(const QByteArray &data)
{
    if (data.size() < 12) {
        return 0;
    }
    const quint16 anCount = (static_cast<quint8>(data.at(6)) << 8) | static_cast<quint8>(data.at(7));
    const quint16 nsCount = (static_cast<quint8>(data.at(8)) << 8) | static_cast<quint8>(data.at(9));
    const quint16 arCount = (static_cast<quint8>(data.at(10)) << 8) | static_cast<quint8>(data.at(11));

    // mDNS 应答的 QDCOUNT 通常为 0（应答不回显问题段），必须按包头实际值跳过
    const quint16 qdCount = (static_cast<quint8>(data.at(4)) << 8) | static_cast<quint8>(data.at(5));
    int off = 12;
    for (int i = 0; i < qdCount && off + 1 < data.size(); ++i) {
        off = skipDnsName(data, off);
        off += 4; // QTYPE + QCLASS
    }

    const int totalRecords = anCount + nsCount + arCount;
    for (int i = 0; i < totalRecords && off < data.size(); ++i) {
        off = skipDnsName(data, off);          // 名称
        if (off + 10 > data.size()) break;
        const quint16 type = (static_cast<quint8>(data.at(off)) << 8) | static_cast<quint8>(data.at(off + 1));
        const quint16 rdLen = (static_cast<quint8>(data.at(off + 8)) << 8) | static_cast<quint8>(data.at(off + 9));
        const int rdStart = off + 10;
        off = rdStart + rdLen;
        if (type == 33 && rdLen >= 6) { // SRV: prio(2) weight(2) port(2) target
            return (static_cast<quint8>(data.at(rdStart + 4)) << 8) | static_cast<quint8>(data.at(rdStart + 5));
        }
    }
    return 0;
}

// adb connect 成功时 stdout 形如 "connected to 192.168.1.5:5555"
bool isConnectSuccess(const QString &out)
{
    return out.contains("connected to", Qt::CaseInsensitive)
        || out.contains("already connected", Qt::CaseInsensitive);
}

} // namespace

void MdnsQueryWorker::run()
{
    qInfo() << "[adddev] worker run enter" << m_ip;
    QUdpSocket socket;
    const QByteArray query = buildMdnsQuery();
    if (!socket.writeDatagram(query, QHostAddress(m_ip), 5353)) {
        qInfo() << "[adddev] worker writeDatagram FAILED";
        return;
    }
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 1500) {
        if (socket.hasPendingDatagrams()) {
            QByteArray datagram;
            datagram.resize(socket.pendingDatagramSize());
            QHostAddress sender;
            quint16 senderPort = 0;
            socket.readDatagram(datagram.data(), datagram.size(), &sender, &senderPort);
            const quint16 port = parseMdnsSrvPort(datagram);
            qInfo() << "[adddev] worker got datagram" << datagram.size() << "parsed port" << port;
            if (port != 0) {
                m_port = port;
                qInfo() << "[adddev] worker FOUND port" << port << "elapsed" << timer.elapsed() << "ms";
                return;
            }
        } else {
            socket.waitForReadyRead(200);
        }
    }
    qInfo() << "[adddev] worker TIMEOUT, elapsed" << timer.elapsed() << "ms";
}

// ---- WirelessFixService ----

WirelessFixService::WirelessFixService(QObject *parent)
    : QObject(parent)
{
}

void WirelessFixService::appendStep(const QString &text)
{
    qInfo() << "[wirelessfix]" << text;
    m_steps << text;
}

void WirelessFixService::adbExec(const QStringList &args, const QString &serial,
                                 const AdbCallback &onDone, int timeoutMs)
{
    auto *adb = new qsc::AdbProcess(this);
    // done 标记防止超时兜底与真实结束信号双重回调
    const auto done = std::make_shared<bool>(false);
    const auto fire = [this, adb, onDone, done](qsc::AdbProcess::ADB_EXEC_RESULT r) {
        if (*done) {
            return;
        }
        *done = true;
        onDone(r, adb);
        adb->deleteLater();
    };
    connect(adb, &qsc::AdbProcess::adbProcessResult, this,
            [fire](qsc::AdbProcess::ADB_EXEC_RESULT r) {
        // adbProcessResult 会发两次：started(AER_SUCCESS_START) 与 finished(...)，
        // START 只是进程启动信号，不是命令结束
        if (r == qsc::AdbProcess::AER_SUCCESS_START) {
            return;
        }
        fire(r);
    });
    auto *timer = new QTimer(adb);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [fire]() {
        fire(qsc::AdbProcess::AER_ERROR_EXEC); // 超时按失败兜底
    });
    timer->start(timeoutMs);
    adb->execute(serial, args);
}

void WirelessFixService::start(const QString &ip, int scanFrom, int scanTo)
{
    if (m_running) {
        emit finished(QJsonObject{
            {"ok", false}, {"connected", false}, {"error", QStringLiteral("busy")}});
        return;
    }
    m_ip = ip;
    m_scanFrom = scanFrom > 0 ? scanFrom : 30000;
    m_scanTo = scanTo >= m_scanFrom ? scanTo : 65535;
    m_running = true;
    m_steps.clear();
    m_connectAttempts = 0;
    m_deadline.start();
    stepCheckConnected();
}

bool WirelessFixService::checkDeadline()
{
    if (m_deadline.elapsed() < kDeadlineMs) {
        return false;
    }
    emitFailure(QStringLiteral("fix-port timed out after %1s, aborted to free the task slot")
                    .arg(kDeadlineMs / 1000));
    return true;
}

void WirelessFixService::stepCheckConnected()
{
    appendStep(QStringLiteral("check adb devices"));
    adbExec(QStringList() << QStringLiteral("devices"), QString(),
            [this](qsc::AdbProcess::ADB_EXEC_RESULT r, qsc::AdbProcess *adb) {
        if (r == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            const QString out = adb->getStdOut();
            const QString escaped = QRegularExpression::escape(m_ip);
            // unauthorized = 授权框还挂在设备屏幕上
            QRegularExpressionMatch m =
                QRegularExpression(QString("(%1):(\\d+)\\s+unauthorized").arg(escaped),
                                   QRegularExpression::CaseInsensitiveOption).match(out);
            if (m.hasMatch()) {
                emitFailure(QStringLiteral("waiting for authorization on %1:%2, please confirm on the device")
                                .arg(m_ip, m.captured(2)));
                return;
            }
            m = QRegularExpression(QString("(%1):(\\d+)\\s+device\\b").arg(escaped),
                                   QRegularExpression::CaseInsensitiveOption).match(out);
            if (m.hasMatch()) {
                const quint16 port = m.captured(2).toUShort();
                emitSuccess(port == 5555, QString("%1:%2").arg(m_ip).arg(port), port,
                            QStringLiteral("already-connected"));
                return;
            }
        }
        stepMdnsDiscover();
    });
}

void WirelessFixService::stepMdnsDiscover()
{
    appendStep(QStringLiteral("adb mdns services"));
    adbExec(QStringList() << QStringLiteral("mdns") << QStringLiteral("services"), QString(),
            [this](qsc::AdbProcess::ADB_EXEC_RESULT r, qsc::AdbProcess *adb) {
        if (r == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            // 输出格式：adb-XXXX  _adb-tls-connect._tcp  192.168.5.42:37123
            const QStringList lines = adb->getStdOut().split('\n');
            const QRegularExpression reg(QString("(%1):(\\d+)").arg(QRegularExpression::escape(m_ip)));
            for (const QString &line : lines) {
                if (!line.contains(m_ip, Qt::CaseInsensitive)) {
                    continue;
                }
                QRegularExpressionMatch m = reg.match(line);
                if (m.hasMatch()) {
                    const quint16 port = m.captured(2).toUShort();
                    appendStep(QStringLiteral("adb mdns found port %1").arg(port));
                    stepConnectFoundPort(port);
                    return;
                }
            }
        }
        appendStep(QStringLiteral("adb mdns: not found"));
        stepUnicastMdns();
    });
}

void WirelessFixService::stepUnicastMdns()
{
    appendStep(QStringLiteral("unicast mDNS query"));
    auto *worker = new MdnsQueryWorker(m_ip, this);
    connect(worker, &QThread::finished, this, [this, worker]() {
        const quint16 port = worker->foundPort();
        worker->deleteLater();
        if (port != 0) {
            appendStep(QStringLiteral("unicast mdns found port %1").arg(port));
            stepConnectFoundPort(port);
            return;
        }
        appendStep(QStringLiteral("unicast mdns: no answer"));
        stepTryConnect5555();
    });
    worker->start();
}

void WirelessFixService::stepTryConnect5555()
{
    if (checkDeadline()) {
        return;
    }
    appendStep(QStringLiteral("try connect %1:5555").arg(m_ip));
    m_currentVia = QStringLiteral("port5555");
    adbExec(QStringList() << QStringLiteral("connect") << (m_ip + QStringLiteral(":5555")), QString(),
            [this](qsc::AdbProcess::ADB_EXEC_RESULT r, qsc::AdbProcess *adb) {
        if (r == qsc::AdbProcess::AER_SUCCESS_EXEC && isConnectSuccess(adb->getStdOut())) {
            // connect 报成功也可能只是 TCP 通（设备其实在等授权确认），先校验真实状态
            resolveConnectedState(5555, ResolveDirect5555, 5555);
            return;
        }
        appendStep(QStringLiteral("5555 not reachable, scanning"));
        stepScan(m_scanFrom);
    });
}

// 校验刚 connect 的设备的真实状态：adb 报 connected 可能只是 TCP 通
// （设备其实在等授权确认）。lookupPort 是要查状态的端口，contextPort 是
// 原始发现端口（after-fix 成功提示里引用）。
void WirelessFixService::resolveConnectedState(quint16 lookupPort, int resolveMode, quint16 contextPort)
{
    adbExec(QStringList() << QStringLiteral("devices"), QString(),
            [this, lookupPort, resolveMode, contextPort](qsc::AdbProcess::ADB_EXEC_RESULT r,
                                                         qsc::AdbProcess *adb) {
        QString state;
        if (r == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            const QString escaped = QRegularExpression::escape(m_ip);
            const QRegularExpression reg(
                QString("(%1):%2\\s+(\\S+)").arg(escaped).arg(lookupPort),
                QRegularExpression::CaseInsensitiveOption);
            QRegularExpressionMatch m = reg.match(adb->getStdOut());
            if (m.hasMatch()) {
                state = m.captured(1);
            }
        }
        const QString lookupAddr = QString("%1:%2").arg(m_ip).arg(lookupPort);
        if (state == QLatin1String("device")) {
            // 真正可用
            if (resolveMode == ResolveAfterFix) {
                emitSuccess(true, m_ip + QStringLiteral(":5555"), contextPort,
                            QStringLiteral("fixed"));
            } else if (lookupPort == 5555) {
                emitSuccess(true, lookupAddr, contextPort,
                            m_currentVia.isEmpty() ? QStringLiteral("connect") : m_currentVia);
            } else {
                stepFixTo5555(contextPort);
            }
            return;
        }
        if (state == QLatin1String("unauthorized")) {
            // 设备在等用户点授权确认：终态，不再重扫（避免反复弹框/独占任务槽）
            emitFailure(QStringLiteral("waiting for authorization on %1, please confirm on the device")
                            .arg(lookupAddr));
            return;
        }
        // offline / 不在列表：当作连接失败处理
        if (resolveMode == ResolveDirect5555) {
            appendStep(QStringLiteral("5555 not reachable, scanning"));
            stepScan(m_scanFrom);
        } else if (resolveMode == ResolveFoundPort) {
            appendStep(QStringLiteral("connect %1 failed, resume scan from %2")
                           .arg(lookupPort).arg(lookupPort + 1));
            adbExec(QStringList() << QStringLiteral("disconnect") << lookupAddr, QString(),
                    [this, lookupPort](qsc::AdbProcess::ADB_EXEC_RESULT, qsc::AdbProcess *) {
                stepScan(lookupPort + 1);
            }, 5000);
        } else { // ResolveAfterFix
            emitSuccess(false, QString("%1:%2").arg(m_ip).arg(contextPort), contextPort,
                        QStringLiteral("5555-connect-failed"));
        }
    });
}

// connect 挂起期间的授权探测：设备若弹出授权框，adb devices 会出现
// unauthorized 状态——立即终止（杀掉挂起的 connect），返回终态提示，
// 不再重扫，避免反复向手机刷授权弹框并独占任务槽
void WirelessFixService::pollAuthPending(qsc::AdbProcess *connectAdb,
                                         const std::function<void()> &abortAuth, quint16 port)
{
    auto *pollTimer = new QTimer(connectAdb); // 挂在 connect 进程上，随其销毁
    const auto polls = std::make_shared<int>(0);
    const QPointer<QTimer> timerGuard(pollTimer);
    connect(pollTimer, &QTimer::timeout, this,
            [this, connectAdb, abortAuth, port, polls, timerGuard]() {
        if (!timerGuard || *polls >= 3) {
            if (timerGuard) {
                timerGuard->stop();
            }
            return;
        }
        ++(*polls);
        adbExec(QStringList() << QStringLiteral("devices"), QString(),
                [this, connectAdb, abortAuth, port, timerGuard](qsc::AdbProcess::ADB_EXEC_RESULT r,
                                                               qsc::AdbProcess *adb) {
            adb->deleteLater();
            if (!m_running || r != qsc::AdbProcess::AER_SUCCESS_EXEC || !timerGuard) {
                return;
            }
            const QString escaped = QRegularExpression::escape(m_ip);
            const QRegularExpression reg(
                QString("(%1):%2\\s+unauthorized").arg(escaped).arg(port),
                QRegularExpression::CaseInsensitiveOption);
            if (reg.match(adb->getStdOut()).hasMatch()) {
                timerGuard->stop();
                appendStep(QStringLiteral("device waiting for authorization, aborting"));
                connectAdb->kill(); // 杀掉挂起的 connect；emit 单发保护防双回调
                abortAuth();
            }
        }, 4000);
    });
    pollTimer->start(4000);
}

void WirelessFixService::stepScan(int resumeFrom)
{
    if (checkDeadline()) {
        return;
    }
    appendStep(QStringLiteral("scan %1-%2").arg(resumeFrom).arg(m_scanTo));
    auto *scanner = new PortScanner(m_ip, resumeFrom, m_scanTo, this);
    connect(scanner, &PortScanner::finished, this, [this, scanner, resumeFrom]() {
        const quint16 port = scanner->foundPort();
        scanner->deleteLater();
        if (port == 0) {
            emitFailure(QStringLiteral("no open port found on %1 (%2-%3)")
                            .arg(m_ip).arg(resumeFrom).arg(m_scanTo));
            return;
        }
        appendStep(QStringLiteral("scan found open port %1").arg(port));
        stepConnectFoundPort(port);
    });
    scanner->start();
}

void WirelessFixService::stepConnectFoundPort(quint16 port)
{
    if (checkDeadline()) {
        return;
    }
    if (++m_connectAttempts > kMaxConnectAttempts) {
        emitFailure(QStringLiteral("%1 connect attempts all failed on unresponsive ports, giving up")
                        .arg(kMaxConnectAttempts));
        return;
    }
    const QString addr = QString("%1:%2").arg(m_ip).arg(port);
    appendStep(QStringLiteral("adb connect %1").arg(addr));
    m_currentVia = QStringLiteral("connect");

    // 手动管理 connect 进程生命周期：授权探测/超时要能杀掉挂起的 connect
    auto *adb = new qsc::AdbProcess(this);
    const auto done = std::make_shared<bool>(false);
    const auto resolveAfter = [this, adb, done, port, addr](qsc::AdbProcess::ADB_EXEC_RESULT r,
                                                            const QString &out) {
        if (*done) {
            return;
        }
        *done = true;
        adb->deleteLater();
        if (r == qsc::AdbProcess::AER_SUCCESS_EXEC && isConnectSuccess(out)) {
            resolveConnectedState(port, ResolveFoundPort, port);
            return;
        }
        // 失败后补一次授权探测（弹框可能刚出现）：unauthorized 即终态
        adbExec(QStringList() << QStringLiteral("devices"), QString(),
                [this, port, addr](qsc::AdbProcess::ADB_EXEC_RESULT dr, qsc::AdbProcess *dadb) {
            if (dr == qsc::AdbProcess::AER_SUCCESS_EXEC) {
                const QString escaped = QRegularExpression::escape(m_ip);
                const QRegularExpression reg(
                    QString("(%1):%2\\s+unauthorized").arg(escaped).arg(port),
                    QRegularExpression::CaseInsensitiveOption);
                if (reg.match(dadb->getStdOut()).hasMatch()) {
                    emitFailure(QStringLiteral("waiting for authorization on %1, please confirm on the device")
                                    .arg(addr));
                    return;
                }
            }
            appendStep(QStringLiteral("connect %1 failed, resume scan from %2").arg(port).arg(port + 1));
            adbExec(QStringList() << QStringLiteral("disconnect") << addr, QString(),
                    [this, port](qsc::AdbProcess::ADB_EXEC_RESULT, qsc::AdbProcess *) {
                stepScan(port + 1);
            }, 5000);
        });
    };
    connect(adb, &qsc::AdbProcess::adbProcessResult, this,
            [resolveAfter, adb](qsc::AdbProcess::ADB_EXEC_RESULT r) {
        if (r == qsc::AdbProcess::AER_SUCCESS_START) {
            return;
        }
        resolveAfter(r, adb->getStdOut());
    });
    auto *watchdog = new QTimer(adb);
    watchdog->setSingleShot(true);
    connect(watchdog, &QTimer::timeout, this, [resolveAfter, adb, watchdog]() {
        watchdog->stop();
        adb->kill(); // 挂起的 connect 按 adb 超时失败处理
        resolveAfter(qsc::AdbProcess::AER_ERROR_EXEC, QString());
    });
    watchdog->start(15000);
    adb->execute(QString(), QStringList() << QStringLiteral("connect") << addr);

    // 挂起期间轮询授权状态，等授权确认时尽早终止
    pollAuthPending(adb, [this, port, addr]() {
        emitFailure(QStringLiteral("waiting for authorization on %1, please confirm on the device")
                        .arg(addr));
    }, port);
}

void WirelessFixService::stepFixTo5555(quint16 foundPort)
{
    if (checkDeadline()) {
        return;
    }
    const QString serial = QString("%1:%2").arg(m_ip).arg(foundPort);
    appendStep(QStringLiteral("tcpip 5555 on %1").arg(serial));
    adbExec(QStringList() << QStringLiteral("tcpip") << QStringLiteral("5555"), serial,
            [this, foundPort, serial](qsc::AdbProcess::ADB_EXEC_RESULT r, qsc::AdbProcess *) {
        if (r != qsc::AdbProcess::AER_SUCCESS_EXEC) {
            emitSuccess(false, serial, foundPort, QStringLiteral("tcpip-failed"));
            return;
        }
        // 断开旧端口后连 5555（无论 disconnect 成败都继续）
        adbExec(QStringList() << QStringLiteral("disconnect") << serial, QString(),
                [this, foundPort](qsc::AdbProcess::ADB_EXEC_RESULT, qsc::AdbProcess *) {
            stepConnect5555(foundPort);
        }, 5000);
    });
}

void WirelessFixService::stepConnect5555(quint16 foundPort)
{
    if (checkDeadline()) {
        return;
    }
    appendStep(QStringLiteral("connect %1:5555 after fix").arg(m_ip));
    m_currentVia = QStringLiteral("fixed");
    adbExec(QStringList() << QStringLiteral("connect") << (m_ip + QStringLiteral(":5555")), QString(),
            [this, foundPort](qsc::AdbProcess::ADB_EXEC_RESULT r, qsc::AdbProcess *adb) {
        if (r == qsc::AdbProcess::AER_SUCCESS_EXEC && isConnectSuccess(adb->getStdOut())) {
            // 校验真实状态： unauthorized（5555 授权框没人点）按等授权终态返回
            resolveConnectedState(5555, ResolveAfterFix, foundPort);
            return;
        }
        emitSuccess(false, QString("%1:%2").arg(m_ip).arg(foundPort), foundPort,
                    QStringLiteral("5555-connect-failed"));
    });
}

void WirelessFixService::emitSuccess(bool fixed, const QString &serial, quint16 foundPort, const QString &via)
{
    if (!m_running) {
        return; // 授权探测等分支已结束流程，防双发
    }
    QJsonObject out;
    out.insert("ok", true);
    out.insert("connected", true);
    out.insert("fixed", fixed);
    out.insert("serial", serial);
    out.insert("foundPort", foundPort);
    out.insert("via", via);
    out.insert("steps", QJsonArray::fromStringList(m_steps));
    m_running = false;
    qInfo() << "[wirelessfix] done:" << serial << "fixed:" << fixed << "via:" << via;
    emit finished(out);
}

void WirelessFixService::emitFailure(const QString &error)
{
    if (!m_running) {
        return; // 授权探测等分支已结束流程，防双发
    }
    QJsonObject out;
    out.insert("ok", false);
    out.insert("connected", false);
    out.insert("error", error);
    out.insert("steps", QJsonArray::fromStringList(m_steps));
    m_running = false;
    qInfo() << "[wirelessfix] failed:" << error;
    emit finished(out);
}
