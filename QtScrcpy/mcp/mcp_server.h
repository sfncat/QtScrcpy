#ifndef MCP_SERVER_H
#define MCP_SERVER_H

#include <QObject>
#include <QString>
#include <QJsonObject>

class QThread;

namespace mcp {

// stdio JSON-RPC MCP server.
//
// Reads newline-delimited JSON-RPC requests from stdin, writes
// newline-delimited JSON-RPC responses to stdout. Uses QCoreApplication
// (NOT QApplication): the stdio server mode is mutually exclusive with the
// GUI event loop, which blocks stdin. This server must run in its own
// process / mode.
class Server : public QObject
{
    Q_OBJECT
public:
    explicit Server(QObject *parent = nullptr);
    ~Server();

    // Start reading stdin on a dedicated thread (lines are posted back to
    // this object's thread via the lineRead signal).
    void start();

    // Process a single line of input (a JSON-RPC request/notification).
    void processLine(const QString &line);

    // Write a JSON-RPC response object (already a full envelope) to stdout.
    void sendResponse(const QJsonObject &envelope);

signals:
    void responseWritten();
    void lineRead(const QString &line);

private:
    void handleRequest(const QJsonObject &request);

    class StdinReader *m_reader;
};

} // namespace mcp

#endif // MCP_SERVER_H
