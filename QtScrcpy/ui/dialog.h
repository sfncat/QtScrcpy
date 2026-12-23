#ifndef DIALOG_H
#define DIALOG_H

#include <QWidget>
#include <QPointer>
#include <QMessageBox>
#include <QMenu>
#include <QSystemTrayIcon>
#include <QListWidget>
#include <QTimer>
#include <QLabel>
#include <QProgressBar>


#include "adbprocess.h"
#include "../QtScrcpyCore/include/QtScrcpyCore.h"
#include "audio/audiooutput.h"
#include "presetconfigdialog.h"

namespace Ui
{
    class Widget;
}

class QYUVOpenGLWidget;
class QComboBox;
class QLineEdit;
class QCheckBox;
class QGroupBox;
class QPushButton;
class QSpinBox;
class QTcpSocket;
class PortFixer;
class BatchInstaller;
class Dialog : public QWidget
{
    Q_OBJECT

public:
    explicit Dialog(QWidget *parent = 0);
    ~Dialog();

    void outLog(const QString &log, bool newLine = true);
    bool filterLog(const QString &log);
    void getIPbyIp();
    // show the main window (e.g. when hidden in the tray) and give it focus
    void bringToFront();

private slots:
    void onDeviceConnected(bool success, const QString& serial, const QString& deviceName, const QSize& size);
    void onDeviceDisconnected(QString serial);

    void on_updateDevice_clicked();
    void on_startServerBtn_clicked();
    void on_stopServerBtn_clicked();
    void on_wirelessConnectBtn_clicked();
    void on_startAdbdBtn_clicked();
    void on_getIPBtn_clicked();
    void on_wirelessDisConnectBtn_clicked();
    void on_selectRecordPathBtn_clicked();
    void on_recordPathEdt_textChanged(const QString &arg1);
    void on_adbCommandBtn_clicked();
    void on_stopAdbBtn_clicked();
    void on_clearOut_clicked();
    void on_stopAllServerBtn_clicked();
    void on_refreshGameScriptBtn_clicked();
    void on_applyScriptBtn_clicked();
    void on_recordScreenCheck_clicked(bool checked);
    void on_usbConnectBtn_clicked();
    void on_wifiConnectBtn_clicked();
    void on_connectedPhoneList_itemDoubleClicked(QListWidgetItem *item);
    void on_updateNameBtn_clicked();
    void on_useSingleModeCheck_clicked();
    void on_serialBox_currentIndexChanged(const QString &arg1);

    void on_startAudioBtn_clicked();

    void on_stopAudioBtn_clicked();

    void on_installSndcpyBtn_clicked();

    void on_autoUpdatecheckBox_toggled(bool checked);

    void on_codecModeBox_currentIndexChanged(int index);
    void on_presetConfigBtn_clicked();

    void on_videoSourceBox_currentIndexChanged(int index);
    void on_refreshCameraBtn_clicked();

    void showIpEditMenu(const QPoint &pos);

    // 设备管理页
    void on_refreshWirelessDevices_clicked();
    void on_addDeviceBtn_clicked();
    void on_fixSelectedDevicePort_clicked();
    void on_selectApkFile_clicked();
    void on_batchInstallApk_clicked();
    /// 逐台修正选中设备的端口（队列驱动，多选时每台都会被修正）
    void fixNextDevicePort();

    // 手动添加设备的多步流程（优先级：已连接检查 → adb mDNS → 单播 mDNS → 5555 → 端口扫描）
    void addDeviceStep_checkConnected(const QString &ip);
    void addDeviceStep0_mdnsDiscover(const QString &ip);
    void addDeviceStep0b_unicastMdns(const QString &ip);
    void addDeviceStep1_tryConnect5555(const QString &ip);
    void addDeviceStep2_scanPort(const QString &ip, int resumeFrom = 0);
    void addDeviceStep3_connectFoundPort(const QString &ip, quint16 port);
    void addDeviceStep4_fixPort5555(const QString &ip, quint16 foundPort);
    void finishAddDevice(const QString &, quint16, const QString &, bool);
    /// adb connect 挂起超过 5s 视为设备在等用户点授权确认，把状态切到"等待确认"
    void startConnectConfirmWatch(qsc::AdbProcess *adb, const QString &addr);
    /// 状态行统一出口（消息 + 颜色）
    void setAddDeviceStatus(const QString &msg, const QString &color);
    /// 无线设备列表去重添加（同一 serial 只保留一条）；offline 为 true 时置灰标注 (offline)
    void addWirelessDeviceToList(const QString &addr, bool offline = false);
    /// 无线设备的列表显示文本（serial + 自定义昵称后缀 + offline 标注）
    QString wirelessDisplayText(const QString &serial, bool offline = false);
    /// 把本次 Add 流程填写的设备名存为该 serial 的昵称并清空输入框（仅成功路径调用）
    void applyAddDeviceNickname(const QString &serial);

private:
    bool checkAdbRun();
    void initUI();
    void updateBootConfig(bool toView = true);
    void execAdbCmd();
    void delayMs(int ms);
    QString getGameScript(const QString &fileName);
    void slotActivated(QSystemTrayIcon::ActivationReason reason);
    int findDeviceFromeSerialBox(bool wifi);
    quint32 getBitRate();
    const QString &getServerPath();
    void initAdvancedConfigUi(QWidget *parent);
    void loadAdvancedConfig();
    void saveAdvancedConfig();
    void openUserDirectory(const QString &path);
    void refreshApps();
    void updateVideoSourceUi();
    void initAdvancedDisplayUi();
    void updateAdvancedDisplayUi();
    void loadIpHistory();
    void saveIpHistory(const QString &ip);
    void loadPortHistory();
    void savePortHistory(const QString &port);

