#include "cliengine.h"
#include "portfixer.h"

#include <QCoreApplication>
#include <QDebug>
#include <QEventLoop>
#include <QFileInfo>
#include <QTimer>

#include "config.h"

#include "../QtScrcpyCore/include/adbprocess.h"

#ifdef Q_OS_WIN32
#include <windows.h>
#endif

// GUI 子系统程序里 qInfo 默认不接 stdout（走 OutputDebugString），CLI 输出
// 会被丢掉。自装消息处理器把所有日志写到 stdout 并立即 flush——重定向到
// 文件/管道、cmd 直接运行两种场景都可达，且与 Linux 行为一致。
static void cliMessageHandler(QtMsgType, const QMessageLogContext &, const QString &msg)
{
    const QByteArray line = msg.toLocal8Bit() + '\n';
    fwrite(line.constData(), 1, line.size(), stdout);
    fflush(stdout);
}

// 直接在 cmd/PowerShell 里运行时，GUI 程序没有继承控制台的 stdout 句柄，
// 写 stdout 看不见；接管父进程控制台后输出可见。stdout 已被重定向到
// 文件/管道时不动它（AttachConsole 的 CONOUT$ 反而会抢走输出）。
#ifdef Q_OS_WIN32
static void setupCliConsole()
{
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    const DWORD fileType = (h && h != INVALID_HANDLE_VALUE) ? GetFileType(h) : FILE_TYPE_UNKNOWN;
    const bool redirected = (fileType == FILE_TYPE_DISK || fileType == FILE_TYPE_PIPE);
    if (!redirected && AttachConsole(ATTACH_PARENT_PROCESS)) {
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
    }
}
#endif

CliEngine::CliEngine(QObject *parent)
    : QObject(parent)
{
}

int CliEngine::run(const QStringList &args)
{
    return parseAndDispatch(args);
}

int CliEngine::parseAndDispatch(const QStringList &args)
{
    if (args.isEmpty()) {
        printHelp();
        return 2;
    }

    const QString cmd = args.first().trimmed().toLower();
    QStringList rest = args;
    rest.removeFirst();

    if ("help" == cmd || "--help" == cmd || "-h" == cmd) {
        printHelp();
        return 0;
    }
    if ("devices" == cmd) {
        return cmdDevices(rest);
    }
    if ("connect" == cmd) {
        return cmdConnect(rest);
    }
    if ("install" == cmd) {
        return cmdInstall(rest);
    }
    if ("fix-port" == cmd) {
        return cmdFixPort(rest);
    }

    qWarning() << "unknown command:" << cmd;
    printHelp();
    return 2;
}

void CliEngine::printHelp() const
{
    qInfo("QtScrcpy CLI");
    qInfo("usage: QtScrcpy <command> [options]");
    qInfo();
    qInfo("commands:");
    qInfo("  devices                      list adb devices (serial and state)");
    qInfo("  connect <ip[:port]>         connect a wireless device");
    qInfo("  install <apk> [serial...]   install apk to devices (all if no serial)");
    qInfo("  fix-port <serial>           fix wireless device port (tcpip 5555, then scan)");
    qInfo("  help                        show this help");
    qInfo();
    qInfo("options:");
    qInfo("  --adb <path>                override adb executable path");
    qInfo("  --scan-from <port>          fix-port scan lower bound (with --scan-to)");
    qInfo("  --scan-to <port>            fix-port scan upper bound");
}

int CliEngine::cmdDevices(const QStringList &args)
{
    Q_UNUSED(args);

    const AdbResult result = runAdb("", QStringList() << "devices", 30000);
    if (!result.ok) {
        qWarning() << "adb devices failed:" << result.err;
        return 1;
    }

    const auto devices = parseDevices(result.out);
    if (devices.isEmpty()) {
        qInfo("no device");
        return 0;
    }

    for (const auto &device : devices) {
        // 输出 "serial\tstate"，制表符分隔便于脚本解析
        qInfo() << (device.first + "\t" + device.second);
    }
    return 0;
}

int CliEngine::cmdConnect(const QStringList &args)
{
    if (args.isEmpty()) {
        qWarning() << "usage: connect <ip[:port]>";
        return 2;
    }

    const QString addr = args.first().trimmed();
    if (addr.isEmpty()) {
        qWarning() << "usage: connect <ip[:port]>";
        return 2;
    }

    const AdbResult result = runAdb("", QStringList() << "connect" << addr, 30000);
    if (!result.ok) {
        qWarning() << "adb connect failed:" << result.err;
        return 1;
    }

    qInfo() << result.out.trimmed();
    if (result.execOk && result.out.contains("connected to", Qt::CaseInsensitive)) {
        return 0;
    }
    return 1;
}

int CliEngine::cmdInstall(const QStringList &args)
{
    if (args.isEmpty()) {
        qWarning() << "usage: install <apk> [serial...]";
        return 2;
    }

    const QString apk = args.first().trimmed();
    if (!QFileInfo(apk).isFile()) {
        qWarning() << "apk not found:" << apk;
        return 2;
    }

    QStringList serials = args;
    serials.removeFirst();
    for (QString &s : serials) {
        s = s.trimmed();
    }
    serials.removeAll("");

    // 没给 serial：装到全部已连接设备
    if (serials.isEmpty()) {
        const AdbResult result = runAdb("", QStringList() << "devices", 30000);
        if (!result.ok) {
            qWarning() << "adb devices failed:" << result.err;
            return 1;
        }
        for (const auto &device : parseDevices(result.out)) {
            if ("device" == device.second) {
                serials << device.first;
            }
        }
    }

    if (serials.isEmpty()) {
        qWarning() << "no device to install";
        return 1;
    }

    int failed = 0;
    for (const QString &serial : serials) {
        qInfo() << "install to" << serial << "...";
        const AdbResult result = runAdb(serial, QStringList() << "install" << "-r" << apk, 120000);
        if (result.ok && result.execOk) {
            qInfo() << result.out.trimmed();
        } else {
            ++failed;
            qWarning() << "install failed on" << serial << ":" << result.err.trimmed();
            if (!result.out.trimmed().isEmpty()) {
                qWarning() << result.out.trimmed();
            }
        }
    }

    if (failed > 0) {
        qWarning() << failed << "device(s) failed";
        return 1;
    }
    return 0;
}

