#include "batchinstaller.h"

#include <QDebug>
#include <QFileInfo>
#include <QSet>
// adbprocess.h 由 batchinstaller.h 间接引入

BatchInstaller::BatchInstaller(QObject *parent)
    : QObject(parent)
{
}

BatchInstaller::~BatchInstaller()
{
    stop();
}

void BatchInstaller::setMaxConcurrency(int max)
{
    if (max <= 0) {
        m_maxConcurrency = 1;
    } else {
        m_maxConcurrency = max;
    }
}

bool BatchInstaller::start(const QString &apkPath,
                           const QStringList &serials,
                           std::function<void(int done, int total)> progress)
{
    if (m_running.loadRelaxed() != 0) {
        qWarning() << "BatchInstaller: already running";
        return false;
    }

    QFileInfo apkInfo(apkPath);
    if (!apkInfo.isFile()) {
        qWarning() << "BatchInstaller: apk not found:" << apkPath;
        return false;
    }

    // 去重、去空
    QSet<QString> seen;
    QStringList targets;
    for (const QString &s : serials) {
        const QString trimmed = s.trimmed();
        if (trimmed.isEmpty() || seen.contains(trimmed)) {
            continue;
        }
        seen.insert(trimmed);
        targets << trimmed;
    }

    if (targets.isEmpty()) {
        qWarning() << "BatchInstaller: no valid serials";
        return false;
    }

    m_apkPath = apkPath;
    m_total = targets.size();
    m_done = 0;
    m_pendingSerials = targets;
    m_results.clear();
    m_progressCb = progress;

    m_running.storeRelaxed(1);
    m_inFlight.storeRelaxed(0);

    qInfo() << "BatchInstaller: start" << m_apkPath << "to" << m_total << "devices, maxConcurrency=" << m_maxConcurrency;

    dispatchNext();
    return true;
}

void BatchInstaller::stop()
{
    if (m_running.loadRelaxed() == 0) {
        return;
    }
    // 清空待派发队列，已在跑的 adb 等其自然结束
    m_pendingSerials.clear();
    if (m_inFlight.loadRelaxed() == 0) {
        // 没有在跑的任务，立即结算（含已完成的明细）
        m_running.storeRelaxed(0);
        BatchResult result;
        result.apkPath = m_apkPath;
        result.total = m_total;
        for (const QString &s : m_results.keys()) {
            const DeviceResult &r = m_results.value(s);
            if (r.success) {
                result.successCount++;
            } else {
                result.failCount++;
            }
            result.results.append(r);
        }
        emit finished(result);
    }
}

void BatchInstaller::dispatchNext()
{
    if (m_running.loadRelaxed() == 0) {
        return;
    }

    while (!m_pendingSerials.isEmpty()
           && m_inFlight.loadRelaxed() < m_maxConcurrency) {
        const QString serial = m_pendingSerials.takeFirst();

        qsc::AdbProcess *adb = new qsc::AdbProcess(this);
        // adbProcessResult 信号携带结果枚举；adb 完成后在回调中 deleteLater
        connect(adb, &qsc::AdbProcess::adbProcessResult,
                this, [this, adb, serial](qsc::AdbProcess::ADB_EXEC_RESULT processResult) {
            onDeviceResult(adb, serial, processResult);
        });

        m_inFlight.fetchAndAddOrdered(1);
        qInfo() << "BatchInstaller: dispatch" << serial;
        adb->install(serial, m_apkPath);
    }

    if (m_inFlight.loadRelaxed() == 0
        && (m_pendingSerials.isEmpty() || m_done >= m_total)) {
        // 全部完成（或被 stop 中止后无在跑任务）
        m_running.storeRelaxed(0);
        BatchResult result;
        result.apkPath = m_apkPath;
        result.total = m_total;
        for (const QString &s : m_results.keys()) {
            const DeviceResult &r = m_results.value(s);
            if (r.success) {
                result.successCount++;
            } else {
                result.failCount++;
            }
            result.results.append(r);
        }
        qInfo() << "BatchInstaller: finished success=" << result.successCount
                << "fail=" << result.failCount;
        emit finished(result);
    }
}

void BatchInstaller::onDeviceResult(qsc::AdbProcess *adb, const QString &serial,
                                    qsc::AdbProcess::ADB_EXEC_RESULT processResult)
{
    // AdbProcess 在进程启动时也会发 AER_SUCCESS_START，只有终止态才代表一次安装结束。
    // 与 FileHandler::onAdbProcessResult 一致，仅处理终止态，避免重复 completeOne。
    switch (processResult) {
    case qsc::AdbProcess::AER_SUCCESS_START:
        return; // 进程已启动，等待终止信号
    case qsc::AdbProcess::AER_SUCCESS_EXEC:
    case qsc::AdbProcess::AER_ERROR_EXEC:
    case qsc::AdbProcess::AER_ERROR_START:
    case qsc::AdbProcess::AER_ERROR_MISSING_BINARY:
        break;
    default:
        return;
    }

    bool success = (processResult == qsc::AdbProcess::AER_SUCCESS_EXEC);
    QString output = adb->getStdOut();
    QString error = adb->getErrorOut();

    // adb install -r 成功时输出 "Success"；失败时输出 FAIL/error 信息
    // 以枚举为主，输出兜底
    if (!success && output.contains("Success", Qt::CaseInsensitive)) {
        success = true;
    }

    adb->deleteLater();
    m_inFlight.fetchAndAddOrdered(-1);

    completeOne(serial, success, output, error);
}

void BatchInstaller::completeOne(const QString &serial, bool success,
                                 const QString &output, const QString &error)
{
    DeviceResult r;
    r.serial = serial;
    r.success = success;
    r.output = output;
    r.error = error;
    m_results.insert(serial, r);

    m_done = m_results.size();
    emit deviceFinished(serial, success, output);
    if (m_progressCb) {
        m_progressCb(m_done, m_total);
    }
    emit progressChanged(m_done, m_total);

    dispatchNext();
}
