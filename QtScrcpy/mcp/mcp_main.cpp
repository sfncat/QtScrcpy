// Standalone entry point for the QtScrcpy MCP stdio server.
//
// This is intentionally SEPARATE from QtScrcpy/main.cpp: the stdio server
// mode (this file) and the GUI mode (main.cpp) are mutually exclusive —
// the stdio server must own stdin and cannot share the GUI event loop.
//
// Build this as its own executable (see mcp/CMakeLists.txt) and launch it
// directly, e.g.:  QtScrcpyMcp
//
// It speaks newline-delimited JSON-RPC on stdin/stdout per the MCP spec.

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

#include "mcp_server.h"

int main(int argc, char *argv[])
{
    // QCoreApplication (no GUI). The GUI main.cpp uses QApplication; the two
    // modes never run in the same process.
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("QtScrcpy MCP"));
    app.setOrganizationName(QStringLiteral("QtScrcpy"));

    // Configure adb/scrcpy-server paths the same way main.cpp does, so
    // qsc::AdbProcess can find them without GUI-side config. Build an absolute
    // path from the executable directory (the mcp binary is not necessarily
    // launched from the build tree root), and never override values the user
    // may have exported (e.g. AppImage AppRun).
#ifdef Q_OS_WIN32
    const QString adbRelPath = QStringLiteral("../../QtScrcpyCore/src/third_party/adb/win/adb.exe");
#elif defined(Q_OS_MACOS)
    const QString adbRelPath = QStringLiteral("../../QtScrcpyCore/src/third_party/adb/mac/adb");
#else
    const QString adbRelPath = QStringLiteral("../../QtScrcpyCore/src/third_party/adb/linux/adb");
#endif
    if (qgetenv("QTSCRCPY_ADB_PATH").isEmpty()) {
        qputenv("QTSCRCPY_ADB_PATH",
                QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(adbRelPath).toLocal8Bit());
    }
    if (qgetenv("QTSCRCPY_SERVER_PATH").isEmpty()) {
        qputenv("QTSCRCPY_SERVER_PATH",
                QDir(QCoreApplication::applicationDirPath())
                    .absoluteFilePath("../../QtScrcpyCore/src/third_party/scrcpy-server")
                    .toLocal8Bit());
    }

    mcp::Server server;
    server.start();

    return app.exec();
}
