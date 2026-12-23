#include "portfixer.h"

#include <QDebug>
#include <QRegularExpression>

#include "../QtScrcpyCore/include/adbprocess.h"

namespace {
// adb connect 成功时 stdout 形如 "connected to 192.168.1.5:5555"
bool isConnectSuccess(const QString &out)
{
    return out.contains("connected to", Qt::CaseInsensitive) || out.contains("already connected", Qt::CaseInsensitive);
}
}

PortFixer::PortFixer(QObject *parent)
    : QObject(parent)
{
}

void PortFixer::fixPort(const QString &serial, int scanFrom, int scanTo)
{
    if (m_running) {
        emit finished(false, QString("PortFixer: busy"));
        return;
    }

    m_serial = serial.trimmed();
    if (m_serial.isEmpty()) {
        emit finished(false, QString("PortFixer: serial is empty"));
        return;
    }

    m_running = true;
    m_scanFrom = scanFrom;
    m_scanTo = scanTo;
    tryReconnectThenTcpip();
}

void PortFixer::tryReconnectThenTcpip()
{
    // serial 是 ip:port 形式时先尝试 adb connect：设备只是从 adb 列表掉线
    // （如手机休眠重启 adbd、PC 重启）时一步就能复活，tcpip 才能继续；
    // USB serial 或 connect 失败则直接进入 tcpip 步骤
    QRegularExpression ipExp("([0-9]{1,3}\\.[0-9]{1,3}\\.[0-9]{1,3}\\.[0-9]{1,3}):([0-9]{1,5})");
    if (!ipExp.match(m_serial).hasMatch()) {
        tryTcpip5555();
        return;
    }

    qInfo() << "PortFixer: reconnect" << m_serial << "first";
    qsc::AdbProcess *adb = new qsc::AdbProcess(this);
    connect(adb, &qsc::AdbProcess::adbProcessResult, this, [this, adb](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        if (qsc::AdbProcess::AER_SUCCESS_START == result) {
            return;
        }
        const QString out = adb->getStdOut();
        delete adb;
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC && isConnectSuccess(out)) {
            qInfo() << "PortFixer: reconnected" << m_serial;
        } else {
            qInfo() << "PortFixer: reconnect failed, continue anyway";
        }
        tryTcpip5555();
    });
    QStringList args;
    args << "connect" << m_serial;
    adb->execute("", args);
}

void PortFixer::tryTcpip5555()
{
    // 第一步：尝试固定端口 5555
    qInfo() << "PortFixer: try tcpip 5555 on" << m_serial;
    qsc::AdbProcess *adb = new qsc::AdbProcess(this);
    connect(adb, &qsc::AdbProcess::adbProcessResult, this, [this, adb](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        // adbProcessResult 会发两次：started(AER_SUCCESS_START) 与 finished(SUCCESS_EXEC/ERROR_*)，
        // 只有非 START 的结果才是命令结束信号
        if (qsc::AdbProcess::AER_SUCCESS_START == result) {
            return;
        }
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            // tcpip 5555 成功，设备重启 adbd 后监听固定端口
            delete adb;
            succeed(QString("tcpip 5555 ok, port fixed to 5555"));
            return;
        }
        // 失败：解析 ip:port，走实际端口探测
        delete adb;

        QRegularExpression ipExp("([0-9]{1,3}\\.[0-9]{1,3}\\.[0-9]{1,3}\\.[0-9]{1,3}):([0-9]{1,5})");
        QRegularExpressionMatch match = ipExp.match(m_serial);
        if (!match.hasMatch()) {
            fail(QString("tcpip 5555 failed and serial '%1' is not ip:port form, cannot resolve actual port").arg(m_serial));
            return;
        }

        bool portOk = false;
        const int currentPortNum = match.captured(2).toInt(&portOk);
        if (!portOk || currentPortNum <= 0 || currentPortNum > 65535) {
            fail(QString("tcpip 5555 failed and port in serial '%1' is invalid").arg(m_serial));
            return;
        }
        m_ip = match.captured(1);
        const QString currentPort = match.captured(2);

        m_candidates.clear();
        m_candidates << currentPort; // 当前实际端口优先
        if (m_scanFrom > 0 && m_scanTo >= m_scanFrom) {
            // 上界封顶 65535，避免无效端口长时间串行探测
            const int scanToCapped = qMin(m_scanTo, 65535);
            for (int port = m_scanFrom; port <= scanToCapped; ++port) {
                const QString portStr = QString::number(port);
                if (portStr != currentPort && !m_candidates.contains(portStr)) {
                    m_candidates << portStr;
                }
            }
        }
        if (m_candidates.isEmpty()) {
            m_candidates << "5555";
        }

        qInfo() << "PortFixer: tcpip 5555 failed, scan ports on" << m_ip
                << "candidates:" << m_candidates;
        tryNextCandidate();
    });

    QStringList args;
    args << "tcpip";
    args << "5555";
    adb->execute(m_serial, args);
}

void PortFixer::tryNextCandidate()
{
    if (m_candidates.isEmpty()) {
        fail(QString("no open port found on %1").arg(m_ip));
        return;
    }

    const QString port = m_candidates.takeFirst();
    qInfo() << "PortFixer: probe" << m_ip << ":" << port;

    qsc::AdbProcess *adb = new qsc::AdbProcess(this);
    connect(adb, &qsc::AdbProcess::adbProcessResult, this, [this, adb, port](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        // 先取输出再释放 adb，避免 use-after-free
        const QString out = adb->getStdOut();
        delete adb;
        // adbProcessResult 会发两次：started(AER_SUCCESS_START) 与 finished(SUCCESS_EXEC/ERROR_*)，
        // START 只是进程启动信号，不是探测结果，忽略后等待真正的结束信号
        if (qsc::AdbProcess::AER_SUCCESS_START == result) {
            return;
        }
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC && isConnectSuccess(out)) {
            succeed(QString("actual open port is %1").arg(port));
            return;
        }
        if (result == qsc::AdbProcess::AER_ERROR_MISSING_BINARY) {
            fail("adb not found");
            return;
        }
        // 该端口不通或连接失败，继续下一个候选
        tryNextCandidate();
    });

    QStringList args;
    args << "connect";
    args << QString("%1:%2").arg(m_ip, port);
    adb->execute("", args);
}

void PortFixer::fail(const QString &message)
{
    m_running = false;
    emit finished(false, message);
}

void PortFixer::succeed(const QString &message)
{
    m_running = false;
    emit finished(true, message);
}

