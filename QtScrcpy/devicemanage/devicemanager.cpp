#include "devicemanager.h"

#include <QDebug>
#include <QHostAddress>
#include <QRegularExpression>
#include <QTcpSocket>

DeviceManager& DeviceManager::instance()
{
    static DeviceManager dm;
    return dm;
}

DeviceManager::DeviceManager(QObject* parent)
    : QObject(parent)
{
    connect(&m_adb, &qsc::AdbProcess::adbProcessResult,
            this, &DeviceManager::onAdbResult);
}

DeviceManager::~DeviceManager()
{
    if (m_scanSocket) {
        m_scanSocket->abort();
        delete m_scanSocket;
        m_scanSocket = nullptr;
    }
}

bool DeviceManager::parseIpPort(const QString& serial, QString& ip, quint16& port)
{
    // 匹配 ip:port 形态，如 192.168.1.100:5555
    // 注意：QStringLiteral 展开为窄字符串字面量，\d/\. 需写成 \\d/\\.
    static QRegularExpression reg(
        QStringLiteral("^([0-9]{1,3}\\.[0-9]{1,3}\\.[0-9]{1,3}\\.[0-9]{1,3}):([0-9]{1,5})$"));
    QRegularExpressionMatch match = reg.match(serial);
    if (!match.hasMatch()) {
        return false;
    }
    ip = match.captured(1);
    bool ok = false;
    int portNum = match.captured(2).toInt(&ok);
    if (!ok || portNum <= 0 || portNum > 65535) {
        return false;
    }
    port = static_cast<quint16>(portNum);
    return true;
}

void DeviceManager::enumerateWirelessDevices()
{
    m_pendingSerials.clear();
    m_currentIndex = -1;
    m_state = StateEnumerating;
    m_adb.execute("", QStringList() << "devices");
}

QMap<QString, quint16> DeviceManager::getDevicePortTable() const
{
    return m_devicePortTable;
}

quint16 DeviceManager::getDevicePort(const QString& serial) const
{
    return m_devicePortTable.value(serial, 0);
}

void DeviceManager::clearPortTable()
{
    m_devicePortTable.clear();
}

void DeviceManager::onAdbResult(qsc::AdbProcess::ADB_EXEC_RESULT result)
{
    // adbProcessResult 会发两次：started(AER_SUCCESS_START) 与 finished(SUCCESS_EXEC/ERROR_*)。
    // START 只是进程启动信号，不是命令结束信号——若不过滤，tcpip 的 START 会被
    // StateFixingPort 当作 tcpip 失败走扫描分支，其 EXEC 稍后到达时状态已推进，
    // 会把 5555 的错误记到下一台设备上。
    if (result == qsc::AdbProcess::AER_SUCCESS_START) {
        return;
    }
    switch (m_state) {
    case StateEnumerating:
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            QStringList allSerials = m_adb.getDevicesSerialFromStdOut();
            // 过滤出 ip:port 形态的无线设备
            for (const QString& s : allSerials) {
                QString ip;
                quint16 port;
                if (parseIpPort(s, ip, port)) {
                    m_pendingSerials.append(s);
                }
            }
            emit wirelessDevicesEnumerated(m_pendingSerials);
            m_currentIndex = -1;
            processNextDevice();
        }
        break;

    case StateFixingPort:
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            // tcpip 5555 成功，端口固定为 5555
            recordPort(m_currentSerial, 5555);
            processNextDevice();
        } else {
            // tcpip 5555 失败，设备不支持固定端口
            // 从 serial 的 ip:port 解析当前实际端口
            QString ip;
            quint16 port;
            if (parseIpPort(m_currentSerial, ip, port)) {
                // 扫描确认实际开放端口
                quint16 confirmed = scanAndConfirmPort(ip, port);
                if (confirmed > 0) {
                    recordPort(m_currentSerial, confirmed);
                } else {
                    qWarning() << "DeviceManager: port scan failed for"
                               << m_currentSerial;
                }
                processNextDevice();
            } else {
                qWarning() << "DeviceManager: cannot parse ip:port from"
                           << m_currentSerial;
                processNextDevice();
            }
        }
        break;

    default:
        break;
    }
}

void DeviceManager::processNextDevice()
{
    m_currentIndex++;
    if (m_currentIndex >= m_pendingSerials.size()) {
        m_state = StateIdle;
        emit allDevicesProcessed();
        return;
    }

    m_currentSerial = m_pendingSerials.at(m_currentIndex);
    fixPort5555(m_currentSerial);
}

void DeviceManager::fixPort5555(const QString& serial)
{
    m_state = StateFixingPort;
    QStringList args;
    args << "tcpip" << "5555";
    m_adb.execute(serial, args);
}

quint16 DeviceManager::scanAndConfirmPort(const QString& ip, quint16 port)
{
    // 用 TCP connect 确认端口是否开放
    if (!m_scanSocket) {
        m_scanSocket = new QTcpSocket(this);
    }
    m_scanSocket->abort();

    QHostAddress addr(ip);
    if (addr.isNull()) {
        return 0;
    }

    m_scanSocket->connectToHost(addr, port);
    if (!m_scanSocket->waitForConnected(3000)) {
        qWarning() << "DeviceManager: port" << port << "not open on" << ip
                   << ":" << m_scanSocket->errorString();
        return 0;
    }
    m_scanSocket->disconnectFromHost();
    m_scanSocket->waitForDisconnected(1000);
    return port;
}

void DeviceManager::recordPort(const QString& serial, quint16 port)
{
    m_devicePortTable[serial] = port;
    emit devicePortResolved(serial, port);
}
