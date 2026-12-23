#ifndef PORTFIXER_H
#define PORTFIXER_H

#include <QObject>
#include <QString>
#include <QStringList>

/**
 * @brief PortFixer 无线设备端口修正（CLI 实现）。
 *
 * 流程（与方案一致）：
 * 1. 先尝试 adb -s <serial> tcpip 5555，能固定端口的设备直接落 5555；
 * 2. tcpip 5555 失败时（设备不支持固定端口），从已连接 serial 的 ip:port
 *    解析当前实际端口；
 * 3. 依次用 adb connect ip:<port> 探测候选端口（默认当前端口 + 5555，
 *    可用 --scan-from/--scan-to 指定范围），确认实际开放端口后汇报。
 *
 * 只依赖 qsc::AdbProcess，不依赖任何 UI；与 QtScrcpy/devicemanage 的
 * DeviceManager 逻辑同源，后续可由 DeviceManager 统一实现后替换。
 */
class PortFixer : public QObject
{
    Q_OBJECT
public:
    explicit PortFixer(QObject *parent = nullptr);

    /**
     * @brief 开始修正一台设备的端口。
     * @param serial 已连接设备 serial（USB serial 或 ip:port 形态）
     * @param scanFrom 端口扫描下界（含），<=0 表示不额外扫描
     * @param scanTo 端口扫描上界（含）
     */
    void fixPort(const QString &serial, int scanFrom = 0, int scanTo = 0);

    /// 是否正在执行
    bool isRunning() const { return m_running; }

signals:
    /// 结束：(success, message)。message 面向 CLI 输出
    void finished(bool success, const QString &message);

private:
    void tryReconnectThenTcpip();
    void tryTcpip5555();
    void tryNextCandidate();
    void fail(const QString &message);
    void succeed(const QString &message);

private:
    bool m_running = false;
    QString m_serial;
    QString m_ip;             // 从 serial 解析出的 ip
    int m_scanFrom = 0;       // 端口扫描下界（--scan-from）
    int m_scanTo = 0;         // 端口扫描上界（--scan-to）
    QStringList m_candidates; // 待探测端口队列（字符串形式）
};

#endif // PORTFIXER_H
