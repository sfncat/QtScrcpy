#ifndef MCP_TOOLS_H
#define MCP_TOOLS_H

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include "adbprocess.h" // qsc::AdbProcess（runAdbBlocking 参数类型）

class QCoreApplication;

namespace mcp {

// Tool registry + dispatcher. Each tool is a free function taking the
// parsed arguments (QJsonObject) and returning a JSON-RPC "result" object
// (the inner result, not the full envelope). Errors are thrown by returning
// an object with {"isError": true, "content": [...]}.
class Tools
{
public:
    // Dispatch a tools/call. `name` is the tool name, `arguments` the parsed
    // JSON params object. Returns the JSON-RPC result object.
    static QJsonObject call(const QString &name, const QJsonObject &arguments);

    // Returns the tools/list payload ({"tools": [...]}).
    static QJsonObject listTools();

private:
    // Individual tool implementations. Each returns a result object suitable
    // for embedding in {"jsonrpc":"2.0","id":N,"result": <this>}.
    static QJsonObject listDevices(const QJsonObject &arguments);
    static QJsonObject wirelessConnect(const QJsonObject &arguments);
    static QJsonObject fixPort(const QJsonObject &arguments);
    static QJsonObject batchInstallApk(const QJsonObject &arguments);
    static QJsonObject startMirroring(const QJsonObject &arguments);
    static QJsonObject stopMirroring(const QJsonObject &arguments);

    // Synchronous adb helper: runs an adb command and blocks (via a local
    // QEventLoop) until AdbProcess finishes or times out. Returns the
    // ADB_EXEC_RESULT code. `adb` must outlive the call.
    static int runAdbBlocking(class qsc::AdbProcess *adb,
                              const QString &serial,
                              const QStringList &args,
                              int timeoutMs = 15000);

    // Build an error result object.
    static QJsonObject errorResult(const QString &message);
};

} // namespace mcp

#endif // MCP_TOOLS_H