    void showPortEditMenu(const QPoint &pos);
    void syncPresetLevelToUi();

protected:
    void closeEvent(QCloseEvent *event);

private:
    Ui::Widget *ui;
    qsc::AdbProcess m_adb;
    QSystemTrayIcon *m_hideIcon;
    QGroupBox *m_advancedDisplayGroup = nullptr;
    QComboBox *m_configLanguageBox = nullptr;
    QLineEdit *m_configTitleEdit = nullptr;
    QLineEdit *m_configPushPathEdit = nullptr;
    QSpinBox *m_configMaxFpsSpin = nullptr;
    QCheckBox *m_configRenderExpiredCheck = nullptr;
    QComboBox *m_configOpenGlBox = nullptr;
    QLineEdit *m_configServerPathEdit = nullptr;
    QLineEdit *m_configAdbPathEdit = nullptr;
    QLineEdit *m_configCodecOptionsEdit = nullptr;
    QLineEdit *m_configCodecNameEdit = nullptr;
    QComboBox *m_configLogLevelBox = nullptr;
    QComboBox *m_displayModeBox = nullptr;
    QLineEdit *m_displayIdEdit = nullptr;
    QLineEdit *m_newDisplayEdit = nullptr;
    QLineEdit *m_cropEdit = nullptr;
    QCheckBox *m_flexDisplayCheck = nullptr;
    QComboBox *m_displayImePolicyBox = nullptr;
    QCheckBox *m_vdSystemDecorationsCheck = nullptr;
    QCheckBox *m_vdDestroyContentCheck = nullptr;
    QCheckBox *m_keepActiveCheck = nullptr;
    QComboBox *m_startAppBox = nullptr;
    QPushButton *m_refreshAppsBtn = nullptr;
    QMenu *m_menu;
    QAction *m_showWindow;
    QAction *m_quit;
    AudioOutput m_audioOutput;
    QTimer m_autoUpdatetimer;
    quint32 m_prevBitRate = 2000000;
    int m_prevMaxSizeIndex = 0;
    QPointer<PresetConfigDialog> m_presetDialog;

    // 设备管理页控件
    QListWidget *m_wirelessDeviceList = nullptr;
    QPushButton *m_refreshWirelessDevicesBtn = nullptr;
    QLineEdit *m_addDeviceIpEdit = nullptr;
    QLineEdit *m_addDeviceNameEdit = nullptr;
    QPushButton *m_addDeviceBtn = nullptr;
    QLabel *m_addDeviceStatusLabel = nullptr;
    QPushButton *m_fixSelectedDevicePortBtn = nullptr;
    QPushButton *m_selectApkFileBtn = nullptr;
    QPushButton *m_batchInstallBtn = nullptr;
    QLineEdit *m_apkFileEdit = nullptr;
    QProgressBar *m_installProgress = nullptr;
    QLabel *m_installStatusLabel = nullptr;
    BatchInstaller *m_batchInstaller = nullptr;
    PortFixer *m_portFixer = nullptr;
    QStringList m_pendingFixSerials; // 待逐台修正端口的 serial 队列（多选时依次处理）

    // 手动添加设备流程状态
    QString m_addDeviceIp;
    /// 本次 Add 流程要应用的设备名（连接成功后存为昵称）
    QString m_addDeviceNickname;
    /// on_serialBox_currentIndexChanged 上次加载昵称的 serial（相同则跳过重载，
    /// 防止列表重建连发信号覆盖用户正在输入的设备名）
    QString m_lastNickLoadedSerial;    QString m_scanIp;
};

#endif // DIALOG_H
