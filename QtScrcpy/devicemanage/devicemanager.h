#ifndef DEVICEMANAGER_H
#define DEVICEMANAGER_H

#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>

#include "adbprocess.h"

class QTcpSocket;

///
/// \brief DeviceManager 无线设备管理核心逻辑
///
/// 职责：
///   1. 枚举无线设备（ip:port 形态 serial）
///   2. 对每台设备先尝试 adb -s serial tcpip 5555，能固定端口的直接落 5555
///   3. tcpip 5555 失败的（设备不支持固定端口），从已连接 serial 的 ip:port
///      解析当前实际端口，扫描/确认实际开放端口后再处理
///   4. 记录设备端口表并暴露 API
///
/// 逻辑与 UI 分离：类不依赖 dialog.ui。
///
class DeviceManager : public QObject
{
    Q_OBJECT
public:
    static DeviceManager& instance();

    /// 启动枚举无线设备流程（异步，完成后发出 wirelessDevicesEnumerated 信号）
    void enumerateWirelessDevices();

    /// 获取已记录的设备端口表（serial -> port）
    QMap<QString, quint16> getDevicePortTable() const;

    /// 获取指定设备的端口，未记录返回 0
    quint16 getDevicePort(const QString& serial) const;

    /// 清除端口表
    void clearPortTable();

    /// 从 ip:port 形态的 serial 解析 IP 和端口
    /// \return 成功返回 true，serial 不是 ip:port 形态返回 false
    static bool parseIpPort(const QString& serial, QString& ip, quint16& port);

signals:
    /// 枚举完成，携带所有无线设备 serial 列表
    void wirelessDevicesEnumerated(const QStringList& devices);

    /// 单台设备端口已确定
    void devicePortResolved(const QString& serial, quint16 port);

    /// 所有设备处理完毕
    void allDevicesProcessed();

private slots:
    void onAdbResult(qsc::AdbProcess::ADB_EXEC_RESULT result);

private:
    DeviceManager(QObject* parent = nullptr);
    ~DeviceManager();

    /// 处理下一台设备
    void processNextDevice();

    /// 尝试 tcpip 5555 固定端口
    void fixPort5555(const QString& serial);

    /// 扫描并确认 ip 上端口是否开放
    /// \return 开放端口编号，0 表示未开放
    quint16 scanAndConfirmPort(const QString& ip, quint16 port);

    /// 确认端口后记录并发出信号
    void recordPort(const QString& serial, quint16 port);

    enum State {
        StateIdle,
        StateEnumerating,
        StateFixingPort,
    };

    qsc::AdbProcess m_adb;
    QMap<QString, quint16> m_devicePortTable;
    QStringList m_pendingSerials;
    int m_currentIndex = -1;
    State m_state = StateIdle;
    QString m_currentSerial;
    QTcpSocket* m_scanSocket = nullptr;
};

#endif // DEVICEMANAGER_H
