#ifndef CLIENGINE_H
#define CLIENGINE_H

#include <QObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

/**
 * @brief CliEngine QtScrcpy 命令行引擎。
 *
 * 子命令：
 *   devices                          列出 adb 设备（serial + 状态）
 *   connect <ip[:port]>              无线连接设备
 *   install <apk> [serial...]        安装 apk（不给 serial 则装到全部设备）
 *   fix-port <serial>                修正无线设备端口（先 tcpip 5555，失败探测实际端口）
 *   help                             帮助
 *
 * 只使用 QCoreApplication（无 GUI），adb 交互复用 qsc::AdbProcess，
 * 配置复用 Config 单例。同步执行：内部用 QEventLoop 驱动 Qt 事件循环，
 * 等 adb 命令结束后返回退出码。
 */
class CliEngine : public QObject
{
    Q_OBJECT
public:
    explicit CliEngine(QObject *parent = nullptr);

    /**
     * @brief 解析并执行一条 CLI 命令（argv 不含程序名）。
     * @param args 命令行参数
     * @return 进程退出码：0 成功，1 失败，2 用法错误
     */
    int run(const QStringList &args);

private:
    struct AdbResult
    {
        bool ok = false;     // adb 是否正常结束（不代表命令成功）
        bool execOk = false; // 命令本身是否成功（exit 0）
        bool missingBinary = false;
        QString out;
        QString err;
    };

    int parseAndDispatch(const QStringList &args);
    void printHelp() const;

    int cmdDevices(const QStringList &args);
    int cmdConnect(const QStringList &args);
    int cmdInstall(const QStringList &args);
    int cmdFixPort(const QStringList &args);

    /// 同步执行一条 adb 命令，返回结果；内部驱动事件循环
    AdbResult runAdb(const QString &serial, const QStringList &args, int timeoutMs = 60000);

    /// 从 adb devices stdout 解析 "serial\tstate" 列表
    // 参数名不能用 stdout：MinGW 头文件里 stdout 是宏，会破坏解析
    QVector<QPair<QString, QString> > parseDevices(const QString &out) const;
};

/**
 * @brief CLI 入口：创建 QCoreApplication（无 GUI），初始化 adb 路径后分发。
 * @return 进程退出码
 */
int runCli(int argc, char *argv[]);

#endif // CLIENGINE_H
