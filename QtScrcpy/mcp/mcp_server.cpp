#include "mcp_server.h"
#include "mcp_tools.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QTextStream>
#include <QThread>

namespace mcp {

// ---------------------------------------------------------------------------
// StdinReader: a dedicated thread that blocks on stdin line reads and emits
// lineRead(line). The main Server object (living in the main thread) connects
// this signal to processLine() via a queued connection, so the main event
// loop stays free for adb QProcess signals and QEventLoop-based tool calls.
// The stdio server mode is mutually exclusive with the GUI mode.
// ---------------------------------------------------------------------------
class StdinReader : public QThread
{
    Q_OBJECT
public:
    explicit StdinReader(QObject *parent = nullptr) : QThread(parent) {}

signals:
    void lineRead(const QString &line);

    void readError(const QString &message);

protected:
    void run() override
    {
        // stdin 是 FILE*，QFile 无法包装（open 只接受文件名/模式），
        // 直接用 QTextStream 读 stdin 行。
        QTextStream in(stdin);
#if (QT_VERSION < QT_VERSION_CHECK(6, 0, 0))
        in.setCodec("UTF-8");
#else
        in.setEncoding(QStringConverter::Utf8);
#endif
        while (!in.atEnd()) {
            QString line = in.readLine();
            if (line.isEmpty()) {
                continue;
            }
            emit lineRead(line);
        }
    }
};

// ---------------------------------------------------------------------------
// Server
// ---------------------------------------------------------------------------

Server::Server(QObject *parent) : QObject(parent), m_reader(nullptr)
{
}

Server::~Server()
{
    if (m_reader) {
        m_reader->wait();
        delete m_reader;
    }
}

void Server::start()
{
    m_reader = new StdinReader(this);
    // Queued connection: the signal is emitted from the reader thread, the
    // slot runs in this (main) thread's event loop.
    connect(m_reader, &StdinReader::lineRead, this, &Server::processLine,
            Qt::QueuedConnection);
    connect(m_reader, &StdinReader::readError, this, [this](const QString &msg) {
        QJsonObject err;
        err.insert("jsonrpc", QStringLiteral("2.0"));
        err.insert("id", QJsonValue::Null);
        QJsonObject errorObj;
        errorObj.insert("code", -32700);
        errorObj.insert("message", msg);
        err.insert("error", errorObj);
        sendResponse(err);
    });
    m_reader->start();
}

void Server::sendResponse(const QJsonObject &envelope)
{
    QJsonDocument doc(envelope);
    QByteArray bytes = doc.toJson(QJsonDocument::Compact);
    bytes.append('\n');
    // stdout 是 FILE*，QFile 无法包装，直接 fwrite 保证 JSON-RPC 行到达 stdout。
    fwrite(bytes.constData(), 1, bytes.size(), stdout);
    fflush(stdout);
    emit responseWritten();
}

void Server::processLine(const QString &line)
{
    QJsonParseError parseError;
    QJsonDocument doc = QJsonDocument::fromJson(line.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        QJsonObject err;
        err.insert("jsonrpc", QStringLiteral("2.0"));
        err.insert("id", QJsonValue::Null);
        QJsonObject errorObj;
        errorObj.insert("code", -32700);
        errorObj.insert("message", QStringLiteral("Parse error"));
        err.insert("error", errorObj);
        sendResponse(err);
        return;
    }
    handleRequest(doc.object());
}

void Server::handleRequest(const QJsonObject &request)
{
    QString method = request.value("method").toString();
    QJsonValue id = request.value("id");

    if (method == "initialize") {
        QJsonObject result;
        result.insert("protocolVersion", QStringLiteral("2024-11-05"));
        QJsonObject capabilities;
        capabilities.insert("tools", QJsonObject());
        result.insert("capabilities", capabilities);
        QJsonObject serverInfo;
        serverInfo.insert("name", QStringLiteral("QtScrcpy MCP"));
        serverInfo.insert("version", QStringLiteral("1.0"));
        result.insert("serverInfo", serverInfo);

        QJsonObject resp;
        resp.insert("jsonrpc", QStringLiteral("2.0"));
        resp.insert("id", id);
        resp.insert("result", result);
        sendResponse(resp);
        return;
    }

    if (method == "notifications/initialized") {
        // Notification: no response.
        return;
    }

    if (method == "tools/list") {
        QJsonObject result = Tools::listTools();
        QJsonObject resp;
        resp.insert("jsonrpc", QStringLiteral("2.0"));
        resp.insert("id", id);
        resp.insert("result", result);
        sendResponse(resp);
        return;
    }

    if (method == "tools/call") {
        QJsonObject params = request.value("params").toObject();
        QString name = params.value("name").toString();
        QJsonObject arguments = params.value("arguments").toObject();
        QJsonObject result = Tools::call(name, arguments);
        // MCP 规范要求 tools/call 的 result 是 {"content":[{type,text}...], "isError":bool}。
        // 工具返回的原始 JSON 序列化成 text 内容；带 content 的错误结果原样透传。
        QJsonObject wrapped;
        if (result.contains("content")) {
            wrapped = result;
        } else {
            QJsonArray content;
            QJsonObject text;
            text.insert("type", "text");
            text.insert("text", QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact)));
            content.append(text);
            wrapped.insert("content", content);
            wrapped.insert("isError", false);
        }
        QJsonObject resp;
        resp.insert("jsonrpc", QStringLiteral("2.0"));
        resp.insert("id", id);
        resp.insert("result", wrapped);
        sendResponse(resp);
        return;
    }

    // Unknown method.
    QJsonObject resp;
    resp.insert("jsonrpc", QStringLiteral("2.0"));
    resp.insert("id", id);
    QJsonObject errorObj;
    errorObj.insert("code", -32601);
    errorObj.insert("message", QStringLiteral("Method not found"));
    resp.insert("error", errorObj);
    sendResponse(resp);
}

} // namespace mcp

// StdinReader 带 Q_OBJECT 且定义在 .cpp 中：AUTOMOC 为本文件生成
// mcp_server.moc，必须在命名空间外包含它
#include "mcp_server.moc"
