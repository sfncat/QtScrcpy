#include "mcp_tools.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QEventLoop>
#include <QTimer>

#include "adbprocess.h"
#include "QtScrcpyCore.h"

namespace mcp {

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

QJsonObject Tools::errorResult(const QString &message)
{
    QJsonObject content;
    content.insert("isError", true);
    QJsonArray arr;
    QJsonObject item;
    item.insert("type", "text");
    item.insert("text", message);
    arr.append(item);
    content.insert("content", arr);
    return content;
}

int Tools::runAdbBlocking(qsc::AdbProcess *adb,
                          const QString &serial,
                          const QStringList &args,
                          int timeoutMs)
{
    // AdbProcess emits adbProcessResult asynchronously. Spin a local event
    // loop so the MCP call can return a synchronous result to the client.
    QEventLoop loop;
    int result = -1;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(adb, &qsc::AdbProcess::adbProcessResult, &loop,
                     [&result, &loop](qsc::AdbProcess::ADB_EXEC_RESULT r) {
                         // adbProcessResult 会发两次：started(AER_SUCCESS_START) 与
                         // finished(SUCCESS_EXEC/ERROR_*)，START 只是进程启动信号，
                         // 不是命令结束，忽略后等待真正的结果
                         if (qsc::AdbProcess::AER_SUCCESS_START == r) {
                             return;
                         }
                         result = static_cast<int>(r);
                         loop.quit();
                     });
    adb->execute(serial, args);
    timeout.start(timeoutMs);
    loop.exec();
    return result;
}

// Resolve the local scrcpy-server jar path the same way dialog.cpp does.
static QString serverLocalPath()
{
    QString serverPath = QString::fromLocal8Bit(qgetenv("QTSCRCPY_SERVER_PATH"));
    QFileInfo fileInfo(serverPath);
    if (serverPath.isEmpty() || !fileInfo.isFile()) {
        serverPath = QCoreApplication::applicationDirPath() + QStringLiteral("/scrcpy-server");
    }
    return serverPath;
}

// ---------------------------------------------------------------------------
// tools/list
// ---------------------------------------------------------------------------

QJsonObject Tools::listTools()
{
    QJsonArray tools;
    // 每个工具的 inputSchema 按实际参数写全，AI 客户端才能正确传参
    struct Prop { const char *name; const char *type; const char *desc; };
    struct Entry {
        const char *name;
        const char *description;
        QList<Prop> props;
        QStringList required;
    };
    const Entry entries[] = {
        {"list_devices",
         "List connected Android devices via `adb devices`. Returns {devices:[serial...], count}.",
         {},
         {}},
        {"wireless_connect",
         "Connect to a device over Wi-Fi. Returns {connected, address, stdout}.",
         {{"address", "string", "Device address, e.g. \"192.168.1.10\" (port defaults to 5555) or \"192.168.1.10:37123\""}},
         {"address"}},
        {"fix_port",
         "(Re)create an adb reverse tunnel for a device: remove stale reverse/forward on the port, then `adb reverse localabstract:<socketName> tcp:<port>`. Returns {serial, port, socketName, reverseRemoved, forwardRemoved, reverseCreated}.",
         {{"serial", "string", "Device serial (USB serial or ip:port)"},
          {"port", "string", "Local TCP port for the tunnel"},
          {"socketName", "string", "Device-side localabstract socket name, default \"scrcpy\""}},
         {"serial", "port"}},
        {"batch_install_apk",
         "Install an APK on multiple devices sequentially (`adb install -r`). Returns {apkPath, total, success, results:[{serial,success,stdout,stderr}]}.",
         {{"apkPath", "string", "Absolute path to the .apk file"},
          {"serials", "array", "Device serials to install on"}},
         {"apkPath", "serials"}},
        {"start_mirroring",
         "Start screen mirroring on a device (pushes scrcpy-server and opens a window). Returns {serial, started, deviceName, size}.",
         {{"serial", "string", "Device serial"},
          {"port", "string", "Optional local port (auto-assigned when omitted)"},
          {"maxSize", "integer", "Optional video max size (e.g. 1920)"},
          {"bitRate", "integer", "Optional video bitrate in bps (e.g. 8000000)"},
          {"maxFps", "integer", "Optional frame rate cap (e.g. 60)"},
          {"useReverse", "boolean", "Use adb reverse tunnel (default true; false = adb forward)"}},
         {"serial"}},
        {"stop_mirroring",
         "Stop screen mirroring on a device. Returns {serial, stopped}.",
         {{"serial", "string", "Device serial"}},
         {"serial"}},
    };

    for (const Entry &e : entries) {
        QJsonObject tool;
        tool.insert("name", QString::fromUtf8(e.name));
        tool.insert("description", QString::fromUtf8(e.description));
        QJsonObject schema;
        schema.insert("type", "object");
        QJsonObject props;
        for (const Prop &p : e.props) {
            QJsonObject prop;
            prop.insert("type", QString::fromUtf8(p.type));
            prop.insert("description", QString::fromUtf8(p.desc));
            props.insert(QString::fromUtf8(p.name), prop);
        }
        QJsonArray required;
        for (const QString &r : e.required) {
            required.append(r);
        }
        schema.insert("properties", props);
        schema.insert("required", required);
        tool.insert("inputSchema", schema);
        tools.append(tool);
    }

    QJsonObject result;
    result.insert("tools", tools);
    return result;
}

// ---------------------------------------------------------------------------
// tools/call dispatch
// ---------------------------------------------------------------------------

QJsonObject Tools::call(const QString &name, const QJsonObject &arguments)
{
    if (name == "list_devices") {
        return listDevices(arguments);
    }
    if (name == "wireless_connect") {
        return wirelessConnect(arguments);
    }
    if (name == "fix_port") {
        return fixPort(arguments);
    }
    if (name == "batch_install_apk") {
        return batchInstallApk(arguments);
    }
    if (name == "start_mirroring") {
        return startMirroring(arguments);
    }
    if (name == "stop_mirroring") {
        return stopMirroring(arguments);
    }
    return errorResult(QString("unknown tool: %1").arg(name));
}

// ---------------------------------------------------------------------------
// Tool: list_devices
// ---------------------------------------------------------------------------

QJsonObject Tools::listDevices(const QJsonObject &)
{
    qsc::AdbProcess adb;
    // Synchronous wait
    QEventLoop loop;
    int result = -1;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(&adb, &qsc::AdbProcess::adbProcessResult, &loop,
                     [&result, &loop](qsc::AdbProcess::ADB_EXEC_RESULT r) {
                         // 忽略 START（进程启动信号），只认命令结束信号
                         if (qsc::AdbProcess::AER_SUCCESS_START == r) {
                             return;
                         }
                         result = static_cast<int>(r);
                         loop.quit();
                     });
    timeout.start(15000);
    // 先连接信号再执行：execute 若同步发出 START，连接前会丢失
    adb.execute(QString(), QStringList() << QStringLiteral("devices"));
    loop.exec();

    QJsonObject out;
    if (result == static_cast<int>(qsc::AdbProcess::AER_SUCCESS_EXEC)) {
        QStringList serials = adb.getDevicesSerialFromStdOut();
        QJsonArray arr;
        for (const QString &s : serials) {
            arr.append(s);
        }
        out.insert("devices", arr);
        out.insert("count", arr.size());
    } else {
        out.insert("error", adb.getErrorOut().isEmpty()
                                ? QStringLiteral("adb failed")
                                : adb.getErrorOut());
    }
    return out;
}

// ---------------------------------------------------------------------------
// Tool: wireless_connect
// ---------------------------------------------------------------------------

QJsonObject Tools::wirelessConnect(const QJsonObject &arguments)
{
    QString address = arguments.value("address").toString().trimmed();
    if (address.isEmpty()) {
        return errorResult(QStringLiteral("missing 'address' param (e.g. 192.168.1.10:5555)"));
    }
    // If the user passed just an IP, default the port to 5555.
    if (!address.contains(':')) {
        address += QStringLiteral(":5555");
    }

    qsc::AdbProcess adb;
    int result = runAdbBlocking(&adb, QString(),
                                QStringList() << QStringLiteral("connect") << address);
    QJsonObject out;
    if (result == static_cast<int>(qsc::AdbProcess::AER_SUCCESS_EXEC)) {
        out.insert("connected", true);
        out.insert("address", address);
        out.insert("stdout", adb.getStdOut());
    } else {
        out.insert("connected", false);
        out.insert("error", adb.getErrorOut().isEmpty()
                                ? QStringLiteral("adb connect failed")
                                : adb.getErrorOut());
    }
    return out;
}

// ---------------------------------------------------------------------------
// Tool: fix_port
// ---------------------------------------------------------------------------

QJsonObject Tools::fixPort(const QJsonObject &arguments)
{
    QString serial = arguments.value("serial").toString().trimmed();
    if (serial.isEmpty()) {
        return errorResult(QStringLiteral("missing 'serial' param"));
    }
    bool portOk = false;
    quint16 port = arguments.value("port").toString().toUShort(&portOk);
    if (!portOk || port == 0) {
        return errorResult(QStringLiteral("invalid 'port' param"));
    }
    QString socketName = arguments.value("socketName").toString().trimmed();
    if (socketName.isEmpty()) {
        socketName = QStringLiteral("scrcpy");
    }

    // Remove any stale reverse/forward tunnel on this port, then re-create it.
    qsc::AdbProcess adb;
    // reverse --remove
    int r1 = runAdbBlocking(&adb, serial,
                            QStringList() << QStringLiteral("reverse")
                                          << QStringLiteral("--remove")
                                          << QStringLiteral("tcp:") + QString::number(port),
                            5000);
    // forward --remove
    int r2 = runAdbBlocking(&adb, serial,
                            QStringList() << QStringLiteral("forward")
                                          << QStringLiteral("--remove")
                                          << QStringLiteral("tcp:") + QString::number(port),
                            5000);
    // reverse localabstract:<socket> tcp:<port>
    int r3 = runAdbBlocking(&adb, serial,
                            QStringList() << QStringLiteral("reverse")
                                          << QStringLiteral("localabstract:") + socketName
                                          << QStringLiteral("tcp:") + QString::number(port));

    QJsonObject out;
    out.insert("serial", serial);
    out.insert("port", port);
    out.insert("socketName", socketName);
    out.insert("reverseRemoved", r1 != -1);
    out.insert("forwardRemoved", r2 != -1);
    out.insert("reverseCreated",
               r3 == static_cast<int>(qsc::AdbProcess::AER_SUCCESS_EXEC));
    return out;
}

// ---------------------------------------------------------------------------
// Tool: batch_install_apk
// ---------------------------------------------------------------------------

QJsonObject Tools::batchInstallApk(const QJsonObject &arguments)
{
    QString apkPath = arguments.value("apkPath").toString().trimmed();
    if (apkPath.isEmpty()) {
        return errorResult(QStringLiteral("missing 'apkPath' param"));
    }
    QFileInfo apkInfo(apkPath);
    if (!apkInfo.isFile()) {
        return errorResult(QStringLiteral("apk not found: %1").arg(apkPath));
    }

    QJsonArray serialsArr = arguments.value("serials").toArray();
    if (serialsArr.isEmpty()) {
        return errorResult(QStringLiteral("missing 'serials' param (array of device serials)"));
    }

    QJsonArray results;
    int successCount = 0;
    for (const QJsonValue &v : serialsArr) {
        QString serial = v.toString().trimmed();
        if (serial.isEmpty()) {
            continue;
        }
        qsc::AdbProcess adb;
        int result = runAdbBlocking(&adb, serial,
                                    QStringList() << QStringLiteral("install")
                                                  << QStringLiteral("-r")
                                                  << apkPath,
                                    120000);
        QJsonObject item;
        item.insert("serial", serial);
        item.insert("success",
                    result == static_cast<int>(qsc::AdbProcess::AER_SUCCESS_EXEC));
        item.insert("stdout", adb.getStdOut());
        item.insert("stderr", adb.getErrorOut());
        if (item.value("success").toBool()) {
            successCount++;
        }
        results.append(item);
    }

    QJsonObject out;
    out.insert("apkPath", apkPath);
    out.insert("total", results.size());
    out.insert("success", successCount);
    out.insert("results", results);
    return out;
}

// ---------------------------------------------------------------------------
// Tool: start_mirroring
// ---------------------------------------------------------------------------

QJsonObject Tools::startMirroring(const QJsonObject &arguments)
{
    QString serial = arguments.value("serial").toString().trimmed();
    if (serial.isEmpty()) {
        return errorResult(QStringLiteral("missing 'serial' param"));
    }

    qsc::DeviceParams params;
    params.serial = serial;
    params.serverLocalPath = serverLocalPath();
    params.serverRemotePath = qsc::DeviceParams().serverRemotePath; // default
    bool portOk = false;
    quint16 port = arguments.value("port").toString().toUShort(&portOk);
    if (portOk && port != 0) {
        params.localPort = port;
    }
    // Qt5 的 QJsonValue::toInt 没有 ok 指针参数（Qt6 才有），用 isDouble 判断
    const QJsonValue maxSizeVal = arguments.value("maxSize");
    if (maxSizeVal.isDouble()) {
        const int maxSize = maxSizeVal.toInt();
        if (maxSize > 0) {
            params.maxSize = static_cast<quint16>(maxSize);
        }
    }
    const QJsonValue bitRateVal = arguments.value("bitRate");
    if (bitRateVal.isDouble()) {
        const quint32 bitRate = static_cast<quint32>(bitRateVal.toInt());
        if (bitRate > 0) {
            params.bitRate = bitRate;
        }
    }
    const QJsonValue maxFpsVal = arguments.value("maxFps");
    if (maxFpsVal.isDouble()) {
        params.maxFps = static_cast<quint32>(maxFpsVal.toInt());
    }
    params.useReverse = arguments.value("useReverse").toBool(true);

    // connectDevice() emits deviceConnected asynchronously. Wait for it.
    // Use a heap context object so the connection auto-disconnects when it is
    // destroyed (the lambda captures stack locals that must not outlive this
    // scope).
    QEventLoop loop;
    bool connected = false;
    QString deviceName;
    QSize size;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject context;
    QObject::connect(&context, &QObject::destroyed, &loop, &QEventLoop::quit);
    QObject::connect(&qsc::IDeviceManage::getInstance(),
                     &qsc::IDeviceManage::deviceConnected, &context,
                     [&](bool success, const QString &s, const QString &name, const QSize &sz) {
                         if (s == serial) {
                             connected = success;
                             deviceName = name;
                             size = sz;
                             loop.quit();
                         }
                     }, Qt::QueuedConnection);
    timeout.start(30000);

    bool ok = qsc::IDeviceManage::getInstance().connectDevice(params);
    if (ok) {
        loop.exec();
    }
    // context is destroyed at scope exit, auto-disconnecting the lambda.

    QJsonObject out;
    out.insert("serial", serial);
    out.insert("started", connected);
    out.insert("deviceName", deviceName);
    out.insert("size", QStringLiteral("%1x%2").arg(size.width()).arg(size.height()));
    if (!connected) {
        out.insert("error", QStringLiteral("device did not connect within timeout"));
    }
    return out;
}

// ---------------------------------------------------------------------------
// Tool: stop_mirroring
// ---------------------------------------------------------------------------

QJsonObject Tools::stopMirroring(const QJsonObject &arguments)
{
    QString serial = arguments.value("serial").toString().trimmed();
    if (serial.isEmpty()) {
        return errorResult(QStringLiteral("missing 'serial' param"));
    }
    bool stopped = qsc::IDeviceManage::getInstance().disconnectDevice(serial);
    QJsonObject out;
    out.insert("serial", serial);
    out.insert("stopped", stopped);
    return out;
}

} // namespace mcp