int CliEngine::cmdFixPort(const QStringList &args)
{
    QString serial;
    int scanFrom = 0;
    int scanTo = 0;

    for (int i = 0; i < args.size(); ++i) {
        const QString arg = args.at(i);
        if ("--scan-from" == arg && i + 1 < args.size()) {
            scanFrom = args.at(++i).toInt();
        } else if ("--scan-to" == arg && i + 1 < args.size()) {
            scanTo = args.at(++i).toInt();
        } else if (serial.isEmpty()) {
            serial = arg;
        }
    }

    if (serial.isEmpty()) {
        qWarning() << "usage: fix-port <serial> [--scan-from <port>] [--scan-to <port>]";
        return 2;
    }

    QEventLoop loop;
    PortFixer fixer;
    int exitCode = 1;
    connect(&fixer, &PortFixer::finished, &loop, [&loop, &exitCode](bool success, const QString &message) {
        if (success) {
            qInfo() << message;
            exitCode = 0;
        } else {
            qWarning() << message;
            exitCode = 1;
        }
        loop.quit();
    });

    // 兜底超时：避免 adb 无响应时 CLI 挂死
    QTimer timeout;
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, &loop, [&loop]() {
        qWarning() << "fix-port timeout";
        loop.quit();
    });
    timeout.start(180000);

    fixer.fixPort(serial, scanFrom, scanTo);
    loop.exec();
    return exitCode;
}

CliEngine::AdbResult CliEngine::runAdb(const QString &serial, const QStringList &args, int timeoutMs)
{
    AdbResult result;
    qsc::AdbProcess adb;
    QEventLoop loop;

    // adbProcessResult 会发两次：started(AER_SUCCESS_START) 与 finished(SUCCESS_EXEC/ERROR_*)，
    // 只有非 START 的结果才是命令结束信号。
    connect(&adb, &qsc::AdbProcess::adbProcessResult, &loop, [&adb, &result, &loop](qsc::AdbProcess::ADB_EXEC_RESULT r) {
        if (qsc::AdbProcess::AER_SUCCESS_START == r) {
            return;
        }
        result.ok = true;
        result.execOk = (qsc::AdbProcess::AER_SUCCESS_EXEC == r);
        result.missingBinary = (qsc::AdbProcess::AER_ERROR_MISSING_BINARY == r);
        result.out = adb.getStdOut();
        result.err = adb.getErrorOut();
        if (result.missingBinary && result.err.isEmpty()) {
            // adb 可执行文件找不到，给出可读错误而不是空消息
            result.err = "adb not found, check AdbPath in config or use --adb <path>";
        }
        loop.quit();
    });

    QTimer timeout;
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, &loop, [&adb, &result, &loop]() {
        result.ok = false;
        result.execOk = false;
        result.err = "adb timeout";
        adb.kill();
        loop.quit();
    });
    timeout.start(timeoutMs);

    adb.execute(serial, args);
    loop.exec();

    return result;
}

QVector<QPair<QString, QString> > CliEngine::parseDevices(const QString &out) const
{
    QVector<QPair<QString, QString> > devices;
    const QStringList lines = out.split('\n');
    for (QString line : lines) {
        // adb devices 输出形如 "P7C0218510000537\tdevice"，Windows 下行尾带 \r
        line.remove('\r');
        // adb devices 输出形如 "P7C0218510000537\tdevice"
        const QStringList cols = line.split('\t');
        if (2 == cols.size() && !cols.first().trimmed().isEmpty()
            && cols.first() != "List of devices attached") {
            devices << qMakePair(cols.first().trimmed(), cols.last().trimmed());
        }
    }
    return devices;
}

int runCli(int argc, char *argv[])
{
#ifdef Q_OS_WIN32
    setupCliConsole();
#endif
    qInstallMessageHandler(cliMessageHandler);

    // Config/QSettings 依赖 organization/app name，先设置再取单例
    QCoreApplication::setOrganizationName("QtScrcpy");
    QCoreApplication::setApplicationName("QtScrcpy");

    QCoreApplication app(argc, argv);

    Config::getInstance();
    qsc::AdbProcess::setAdbPath(Config::getInstance().getAdbPath());

    QStringList args;
    for (int i = 1; i < argc; ++i) {
        args << QString::fromLocal8Bit(argv[i]);
    }

    // 全局选项 --adb <path>：覆盖配置里的 adb 路径（从参数里剔除，不传给子命令）
    for (int i = 0; i < args.size(); ++i) {
        if ("--adb" == args.at(i) && i + 1 < args.size()) {
            qsc::AdbProcess::setAdbPath(args.at(i + 1));
            args.removeAt(i + 1);
            args.removeAt(i);
            break;
        }
    }

    CliEngine engine;
    return engine.run(args);
}
