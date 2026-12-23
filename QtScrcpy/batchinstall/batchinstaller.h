#ifndef BATCHINSTALLER_H
#define BATCHINSTALLER_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QHash>
#include <QList>
#include <QAtomicInt>
#include <functional>

#include "../QtScrcpyCore/include/adbprocess.h"

/**
 * @brief BatchInstaller 对多台设备批量安装 APK。
 *
 * 复用核心 AdbProcess::install(serial, local) 模式（adb install -r <apk>），
 * 通过并发上限（默认 2）避免 adb 卡死；每台设备的成功/失败与输出被收集，
 * 通过 Qt 信号汇报结果，进度回调实时反馈。
 */
class BatchInstaller : public QObject
{
    Q_OBJECT
public:
    /// 单台设备的安装结果
    struct DeviceResult
    {
        QString serial;       // 设备 serial
        bool success = false; // 是否安装成功
        QString output;       // adb 标准输出
        QString error;        // adb 标准错误
    };

    /// 批量安装结束后的汇总结果
    struct BatchResult
    {
        QString apkPath;          // 被安装的 apk 路径
        int total = 0;            // 设备总数
        int successCount = 0;     // 成功数
        int failCount = 0;        // 失败数
        QList<DeviceResult> results; // 每台设备的明细
    };

    explicit BatchInstaller(QObject *parent = nullptr);
    ~BatchInstaller() override;

    /// 设置并发上限，默认 2；<=0 视为 1
    void setMaxConcurrency(int max);
    int maxConcurrency() const { return m_maxConcurrency; }

    /// 是否正在批量安装（loadRelaxed：Qt5.15 下 QAtomicInteger::load 已弃用）
    bool isRunning() const { return m_running.loadRelaxed() != 0; }

    /**
     * @brief 启动批量安装。
     * @param apkPath  apk 文件路径
     * @param serials  目标设备 serial 列表（去重、去空）
     * @param progress 可选的进度回调：参数为 (已完成, 总数)；为空则不回调
     * @return true 已启动；false 已在运行或参数无效
     *
     * 异步执行：完成后发射 finished(BatchResult)。
     */
    bool start(const QString &apkPath,
               const QStringList &serials,
               std::function<void(int done, int total)> progress = nullptr);

    /// 中止批量安装：停止尚未开始的设备，已在跑的等其结束后返回
    void stop();

signals:
    /// 单台设备安装完成：(serial, success, output)
    void deviceFinished(const QString &serial, bool success, const QString &output);

    /// 批量安装全部结束，携带汇总结果
    void finished(const BatchInstaller::BatchResult &result);

    /// 进度变化：(已完成数, 总数)
    void progressChanged(int done, int total);

private slots:
    void onDeviceResult(qsc::AdbProcess *adb, const QString &serial,
                        qsc::AdbProcess::ADB_EXEC_RESULT processResult);

private:
    void dispatchNext();
    void completeOne(const QString &serial, bool success,
                    const QString &output, const QString &error);

    int m_maxConcurrency = 2;
    QAtomicInt m_running{0};
    QAtomicInt m_inFlight{0};
    int m_total = 0;
    int m_done = 0;
    QString m_apkPath;
    QStringList m_pendingSerials; // 待派发的 serial 队列
    QHash<QString, DeviceResult> m_results; // serial -> result
    std::function<void(int done, int total)> m_progressCb;
};

#endif // BATCHINSTALLER_H
