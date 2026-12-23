#include <QDebug>
#include <QAbstractItemView>
#include <QDesktopServices>
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QComboBox>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSizePolicy>
#include <QScreen>
#include <QScrollArea>
#include <QSet>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QSpinBox>
#include <QTabWidget>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>
#include <QUrl>
#include <QTcpSocket>
#include <QUdpSocket>
#include <QHostAddress>
#include <QElapsedTimer>

#include "config.h"
#include "dialog.h"
#include "ui_dialog.h"
#include "videoform.h"
#include "../groupcontroller/groupcontroller.h"
#include "../devicemanage/devicemanager.h"
#include "../batchinstall/batchinstaller.h"
#include "../cli/portfixer.h"

#ifdef Q_OS_WIN32
#include "../util/winutils.h"
#endif

QString s_keyMapPath = "";
QString s_defaultKeyMapPath = "";

namespace {
class ComboBoxItemDelegate final : public QStyledItemDelegate
{
public:
    explicit ComboBoxItemDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QSize hint = QStyledItemDelegate::sizeHint(option, index);
        hint.setHeight(qMax(hint.height(), 30));
        return hint;
    }
};
} // namespace

const QString &getKeyMapPath()
{
    if (s_keyMapPath.isEmpty()) {
        s_keyMapPath = QString::fromLocal8Bit(qgetenv("QTSCRCPY_KEYMAP_PATH"));
        if (s_keyMapPath.isEmpty()) {
            s_keyMapPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/keymap";
        }
        if (!QDir().mkpath(s_keyMapPath)) {
            qWarning() << "Failed to create keymap directory:" << s_keyMapPath;
        }
    }
    return s_keyMapPath;
}

const QString &getDefaultKeyMapPath()
{
    if (s_defaultKeyMapPath.isEmpty()) {
        s_defaultKeyMapPath = QString::fromLocal8Bit(qgetenv("QTSCRCPY_DEFAULT_KEYMAP_PATH"));
        if (s_defaultKeyMapPath.isEmpty()) {
            s_defaultKeyMapPath = QCoreApplication::applicationDirPath() + "/keymap";
        }
    }
    return s_defaultKeyMapPath;
}

void initializeKeyMapDirectory()
{
    const QDir defaultDir(getDefaultKeyMapPath());
    const QDir userDir(getKeyMapPath());
    if (!defaultDir.exists() || !userDir.exists()) {
        return;
    }

    const QFileInfoList defaults = defaultDir.entryInfoList(QStringList() << "*.json", QDir::Files);
    for (const QFileInfo &fileInfo : defaults) {
        const QString userFile = userDir.filePath(fileInfo.fileName());
        if (!QFileInfo::exists(userFile) && !QFile::copy(fileInfo.filePath(), userFile)) {
            qWarning() << "Failed to copy default keymap to:" << userFile;
        }
    }
}

Dialog::Dialog(QWidget *parent) : QWidget(parent), ui(new Ui::Widget)
{
    ui->setupUi(this);
    initializeKeyMapDirectory();
    initUI();

    updateBootConfig(true);

    // Intel Mac 上如果配置文件遗留 decodeMode=1，强制重置为 0
    // （VideoToolbox 选项在 initUI() 中已被移除）
#if defined(Q_OS_MACOS) && !defined(__arm64__)
    if (ui->decodeModeBox->currentIndex() != 0) {
        ui->decodeModeBox->setCurrentIndex(0);
    }
#endif

    on_useSingleModeCheck_clicked();
    if (QScreen *screen = QGuiApplication::primaryScreen()) {
        const QRect availableGeometry = screen->availableGeometry();
        move(availableGeometry.x() + (availableGeometry.width() - width()) / 2,
             availableGeometry.y() + (availableGeometry.height() - height()) / 2);
    }
    on_updateDevice_clicked();

    connect(&m_autoUpdatetimer, &QTimer::timeout, this, &Dialog::on_updateDevice_clicked);
    if (ui->autoUpdatecheckBox->isChecked()) {
        m_autoUpdatetimer.start(5000);
    }

    connect(&m_adb, &qsc::AdbProcess::adbProcessResult, this, [this](qsc::AdbProcess::ADB_EXEC_RESULT processResult) {
        QString log = "";
        bool newLine = true;
        QStringList args = m_adb.arguments();

        switch (processResult) {
        case qsc::AdbProcess::AER_ERROR_START:
            break;
        case qsc::AdbProcess::AER_SUCCESS_START:
            log = "adb run";
            newLine = false;
            break;
        case qsc::AdbProcess::AER_ERROR_EXEC:
            //log = m_adb.getErrorOut();
            if (args.contains("ifconfig") && args.contains("wlan0")) {
                getIPbyIp();
            }
            break;
        case qsc::AdbProcess::AER_ERROR_MISSING_BINARY:
            log = "adb not found";
            break;
        case qsc::AdbProcess::AER_SUCCESS_EXEC:
            //log = m_adb.getStdOut();
            if (args.contains("devices")) {
                QStringList devices = m_adb.getDevicesSerialFromStdOut();
                // 设备列表与当前一致时不动 UI：5s 自动刷新反复 clear 重建会触发
                // currentIndexChanged 重载昵称，把用户正在输入的设备名覆盖掉
                if (ui->serialBox->count() == devices.size()) {
                    bool same = true;
                    for (int i = 0; i < devices.size(); ++i) {
                        if (ui->serialBox->itemText(i) != devices.at(i)) {
                            same = false;
                            break;
                        }
                    }
                    if (same) {
                        return;
                    }
                }
                // clear 重建后 currentIndex 会归零（表现为"选哪个都跳回第一个"），
                // 重建时保留用户当前选择
                const QString curSerial = ui->serialBox->currentText().trimmed();
                ui->serialBox->clear();
                ui->connectedPhoneList->clear();
                int restoreIndex = -1;
                for (int i = 0; i < devices.size(); ++i) {
                    ui->serialBox->addItem(devices.at(i));
                    ui->connectedPhoneList->addItem(Config::getInstance().getNickName(devices.at(i)) + "-" + devices.at(i));
                    if (restoreIndex < 0 && !curSerial.isEmpty() && devices.at(i) == curSerial) {
                        restoreIndex = i;
                    }
                }
                if (restoreIndex >= 0) {
                    ui->serialBox->setCurrentIndex(restoreIndex);
                }
            } else if (args.contains("show") && args.contains("wlan0")) {
                QString ip = m_adb.getDeviceIPFromStdOut();
                if (ip.isEmpty()) {
                    log = "ip not find, connect to wifi?";
                    break;
                }
                ui->deviceIpEdt->setEditText(ip);
            } else if (args.contains("ifconfig") && args.contains("wlan0")) {
                QString ip = m_adb.getDeviceIPFromStdOut();
                if (ip.isEmpty()) {
                    log = "ip not find, connect to wifi?";
                    break;
                }
                ui->deviceIpEdt->setEditText(ip);
            } else if (args.contains("ip -o a")) {
                QString ip = m_adb.getDeviceIPByIpFromStdOut();
                if (ip.isEmpty()) {
                    log = "ip not find, connect to wifi?";
                    break;
                }
                ui->deviceIpEdt->setEditText(ip);
            }
            break;
        }
        if (!log.isEmpty()) {
            outLog(log, newLine);
        }
    });

    m_hideIcon = new QSystemTrayIcon(this);
    m_hideIcon->setIcon(QIcon(":/image/tray/logo.png"));
    m_menu = new QMenu(this);
    m_quit = new QAction(this);
    m_showWindow = new QAction(this);
    m_showWindow->setText(tr("show"));
    m_quit->setText(tr("quit"));
    m_menu->addAction(m_showWindow);
    m_menu->addAction(m_quit);
    m_hideIcon->setContextMenu(m_menu);
    m_hideIcon->show();
    connect(m_showWindow, &QAction::triggered, this, &Dialog::show);
    connect(m_quit, &QAction::triggered, this, [this]() {
        m_hideIcon->hide();
        qApp->quit();
    });
    connect(m_hideIcon, &QSystemTrayIcon::activated, this, &Dialog::slotActivated);

    connect(&qsc::IDeviceManage::getInstance(), &qsc::IDeviceManage::deviceConnected, this, &Dialog::onDeviceConnected);
    connect(&qsc::IDeviceManage::getInstance(), &qsc::IDeviceManage::deviceDisconnected, this, &Dialog::onDeviceDisconnected);

    // ---- 设备管理页 ----
    // DeviceManager 异步枚举无线设备（adb devices -> 过滤 ip:port -> 逐台 tcpip 5555 / 端口扫描）
    connect(&DeviceManager::instance(), &DeviceManager::wirelessDevicesEnumerated,
            this, [this](const QStringList &devices) {
                m_wirelessDeviceList->clear();
                QStringList online;
                for (const QString &serial : devices) {
                    addWirelessDeviceToList(serial);
                    online << serial;
                }
                // 记忆里处理过但本次不在线的设备置灰追加，重启/刷新后列表不空
                const QStringList remembered = Config::getInstance().getRememberedWirelessDevices();
                for (const QString &serial : remembered) {
                    if (!online.contains(serial)) {
                        addWirelessDeviceToList(serial, true);
                    }
                }
                m_fixSelectedDevicePortBtn->setEnabled(m_wirelessDeviceList->count() > 0);
                m_batchInstallBtn->setEnabled(m_wirelessDeviceList->count() > 0);
                if (m_wirelessDeviceList->count() == 0) {
                    m_installStatusLabel->setText(tr("no wireless device"));
                }
                outLog(QString("wireless devices: %1 online, %2 remembered")
                           .arg(devices.size()).arg(remembered.size()), false);
            });
    connect(&DeviceManager::instance(), &DeviceManager::devicePortResolved,
            this, [this](const QString &serial, quint16 port) {
                // 列表项文本形如 "192.168.1.5:5555"，端口确认后回显 "(port 5555)"
                const int count = m_wirelessDeviceList->count();
                for (int i = 0; i < count; ++i) {
                    QListWidgetItem *item = m_wirelessDeviceList->item(i);
                    if (item && item->text().startsWith(serial)) {
                        item->setText(QString("%1 (port %2)").arg(serial).arg(port));
                        break;
                    }
                }
                outLog(QString("port resolved: %1 -> %2").arg(serial).arg(port), false);
            });
    connect(&DeviceManager::instance(), &DeviceManager::allDevicesProcessed,
            this, [this]() {
                outLog(tr("all wireless devices processed"), false);
            });

    // 启动时先显示记忆里处理过的无线设备（置灰，当前在线与否未知），
    // 点 Refresh 或 Add 后列表会更新为真实状态
    const QStringList rememberedAtStart = Config::getInstance().getRememberedWirelessDevices();
    for (const QString &serial : rememberedAtStart) {
        addWirelessDeviceToList(serial, true);
    }
    m_fixSelectedDevicePortBtn->setEnabled(m_wirelessDeviceList->count() > 0);
    m_batchInstallBtn->setEnabled(m_wirelessDeviceList->count() > 0);

    // 批量安装：BathInstaller 并发执行 adb install，进度条 + 状态标签实时刷新
    m_batchInstaller = new BatchInstaller(this);
    m_batchInstaller->setMaxConcurrency(2);
    connect(m_batchInstaller, &BatchInstaller::deviceFinished,
            this, [this](const QString &serial, bool success, const QString &output) {
                outLog(QString("%1 install %2: %3")
                           .arg(serial)
                           .arg(success ? tr("ok") : tr("failed"))
                           .arg(output.trimmed().isEmpty()
                                    ? QString()
                                    : output.trimmed().split('\n').last()), false);
            });
    connect(m_batchInstaller, &BatchInstaller::progressChanged,
            this, [this](int done, int total) {
                if (total > 0) {
                    m_installProgress->setRange(0, total);
                    m_installProgress->setValue(done);
                    m_installStatusLabel->setText(tr("%1/%2 devices done").arg(done).arg(total));
                }
            });
    connect(m_batchInstaller, &BatchInstaller::finished,
            this, [this](const BatchInstaller::BatchResult &result) {
                m_batchInstallBtn->setEnabled(true);
                m_installStatusLabel->setText(
                    tr("done: %1 success, %2 failed, %3 total")
                        .arg(result.successCount).arg(result.failCount).arg(result.total));
                outLog(QString("batch install finished: success=%1 fail=%2 total=%3")
                           .arg(result.successCount).arg(result.failCount).arg(result.total), false);
            });

    // 逐台修正端口：PortFixer（tcpip 5555 失败则探测实际端口）
    m_portFixer = new PortFixer(this);
    connect(m_portFixer, &PortFixer::finished,
            this, [this](bool success, const QString &message) {
                outLog(QString("fix port %1: %2").arg(success ? tr("ok") : tr("failed")).arg(message), false);
                if (!m_pendingFixSerials.isEmpty()) {
                    // 还有选中的设备要修正，继续队列
                    fixNextDevicePort();
                    return;
                }
                m_fixSelectedDevicePortBtn->setEnabled(true);
                on_updateDevice_clicked();
            });

    connect(m_refreshWirelessDevicesBtn, &QPushButton::clicked,
            this, &Dialog::on_refreshWirelessDevices_clicked);
    connect(m_addDeviceBtn, &QPushButton::clicked,
            this, &Dialog::on_addDeviceBtn_clicked);
    connect(m_fixSelectedDevicePortBtn, &QPushButton::clicked,
            this, &Dialog::on_fixSelectedDevicePort_clicked);
    connect(m_selectApkFileBtn, &QPushButton::clicked,
            this, &Dialog::on_selectApkFile_clicked);
    connect(m_batchInstallBtn, &QPushButton::clicked,
            this, &Dialog::on_batchInstallApk_clicked);
}

Dialog::~Dialog()
{
    qDebug() << "~Dialog()";
    updateBootConfig(false);
    qsc::IDeviceManage::getInstance().disconnectAllDevice();
    delete ui;
}

void Dialog::initUI()
{
    setAttribute(Qt::WA_DeleteOnClose);
    //setWindowFlags(windowFlags() | Qt::WindowMinimizeButtonHint | Qt::WindowCloseButtonHint | Qt::CustomizeWindowHint);

    setWindowTitle(Config::getInstance().getTitle());
#ifdef Q_OS_LINUX
    // Set window icon (inherits from application icon set in main.cpp)
    // If application icon was set, this will use it automatically
    if (!qApp->windowIcon().isNull()) {
        setWindowIcon(qApp->windowIcon());
    }
#endif

#ifdef Q_OS_WIN32
    WinUtils::setDarkBorderToWindow((HWND)this->winId(), true);
#endif

    ui->bitRateEdit->setValidator(new QIntValidator(1, 99999, this));

    ui->presetConfigBtn->setVisible(false);

    // Populate the codec-mode combo. Index 0 is the static "Default (Auto)"
    // item from the .ui; every registered encoder preset is appended below it.
    for (const EncoderPreset &preset : EncoderPresetRegistry::all()) {
        ui->codecModeBox->addItem(preset.displayName);
    }

    ui->maxSizeBox->addItem("640");
    ui->maxSizeBox->addItem("720");
    ui->maxSizeBox->addItem("1080");
    ui->maxSizeBox->addItem("1280");
    ui->maxSizeBox->addItem("1920");
    ui->maxSizeBox->addItem(tr("original"));

    ui->videoSourceBox->addItem(tr("display"));
    ui->videoSourceBox->addItem(tr("camera"));
    ui->cameraFacingBox->addItem(tr("back"));
    ui->cameraFacingBox->addItem(tr("front"));

    ui->formatBox->addItem("mp4");
    ui->formatBox->addItem("mkv");

    ui->lockOrientationBox->addItem(tr("no lock"));
    ui->lockOrientationBox->addItem("0");
    ui->lockOrientationBox->addItem("90");
    ui->lockOrientationBox->addItem("180");
    ui->lockOrientationBox->addItem("270");
    ui->lockOrientationBox->setCurrentIndex(0);

    ui->decodeModeBox->addItem(tr("FFmpeg + OpenGL (Universal Default)"));
    ui->decodeModeBox->addItem(tr("VideoToolbox + Metal (Apple Silicon Only)"));
    ui->decodeModeBox->setCurrentIndex(0);

#ifndef Q_OS_MACOS
    // 非 macOS：隐藏整个解码模式控件行
    ui->decodeModeLabel->hide();
    ui->decodeModeBox->hide();
#elif !defined(__arm64__)
    // Intel Mac：移除 VideoToolbox 选项，用户只看到 FFmpeg
    ui->decodeModeBox->removeItem(1);
#endif

    // 加载IP历史记录
    loadIpHistory();

    // 加载端口历史记录
    loadPortHistory();

    // 为deviceIpEdt添加右键菜单
    if (ui->deviceIpEdt->lineEdit()) {
        ui->deviceIpEdt->lineEdit()->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(ui->deviceIpEdt->lineEdit(), &QWidget::customContextMenuRequested,
                this, &Dialog::showIpEditMenu);
    }
    
    // 为devicePortEdt添加右键菜单
    if (ui->devicePortEdt->lineEdit()) {
        ui->devicePortEdt->lineEdit()->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(ui->devicePortEdt->lineEdit(), &QWidget::customContextMenuRequested,
                this, &Dialog::showPortEditMenu);
    }
    initAdvancedDisplayUi();

    auto *configTabs = new QTabWidget(ui->rightWidget);
    auto *startConfigPage = new QWidget(configTabs);
    auto *advancedDisplayPage = new QWidget(configTabs);
    auto *advancedConfigPage = new QWidget(configTabs);
    auto *startConfigLayout = new QVBoxLayout(startConfigPage);
    auto *advancedDisplayLayout = new QVBoxLayout(advancedDisplayPage);
    startConfigLayout->setContentsMargins(0, 0, 0, 0);
    advancedDisplayLayout->setContentsMargins(0, 0, 0, 0);

    ui->verticalLayout_5->removeWidget(ui->adbGroupBox);
    ui->verticalLayout_5->removeWidget(ui->outEdit);
    ui->verticalLayout_6->removeWidget(ui->configGroupBox);
    ui->verticalLayout_6->removeWidget(ui->usbGroupBox);
    ui->verticalLayout_6->removeWidget(ui->wirelessGroupBox);
    ui->verticalLayout_6->removeWidget(m_advancedDisplayGroup);
    delete ui->verticalLayout_6->takeAt(0);

    ui->verticalLayout_5->addWidget(ui->usbGroupBox);
    ui->verticalLayout_5->addWidget(ui->wirelessGroupBox);
    startConfigLayout->addWidget(ui->configGroupBox);
    startConfigLayout->addWidget(ui->adbGroupBox);
    startConfigLayout->addWidget(ui->outEdit, 1);
    advancedDisplayLayout->addWidget(m_advancedDisplayGroup);
    advancedDisplayLayout->addStretch();
    initAdvancedConfigUi(advancedConfigPage);
    configTabs->addTab(startConfigPage, tr("Start Config"));
    configTabs->addTab(advancedDisplayPage, tr("Advanced Display"));
    configTabs->addTab(advancedConfigPage, tr("Advanced Config"));

    // 设备管理页：无线设备列表 + 逐台修正端口 + 批量安装 apk
    auto *deviceManagePage = new QWidget(configTabs);
    auto *deviceManageLayout = new QVBoxLayout(deviceManagePage);
    deviceManageLayout->setContentsMargins(0, 0, 0, 0);

    auto *wirelessGroup = new QGroupBox(tr("Wireless devices"), deviceManagePage);
    auto *wirelessLayout = new QVBoxLayout(wirelessGroup);

    // 手动添加设备行：输入 IP（可带端口）+ 可选设备名，点 Add 执行 adb connect
    // 连接成功后设备名自动存为昵称（与左侧窗口共用 Config 昵称）
    auto *addDeviceRow = new QHBoxLayout();
    m_addDeviceIpEdit = new QLineEdit(wirelessGroup);
    m_addDeviceIpEdit->setPlaceholderText(tr("Device IP (e.g. 192.168.1.100)"));
    m_addDeviceNameEdit = new QLineEdit(wirelessGroup);
    m_addDeviceNameEdit->setPlaceholderText(tr("Name (optional)"));
    m_addDeviceBtn = new QPushButton(tr("Add"), wirelessGroup);
    addDeviceRow->addWidget(m_addDeviceIpEdit, 2);
    addDeviceRow->addWidget(m_addDeviceNameEdit, 1);
    addDeviceRow->addWidget(m_addDeviceBtn);
    connect(m_addDeviceIpEdit, &QLineEdit::returnPressed, m_addDeviceBtn, &QPushButton::click);
    connect(m_addDeviceNameEdit, &QLineEdit::returnPressed, m_addDeviceBtn, &QPushButton::click);
    wirelessLayout->addLayout(addDeviceRow);
    m_addDeviceStatusLabel = new QLabel(wirelessGroup);
    m_addDeviceStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
    wirelessLayout->addWidget(m_addDeviceStatusLabel);

    m_wirelessDeviceList = new QListWidget(wirelessGroup);
    m_wirelessDeviceList->setSelectionMode(QAbstractItemView::ExtendedSelection);
    wirelessLayout->addWidget(m_wirelessDeviceList);
    auto *fixPortRow = new QHBoxLayout();
    m_refreshWirelessDevicesBtn = new QPushButton(tr("Refresh"), wirelessGroup);
    m_fixSelectedDevicePortBtn = new QPushButton(tr("Fix port of selected device"), wirelessGroup);
    m_fixSelectedDevicePortBtn->setEnabled(false);
    fixPortRow->addWidget(m_refreshWirelessDevicesBtn);
    fixPortRow->addWidget(m_fixSelectedDevicePortBtn);
    wirelessLayout->addLayout(fixPortRow);
    deviceManageLayout->addWidget(wirelessGroup);

    auto *installGroup = new QGroupBox(tr("Batch install APK"), deviceManagePage);
    auto *installLayout = new QFormLayout(installGroup);
    m_apkFileEdit = new QLineEdit(installGroup);
    m_apkFileEdit->setPlaceholderText(tr("not selected"));
    m_selectApkFileBtn = new QPushButton(tr("Select APK file..."), installGroup);
    auto *apkRow = new QHBoxLayout();
    apkRow->addWidget(m_apkFileEdit, 1);
    apkRow->addWidget(m_selectApkFileBtn);
    installLayout->addRow(tr("APK"), apkRow);
    m_batchInstallBtn = new QPushButton(tr("Install to selected devices"), installGroup);
    m_batchInstallBtn->setEnabled(false);
    installLayout->addRow(m_batchInstallBtn);
    m_installProgress = new QProgressBar(installGroup);
    m_installProgress->setRange(0, 100);
    m_installProgress->setValue(0);
    installLayout->addRow(tr("Progress"), m_installProgress);
    m_installStatusLabel = new QLabel(tr("no device selected"), installGroup);
    installLayout->addRow(tr("Status"), m_installStatusLabel);
    deviceManageLayout->addWidget(installGroup);
    deviceManageLayout->addStretch();

    configTabs->addTab(deviceManagePage, tr("Device Manager"));
    configTabs->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    ui->verticalLayout_6->addWidget(configTabs);

    ui->leftWidget->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    ui->leftWidget->setMinimumWidth(0);
    ui->horizontalLayout_11->setStretch(0, 1);
    ui->horizontalLayout_11->setStretch(1, 2);
    ui->horizontalLayout->setStretch(0, 1);
    ui->horizontalLayout->setStretch(2, 0);

    for (QComboBox *comboBox : findChildren<QComboBox *>()) {
        comboBox->view()->setItemDelegate(new ComboBoxItemDelegate(comboBox->view()));
    }

    QSizePolicy simpleModePolicy = ui->simpleGroupBox->sizePolicy();
    simpleModePolicy.setVerticalPolicy(QSizePolicy::Expanding);
    ui->simpleGroupBox->setSizePolicy(simpleModePolicy);

    QSizePolicy logPolicy = ui->outEdit->sizePolicy();
    logPolicy.setVerticalPolicy(QSizePolicy::Expanding);
    ui->outEdit->setSizePolicy(logPolicy);
    ui->verticalLayout_5->setStretch(0, 0);
    ui->verticalLayout_5->setStretch(1, 1);
    ui->verticalLayout_5->setStretch(2, 0);
    ui->verticalLayout_5->setStretch(3, 0);
    ui->verticalLayout_4->setStretch(2, 1);
    ui->verticalLayout_6->setStretch(0, 1);
}

void Dialog::initAdvancedDisplayUi()
{
    m_advancedDisplayGroup = new QGroupBox(tr("Advanced display"), this);
    m_advancedDisplayGroup->setCheckable(true);
    m_advancedDisplayGroup->setChecked(false);
    auto *layout = new QFormLayout(m_advancedDisplayGroup);
    layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    m_displayModeBox = new QComboBox(m_advancedDisplayGroup);
    m_displayModeBox->addItem(tr("Primary display"));
    m_displayModeBox->addItem(tr("Existing display ID"));
    m_displayModeBox->addItem(tr("New virtual display"));
    layout->addRow(tr("Display mode"), m_displayModeBox);

    m_displayIdEdit = new QLineEdit(m_advancedDisplayGroup);
    m_displayIdEdit->setPlaceholderText("1");
    layout->addRow(tr("Display ID"), m_displayIdEdit);

    m_newDisplayEdit = new QLineEdit(m_advancedDisplayGroup);
    m_newDisplayEdit->setPlaceholderText("1920x1080/240");
    layout->addRow(tr("Virtual size / DPI"), m_newDisplayEdit);

    m_cropEdit = new QLineEdit(m_advancedDisplayGroup);
    m_cropEdit->setPlaceholderText("width:height:x:y");
    layout->addRow(tr("Crop"), m_cropEdit);

    m_flexDisplayCheck = new QCheckBox(tr("Resize virtual display with window"), m_advancedDisplayGroup);
    layout->addRow(m_flexDisplayCheck);
    m_displayImePolicyBox = new QComboBox(m_advancedDisplayGroup);
    m_displayImePolicyBox->addItem(tr("Server default"), "");
    m_displayImePolicyBox->addItem("local", "local");
    m_displayImePolicyBox->addItem("fallback", "fallback");
    m_displayImePolicyBox->addItem("hide", "hide");
    layout->addRow(tr("IME policy"), m_displayImePolicyBox);
    m_vdSystemDecorationsCheck = new QCheckBox(tr("Show system decorations"), m_advancedDisplayGroup);
    m_vdSystemDecorationsCheck->setChecked(true);
    layout->addRow(m_vdSystemDecorationsCheck);
    m_vdDestroyContentCheck = new QCheckBox(tr("Destroy content on close"), m_advancedDisplayGroup);
    m_vdDestroyContentCheck->setChecked(true);
    layout->addRow(m_vdDestroyContentCheck);
    m_keepActiveCheck = new QCheckBox(tr("Keep device active"), m_advancedDisplayGroup);
    layout->addRow(m_keepActiveCheck);
    auto *startAppWidget = new QWidget(m_advancedDisplayGroup);
    auto *startAppLayout = new QHBoxLayout(startAppWidget);
    startAppLayout->setContentsMargins(0, 0, 0, 0);
    m_startAppBox = new QComboBox(startAppWidget);
    m_startAppBox->setEditable(true);
    m_startAppBox->setInsertPolicy(QComboBox::NoInsert);
    m_startAppBox->setPlaceholderText("com.android.settings");
    m_startAppBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_refreshAppsBtn = new QPushButton(tr("refresh"), startAppWidget);
    m_refreshAppsBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_refreshAppsBtn->setFixedWidth(m_refreshAppsBtn->sizeHint().width());
    startAppLayout->addWidget(m_startAppBox);
    startAppLayout->addWidget(m_refreshAppsBtn);
    layout->addRow(tr("Start app"), startAppWidget);

    connect(m_displayModeBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &Dialog::updateAdvancedDisplayUi);
    connect(m_flexDisplayCheck, &QCheckBox::toggled, this, &Dialog::updateAdvancedDisplayUi);
    connect(m_refreshAppsBtn, &QPushButton::clicked, this, &Dialog::refreshApps);
    updateAdvancedDisplayUi();
}

void Dialog::initAdvancedConfigUi(QWidget *parent)
{
    auto *pageLayout = new QVBoxLayout(parent);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    auto *scrollArea = new QScrollArea(parent);
    scrollArea->setWidgetResizable(true);
    scrollArea->setFrameShape(QFrame::NoFrame);
    auto *content = new QWidget(scrollArea);
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, 0, 0, 0);

    auto *group = new QGroupBox(tr("Application configuration"), content);
    auto *layout = new QFormLayout(group);
    layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    m_configLanguageBox = new QComboBox(group);
    m_configLanguageBox->addItem(tr("Automatic"), "Auto");
    m_configLanguageBox->addItem("简体中文", "zh_CN");
    m_configLanguageBox->addItem("English", "en_US");
    m_configLanguageBox->addItem("日本語", "ja_JP");
    m_configLanguageBox->addItem("한국어", "ko_KR");
    layout->addRow(tr("Language"), m_configLanguageBox);

    m_configTitleEdit = new QLineEdit(group);
    layout->addRow(tr("Window title"), m_configTitleEdit);

    m_configPushPathEdit = new QLineEdit(group);
    m_configPushPathEdit->setPlaceholderText("/sdcard/");
    layout->addRow(tr("Push file path"), m_configPushPathEdit);

    m_configMaxFpsSpin = new QSpinBox(group);
    m_configMaxFpsSpin->setRange(0, 1000);
    m_configMaxFpsSpin->setSpecialValueText(tr("Unlimited"));
    layout->addRow(tr("Maximum FPS"), m_configMaxFpsSpin);

    m_configRenderExpiredCheck = new QCheckBox(tr("Render expired video frames"), group);
    layout->addRow(m_configRenderExpiredCheck);

    m_configOpenGlBox = new QComboBox(group);
    m_configOpenGlBox->addItem(tr("Automatic"), -1);
    m_configOpenGlBox->addItem(tr("Software OpenGL"), 0);
    m_configOpenGlBox->addItem(tr("OpenGL ES"), 1);
    m_configOpenGlBox->addItem(tr("Desktop OpenGL"), 2);
    m_configOpenGlBox->setToolTip(tr("Takes effect after restarting QtScrcpy."));
    layout->addRow(tr("OpenGL backend"), m_configOpenGlBox);

    m_configServerPathEdit = new QLineEdit(group);
    m_configServerPathEdit->setPlaceholderText("/data/local/tmp/scrcpy-server.jar");
    layout->addRow(tr("Device server path"), m_configServerPathEdit);

    m_configAdbPathEdit = new QLineEdit(group);
    m_configAdbPathEdit->setPlaceholderText(tr("Use bundled ADB"));
    layout->addRow(tr("ADB executable"), m_configAdbPathEdit);

    m_configCodecOptionsEdit = new QLineEdit(group);
    m_configCodecOptionsEdit->setPlaceholderText("profile=1,level=2");
    layout->addRow(tr("Codec options"), m_configCodecOptionsEdit);

    m_configCodecNameEdit = new QLineEdit(group);
    m_configCodecNameEdit->setPlaceholderText("OMX.qcom.video.encoder.avc");
    layout->addRow(tr("Codec name"), m_configCodecNameEdit);

    m_configLogLevelBox = new QComboBox(group);
    m_configLogLevelBox->addItem("verbose", "verbose");
    m_configLogLevelBox->addItem("debug", "debug");
    m_configLogLevelBox->addItem("info", "info");
    m_configLogLevelBox->addItem("warn", "warn");
    m_configLogLevelBox->addItem("error", "error");
    layout->addRow(tr("Log level"), m_configLogLevelBox);

    auto *buttons = new QHBoxLayout();
    auto *openConfigButton = new QPushButton(tr("Open Config Directory"), group);
    auto *openKeymapButton = new QPushButton(tr("Open Keymap Directory"), group);
    auto *saveButton = new QPushButton(tr("Save"), group);
    buttons->addWidget(openConfigButton);
    buttons->addWidget(openKeymapButton);
    buttons->addStretch();
    buttons->addWidget(saveButton);
    layout->addRow(buttons);

    contentLayout->addWidget(group);
    contentLayout->addStretch();
    scrollArea->setWidget(content);
    pageLayout->addWidget(scrollArea);

    connect(openConfigButton, &QPushButton::clicked, this, [this] {
        openUserDirectory(Config::getInstance().getConfigDirectory());
    });
    connect(openKeymapButton, &QPushButton::clicked, this, [this] {
        openUserDirectory(getKeyMapPath());
    });
    connect(saveButton, &QPushButton::clicked, this, &Dialog::saveAdvancedConfig);
    loadAdvancedConfig();
}

void Dialog::loadAdvancedConfig()
{
    Config &config = Config::getInstance();
    m_configLanguageBox->setCurrentIndex(qMax(0, m_configLanguageBox->findData(config.getLanguage())));
    m_configTitleEdit->setText(config.getTitle());
    m_configPushPathEdit->setText(config.getPushFilePath());
    m_configMaxFpsSpin->setValue(qBound(0, config.getMaxFps(), m_configMaxFpsSpin->maximum()));
    m_configRenderExpiredCheck->setChecked(config.getRenderExpiredFrames() != 0);
    m_configOpenGlBox->setCurrentIndex(qMax(0, m_configOpenGlBox->findData(config.getDesktopOpenGL())));
    m_configServerPathEdit->setText(config.getServerPath());
    m_configAdbPathEdit->setText(config.getAdbPath());
    m_configCodecOptionsEdit->setText(config.getCodecOptions());
    m_configCodecNameEdit->setText(config.getCodecName());
    m_configLogLevelBox->setCurrentIndex(qMax(0, m_configLogLevelBox->findData(config.getLogLevel())));
}

void Dialog::saveAdvancedConfig()
{
    QString pushPath = m_configPushPathEdit->text().trimmed();
    if (!pushPath.isEmpty() && !pushPath.endsWith('/')) {
        pushPath += '/';
    }

    QMap<QString, QVariant> values;
    values.insert("Language", m_configLanguageBox->currentData());
    values.insert("WindowTitle", m_configTitleEdit->text().trimmed());
    values.insert("PushFilePath", pushPath);
    values.insert("MaxFps", m_configMaxFpsSpin->value());
    values.insert("RenderExpiredFrames", m_configRenderExpiredCheck->isChecked() ? 1 : 0);
    values.insert("UseDesktopOpenGL", m_configOpenGlBox->currentData());
    values.insert("ServerPath", m_configServerPathEdit->text().trimmed());
    values.insert("AdbPath", m_configAdbPathEdit->text().trimmed());
    values.insert("CodecOptions", m_configCodecOptionsEdit->text().trimmed());
    values.insert("CodecName", m_configCodecNameEdit->text().trimmed());
    values.insert("LogLevel", m_configLogLevelBox->currentData());

    if (!Config::getInstance().updateCommonConfig(values)) {
        QMessageBox::warning(this, tr("Save failed"), tr("Unable to save config.ini."));
        return;
    }
    m_configPushPathEdit->setText(pushPath);
    QMessageBox::information(this, tr("Configuration saved"),
                             tr("The settings were saved to config.ini. Restart QtScrcpy for all changes to take effect."));
}

void Dialog::openUserDirectory(const QString &path)
{
    if (!QDir().mkpath(path) || !QDesktopServices::openUrl(QUrl::fromLocalFile(path))) {
        QMessageBox::warning(this, tr("Open directory failed"), path);
    }
}

void Dialog::updateAdvancedDisplayUi()
{
    if (!m_displayModeBox) {
        return;
    }
    const bool existing = m_displayModeBox->currentIndex() == 1;
    const bool virtualDisplay = m_displayModeBox->currentIndex() == 2;
    m_displayIdEdit->setEnabled(existing);
    m_newDisplayEdit->setEnabled(virtualDisplay);
    m_flexDisplayCheck->setEnabled(virtualDisplay);
    if (!virtualDisplay) {
        m_flexDisplayCheck->setChecked(false);
    }
    m_displayImePolicyBox->setEnabled(virtualDisplay);
    m_vdSystemDecorationsCheck->setEnabled(virtualDisplay);
    m_vdDestroyContentCheck->setEnabled(virtualDisplay);
    m_cropEdit->setEnabled(!m_flexDisplayCheck->isChecked());
}

void Dialog::updateBootConfig(bool toView)
{
    if (toView) {
        UserBootConfig config = Config::getInstance().getUserBootConfig();

        if (config.bitRate == 0) {
            ui->bitRateBox->setCurrentText("Mbps");
        } else if (config.bitRate % 1000000 == 0) {
            ui->bitRateEdit->setText(QString::number(config.bitRate / 1000000));
            ui->bitRateBox->setCurrentText("Mbps");
        } else {
            ui->bitRateEdit->setText(QString::number(config.bitRate / 1000));
            ui->bitRateBox->setCurrentText("Kbps");
        }

        ui->maxSizeBox->setCurrentIndex(config.maxSizeIndex);
        ui->formatBox->setCurrentIndex(config.recordFormatIndex);
        ui->recordPathEdt->setText(config.recordPath);
        ui->lockOrientationBox->setCurrentIndex(config.lockOrientationIndex);
        ui->framelessCheck->setChecked(config.framelessWindow);
        ui->recordScreenCheck->setChecked(config.recordScreen);
        ui->notDisplayCheck->setChecked(config.recordBackground);
        ui->useReverseCheck->setChecked(config.reverseConnect);
        ui->fpsCheck->setChecked(config.showFPS);
        ui->alwaysTopCheck->setChecked(config.windowOnTop);
        ui->closeScreenCheck->setChecked(config.autoOffScreen);
        ui->stayAwakeCheck->setChecked(config.keepAlive);
        ui->useSingleModeCheck->setChecked(config.simpleMode);
        ui->autoUpdatecheckBox->setChecked(config.autoUpdateDevice);
        ui->showToolbar->setChecked(config.showToolbar);
        ui->quitOnCloseCheck->setChecked(config.quitOnClose);
        ui->decodeModeBox->setCurrentIndex(config.decodeMode);
        ui->codecModeBox->setCurrentIndex(config.codecModeIndex);

        // Restore encoder preset dialog state (if dialog was previously opened)
        if (m_presetDialog) {
            m_presetDialog->setLevel(config.presetLevel);
        }
        ui->videoSourceBox->setCurrentIndex(config.videoSource);
        ui->cameraFacingBox->setCurrentIndex(qBound(0, config.cameraFacing, 1));
        if (m_advancedDisplayGroup) {
            m_advancedDisplayGroup->setChecked(config.advancedDisplay);
            m_displayModeBox->setCurrentIndex(qBound(0, config.displayMode, 2));
            m_displayIdEdit->setText(config.displayId);
            m_newDisplayEdit->setText(config.newDisplay);
            m_cropEdit->setText(config.crop);
            m_flexDisplayCheck->setChecked(config.flexDisplay);
            m_displayImePolicyBox->setCurrentIndex(qMax(0, m_displayImePolicyBox->findData(config.displayImePolicy)));
            m_vdSystemDecorationsCheck->setChecked(config.vdSystemDecorations);
            m_vdDestroyContentCheck->setChecked(config.vdDestroyContent);
            m_keepActiveCheck->setChecked(config.keepActive);
            m_startAppBox->setEditText(config.startApp);
            updateAdvancedDisplayUi();
        }
        updateVideoSourceUi();
    } else {
        UserBootConfig config = Config::getInstance().getUserBootConfig();

        config.bitRate = getBitRate();
        config.maxSizeIndex = ui->maxSizeBox->currentIndex();
        config.recordFormatIndex = ui->formatBox->currentIndex();
        config.recordPath = ui->recordPathEdt->text();
        config.lockOrientationIndex = ui->lockOrientationBox->currentIndex();
        config.recordScreen = ui->recordScreenCheck->isChecked();
        config.recordBackground = ui->notDisplayCheck->isChecked();
        config.reverseConnect = ui->useReverseCheck->isChecked();
        config.showFPS = ui->fpsCheck->isChecked();
        config.windowOnTop = ui->alwaysTopCheck->isChecked();
        config.autoOffScreen = ui->closeScreenCheck->isChecked();
        config.framelessWindow = ui->framelessCheck->isChecked();
        config.keepAlive = ui->stayAwakeCheck->isChecked();
        config.simpleMode = ui->useSingleModeCheck->isChecked();
        config.autoUpdateDevice = ui->autoUpdatecheckBox->isChecked();
        config.showToolbar = ui->showToolbar->isChecked();
        config.quitOnClose = ui->quitOnCloseCheck->isChecked();
        config.decodeMode = ui->decodeModeBox->currentIndex();
        config.codecModeIndex = ui->codecModeBox->currentIndex();

        // Save encoder preset dialog state (if opened)
        if (m_presetDialog) {
            config.presetLevel = m_presetDialog->selectedLevel();
        }

        config.videoSource = ui->videoSourceBox->currentIndex();
        config.cameraFacing = qMin(ui->cameraFacingBox->currentIndex(), 1);
        if (m_advancedDisplayGroup) {
            config.advancedDisplay = m_advancedDisplayGroup->isChecked();
            config.displayMode = m_displayModeBox->currentIndex();
            config.displayId = m_displayIdEdit->text().trimmed();
            config.newDisplay = m_newDisplayEdit->text().trimmed();
            config.crop = m_cropEdit->text().trimmed();
            config.flexDisplay = m_flexDisplayCheck->isChecked();
            config.displayImePolicy = m_displayImePolicyBox->currentData().toString();
            config.vdSystemDecorations = m_vdSystemDecorationsCheck->isChecked();
            config.vdDestroyContent = m_vdDestroyContentCheck->isChecked();
            config.keepActive = m_keepActiveCheck->isChecked();
            config.startApp = m_startAppBox->currentData().toString();
            if (config.startApp.isEmpty()) {
                config.startApp = m_startAppBox->currentText().trimmed();
            }
        }

        // 保存当前IP到历史记录
        QString currentIp = ui->deviceIpEdt->currentText().trimmed();
        if (!currentIp.isEmpty()) {
            saveIpHistory(currentIp);
        }

        Config::getInstance().setUserBootConfig(config);
    }
}

void Dialog::execAdbCmd()
{
    if (checkAdbRun()) {
        return;
    }
    QString cmd = ui->adbCommandEdt->text().trimmed();
    outLog("adb " + cmd, false);
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    m_adb.execute(ui->serialBox->currentText().trimmed(), cmd.split(" ", Qt::SkipEmptyParts));
#else
    m_adb.execute(ui->serialBox->currentText().trimmed(), cmd.split(" ", QString::SkipEmptyParts));
#endif
}

void Dialog::delayMs(int ms)
{
    QTime dieTime = QTime::currentTime().addMSecs(ms);

    while (QTime::currentTime() < dieTime) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
    }
}

QString Dialog::getGameScript(const QString &fileName)
{
    if (fileName.isEmpty()) {
        return "";
    }

    QFile loadFile(getKeyMapPath() + "/" + fileName);
    if (!loadFile.exists()) {
        loadFile.setFileName(getDefaultKeyMapPath() + "/" + fileName);
    }
    if (!loadFile.open(QIODevice::ReadOnly)) {
        outLog("open file failed:" + fileName, true);
        return "";
    }

    QString ret = loadFile.readAll();
    loadFile.close();
    return ret;
}

void Dialog::slotActivated(QSystemTrayIcon::ActivationReason reason)
{
    switch (reason) {
    case QSystemTrayIcon::Trigger:
#ifdef Q_OS_WIN32
        this->show();
#endif
        break;
    default:
        break;
    }
}

void Dialog::bringToFront()
{
    show();
    setWindowState((windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    raise();
    activateWindow();
}

void Dialog::closeEvent(QCloseEvent *event)
{
    if (ui->quitOnCloseCheck->isChecked()) {
        // The user opted out of the system tray: closing the window quits the app.
        // Ignore the event (instead of accepting it) so WA_DeleteOnClose does not
        // delete this dialog here; main() deletes it after the event loop returns.
        m_hideIcon->hide();
        event->ignore();
        qApp->quit();
        return;
    }

    this->hide();
    if (!Config::getInstance().getTrayMessageShown()) {
        Config::getInstance().setTrayMessageShown(true);
        m_hideIcon->showMessage(tr("Notice"),
                                tr("Hidden here!"),
                                QSystemTrayIcon::Information,
                                3000);
    }
    event->ignore();
}

void Dialog::on_updateDevice_clicked()
{
    if (checkAdbRun()) {
        return;
    }
    outLog("update devices...", false);
    m_adb.execute("", QStringList() << "devices");
}

void Dialog::updateVideoSourceUi()
{
    const bool camera = ui->videoSourceBox->currentIndex() == qsc::VIDEO_SOURCE_CAMERA;
    ui->cameraFacingLabel->setEnabled(camera);
    ui->cameraFacingBox->setEnabled(camera);
    ui->refreshCameraBtn->setEnabled(camera);
    ui->closeScreenCheck->setEnabled(!camera);
    ui->stayAwakeCheck->setEnabled(!camera);
    ui->gameBox->setEnabled(!camera);
    ui->refreshGameScriptBtn->setEnabled(!camera);
    ui->applyScriptBtn->setEnabled(!camera);
    ui->installSndcpyBtn->setEnabled(!camera);
    ui->startAudioBtn->setEnabled(!camera);
    if (m_advancedDisplayGroup) {
        m_advancedDisplayGroup->setEnabled(!camera);
    }
}

void Dialog::on_videoSourceBox_currentIndexChanged(int)
{
    updateVideoSourceUi();
}

void Dialog::on_startServerBtn_clicked()
{
    outLog("start server...", false);

    // this is ok that "original" toUshort is 0
    quint16 videoSize = ui->maxSizeBox->currentText().trimmed().toUShort();
    qsc::DeviceParams params;
    params.serial = ui->serialBox->currentText().trimmed();
    params.maxSize = videoSize;
    params.bitRate = getBitRate();
    // on devices with Android >= 10, the capture frame rate can be limited
    params.maxFps = static_cast<quint32>(Config::getInstance().getMaxFps());
    params.videoSource = static_cast<qsc::VideoSource>(ui->videoSourceBox->currentIndex());
    params.cameraFacing = ui->cameraFacingBox->currentIndex() == 1
            ? qsc::CAMERA_FACING_FRONT
            : qsc::CAMERA_FACING_BACK;
    params.cameraId = ui->cameraFacingBox->currentData().toString();
    const bool camera = params.videoSource == qsc::VIDEO_SOURCE_CAMERA;
    params.closeScreen = !camera && ui->closeScreenCheck->isChecked();
    params.useReverse = ui->useReverseCheck->isChecked();
    params.display = !ui->notDisplayCheck->isChecked();
    params.renderExpiredFrames = Config::getInstance().getRenderExpiredFrames();
    if (ui->lockOrientationBox->currentIndex() > 0) {
        params.captureOrientationLock = 1;
        params.captureOrientation = (ui->lockOrientationBox->currentIndex() - 1) * 90;
    }
    // Camera sensors expose their video stream in landscape by default. Rotate
    // the default camera preview to portrait, while preserving an explicit
    // orientation selected by the user.
    if (camera && params.captureOrientationLock == 0) {
        params.captureOrientation = 90;
    }
    params.stayAwake = !camera && ui->stayAwakeCheck->isChecked();
    params.recordFile = ui->recordScreenCheck->isChecked();
    params.recordPath = ui->recordPathEdt->text().trimmed();
    params.recordFileFormat = ui->formatBox->currentText().trimmed();
    params.serverLocalPath = getServerPath();
    params.serverRemotePath = Config::getInstance().getServerPath();
    params.pushFilePath = Config::getInstance().getPushFilePath();
    params.gameScript = camera ? QString() : getGameScript(ui->gameBox->currentText());
    params.logLevel = Config::getInstance().getLogLevel();
    // Apply an encoder preset (when a preset mode is selected) or the ini default.
    const int codecModeIndex = ui->codecModeBox->currentIndex();
    if (codecModeIndex > 0) {
        const EncoderPreset &preset = EncoderPresetRegistry::all().at(codecModeIndex - 1);
        // Restore from the open dialog's selection, or fall back to the saved tier.
        int level = 1;
        if (m_presetDialog) {
            level = m_presetDialog->selectedLevel();
        } else {
            level = Config::getInstance().getUserBootConfig().presetLevel;
        }
        QString codecOptions;
        quint32 bitRate = 0;
        preset.buildParams(level, codecOptions, bitRate);
        params.codecOptions = codecOptions;
        if (!preset.codecName.isEmpty()) {
            params.codecName = preset.codecName;
        }
        if (bitRate > 0) {
            params.bitRate = bitRate;
        }
    } else {
        params.codecOptions = Config::getInstance().getCodecOptions();
        params.codecName = Config::getInstance().getCodecName();
    }
    params.scid = QRandomGenerator::global()->bounded(1, 10000) & 0x7FFFFFFF;
    params.decodeMode = ui->decodeModeBox->currentIndex();
    // Disabled widgets may remain checked from persisted settings. Advanced
    // display options are not valid for camera capture, so never copy them
    // into camera session parameters.
    if (!camera && m_advancedDisplayGroup && m_advancedDisplayGroup->isChecked()) {
        const int displayMode = m_displayModeBox->currentIndex();
        if (displayMode == 1) {
            bool ok = false;
            const int displayId = m_displayIdEdit->text().trimmed().toInt(&ok);
            if (!ok || displayId < 0) {
                outLog(tr("invalid display ID"));
                return;
            }
            params.displayId = displayId;
        } else if (displayMode == 2) {
            params.newDisplay = m_newDisplayEdit->text().trimmed();
            if (params.newDisplay.isEmpty()) {
                // Match scrcpy's flex default (1280x960 at 160 dpi) while
                // keeping the command-line parameter explicit.
                params.newDisplay = "1280x960/160";
            }
            params.flexDisplay = m_flexDisplayCheck->isChecked();
            params.vdSystemDecorations = m_vdSystemDecorationsCheck->isChecked();
            params.vdDestroyContent = m_vdDestroyContentCheck->isChecked();
            params.displayImePolicy = m_displayImePolicyBox->currentData().toString();
        }
        params.keepActive = m_keepActiveCheck->isChecked();
        params.startApp = m_startAppBox->currentData().toString();
        if (params.startApp.isEmpty()) {
            params.startApp = m_startAppBox->currentText().trimmed();
        }
        // scrcpy forbids crop with flex display. Preserve the entered value
        // for a later non-flex session, but never pass it to the server.
        params.crop = params.flexDisplay ? QString() : m_cropEdit->text().trimmed();
    }
    if (params.flexDisplay && (params.newDisplay.isEmpty() || !params.display || !params.crop.isEmpty())) {
        outLog(tr("flex display requires video, a new virtual display, and no crop"));
        return;
    }

    const bool needsVirtualDisplayCheck = !params.newDisplay.isEmpty();
    if (!camera && !needsVirtualDisplayCheck) {
        qsc::IDeviceManage::getInstance().connectDevice(params);
        return;
    }

    auto *versionAdb = new qsc::AdbProcess(this);
    connect(versionAdb, &qsc::AdbProcess::adbProcessResult, this,
            [this, versionAdb, camera, params](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            bool ok = false;
            const int sdk = versionAdb->getStdOut().trimmed().toInt(&ok);
            const int minimumSdk = camera ? 31 : 29;
            if (ok && sdk >= minimumSdk) {
                qsc::IDeviceManage::getInstance().connectDevice(params);
            } else {
                outLog(camera ? tr("camera preview requires Android 12 or later")
                              : tr("virtual display requires Android 10 or later"));
            }
            versionAdb->deleteLater();
        } else if (result == qsc::AdbProcess::AER_ERROR_EXEC
                   || result == qsc::AdbProcess::AER_ERROR_START
                   || result == qsc::AdbProcess::AER_ERROR_MISSING_BINARY) {
            outLog(tr("could not verify Android version for camera preview"));
            versionAdb->deleteLater();
        }
    });
    versionAdb->execute(params.serial, QStringList() << "shell" << "getprop" << "ro.build.version.sdk");
}

void Dialog::on_refreshCameraBtn_clicked()
{
    const QString serial = ui->serialBox->currentText().trimmed();
    if (serial.isEmpty()) {
        outLog(tr("no device"));
        return;
    }
    if (qsc::IDeviceManage::getInstance().getDevice(serial)) {
        outLog(tr("stop preview first"));
        return;
    }

    ui->refreshCameraBtn->setEnabled(false);
    ui->refreshCameraBtn->setText("...");

    auto *pushAdb = new qsc::AdbProcess(this);
    connect(pushAdb, &qsc::AdbProcess::adbProcessResult, this,
            [this, pushAdb, serial](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            pushAdb->deleteLater();

            auto *listAdb = new qsc::AdbProcess(this);
            connect(listAdb, &qsc::AdbProcess::adbProcessResult, this,
                    [this, listAdb](qsc::AdbProcess::ADB_EXEC_RESULT listResult) {
                if (listResult == qsc::AdbProcess::AER_SUCCESS_START) {
                    return;
                }
                ui->refreshCameraBtn->setText(tr("refresh"));
                ui->refreshCameraBtn->setEnabled(ui->videoSourceBox->currentIndex() == qsc::VIDEO_SOURCE_CAMERA);

                if (listResult != qsc::AdbProcess::AER_SUCCESS_EXEC) {
                    outLog(tr("camera refresh failed"));
                    listAdb->deleteLater();
                    return;
                }

                const QString output = listAdb->getStdOut() + '\n' + listAdb->getErrorOut();
                const QRegularExpression pattern(R"(--camera-id=(\S+)\s+\(([^,\)]+))");
                QRegularExpressionMatchIterator matches = pattern.globalMatch(output);

                const int facingIndex = ui->cameraFacingBox->currentIndex();
                ui->cameraFacingBox->clear();
                ui->cameraFacingBox->addItem(tr("back"));
                ui->cameraFacingBox->addItem(tr("front"));

                int cameraCount = 0;
                while (matches.hasNext()) {
                    const QRegularExpressionMatch match = matches.next();
                    const QString cameraId = match.captured(1);
                    const QString facing = match.captured(2).trimmed();
                    ui->cameraFacingBox->addItem(QString("%1 (%2)").arg(cameraId, facing), cameraId);
                    ++cameraCount;
                }

                ui->cameraFacingBox->setCurrentIndex(qMin(facingIndex, ui->cameraFacingBox->count() - 1));
                outLog(cameraCount ? tr("camera refreshed") : tr("no camera"));
                listAdb->deleteLater();
            });

            QStringList args;
            args << "shell";
            args << QString("CLASSPATH=%1").arg(Config::getInstance().getServerPath());
            args << "app_process" << "/" << "com.genymobile.scrcpy.Server" << "4.1";
            args << "list_cameras=true" << "log_level=info";
            listAdb->execute(serial, args);
        } else if (result == qsc::AdbProcess::AER_ERROR_EXEC
                   || result == qsc::AdbProcess::AER_ERROR_START
                   || result == qsc::AdbProcess::AER_ERROR_MISSING_BINARY) {
            ui->refreshCameraBtn->setText(tr("refresh"));
            ui->refreshCameraBtn->setEnabled(ui->videoSourceBox->currentIndex() == qsc::VIDEO_SOURCE_CAMERA);
            outLog(tr("camera refresh failed"));
            pushAdb->deleteLater();
        }
    });
    pushAdb->push(serial, getServerPath(), Config::getInstance().getServerPath());
}

void Dialog::refreshApps()
{
    const QString serial = ui->serialBox->currentText().trimmed();
    if (serial.isEmpty()) {
        outLog(tr("no device"));
        return;
    }
    if (qsc::IDeviceManage::getInstance().getDevice(serial)) {
        outLog(tr("stop server first"));
        return;
    }

    m_refreshAppsBtn->setEnabled(false);
    m_refreshAppsBtn->setText("...");

    auto restoreRefreshButton = [this]() {
        m_refreshAppsBtn->setText(tr("refresh"));
        m_refreshAppsBtn->setEnabled(ui->videoSourceBox->currentIndex() == qsc::VIDEO_SOURCE_DISPLAY);
    };

    auto *pushAdb = new qsc::AdbProcess(this);
    connect(pushAdb, &qsc::AdbProcess::adbProcessResult, this,
            [this, pushAdb, serial, restoreRefreshButton](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            pushAdb->deleteLater();

            auto *listAdb = new qsc::AdbProcess(this);
            connect(listAdb, &qsc::AdbProcess::adbProcessResult, this,
                    [this, listAdb, restoreRefreshButton](qsc::AdbProcess::ADB_EXEC_RESULT listResult) {
                if (listResult == qsc::AdbProcess::AER_SUCCESS_START) {
                    return;
                }
                restoreRefreshButton();

                if (listResult != qsc::AdbProcess::AER_SUCCESS_EXEC) {
                    outLog(tr("app refresh failed"));
                    listAdb->deleteLater();
                    return;
                }

                const QString selected = m_startAppBox->currentData().toString().isEmpty()
                        ? m_startAppBox->currentText().trimmed()
                        : m_startAppBox->currentData().toString();
                const QString output = listAdb->getStdOut() + '\n' + listAdb->getErrorOut();
                const QRegularExpression pattern(
                        R"(^\s*[\*\-]\s+(.+?)\s+([A-Za-z0-9_]+(?:\.[A-Za-z0-9_]+)+)\s*$)",
                        QRegularExpression::MultilineOption);
                QRegularExpressionMatchIterator matches = pattern.globalMatch(output);

                m_startAppBox->clear();
                m_startAppBox->addItem(QString(), QString());
                int appCount = 0;
                while (matches.hasNext()) {
                    const QRegularExpressionMatch match = matches.next();
                    const QString name = match.captured(1).trimmed();
                    const QString packageName = match.captured(2);
                    m_startAppBox->addItem(QString("%1 (%2)").arg(name, packageName), packageName);
                    ++appCount;
                }

                const int selectedIndex = m_startAppBox->findData(selected);
                if (selectedIndex >= 0) {
                    m_startAppBox->setCurrentIndex(selectedIndex);
                } else {
                    m_startAppBox->setEditText(selected);
                }
                outLog(appCount ? tr("apps refreshed") : tr("no launchable app"));
                listAdb->deleteLater();
            });

            QStringList args;
            args << "shell";
            args << QString("CLASSPATH=%1").arg(Config::getInstance().getServerPath());
            args << "app_process" << "/" << "com.genymobile.scrcpy.Server" << "4.1";
            args << "list_apps=true" << "log_level=info";
            listAdb->execute(serial, args);
        } else if (result == qsc::AdbProcess::AER_ERROR_EXEC
                   || result == qsc::AdbProcess::AER_ERROR_START
                   || result == qsc::AdbProcess::AER_ERROR_MISSING_BINARY) {
            restoreRefreshButton();
            outLog(tr("app refresh failed"));
            pushAdb->deleteLater();
        }
    });
    pushAdb->push(serial, getServerPath(), Config::getInstance().getServerPath());
}

void Dialog::on_stopServerBtn_clicked()
{
    if (qsc::IDeviceManage::getInstance().disconnectDevice(ui->serialBox->currentText().trimmed())) {
        outLog("stop server");
    }
}

void Dialog::on_wirelessConnectBtn_clicked()
{
    if (checkAdbRun()) {
        return;
    }
    QString addr = ui->deviceIpEdt->currentText().trimmed();
    if (addr.isEmpty()) {
        outLog("error: device ip is null", false);
        return;
    }

    if (!ui->devicePortEdt->currentText().isEmpty()) {
        addr += ":";
        addr += ui->devicePortEdt->currentText().trimmed();
    } else if (!ui->devicePortEdt->lineEdit()->placeholderText().isEmpty()) {
        addr += ":";
        addr += ui->devicePortEdt->lineEdit()->placeholderText().trimmed();
    } else {
        outLog("error: device port is null", false);
        return;
    }

    // 保存IP历史记录 - 只保存IP部分,不包含端口
    QString ip = addr.split(":").first();
    if (!ip.isEmpty()) {
        saveIpHistory(ip);
    }
    
    // 保存端口历史记录
    QString port = addr.split(":").last();
    if (!port.isEmpty() && port != ip) {
        savePortHistory(port);
    }

    outLog("wireless connect...", false);
    QStringList adbArgs;
    adbArgs << "connect";
    adbArgs << addr;
    m_adb.execute("", adbArgs);
}

void Dialog::on_startAdbdBtn_clicked()
{
    if (checkAdbRun()) {
        return;
    }
    outLog("start devices adbd...", false);
    // adb tcpip 5555
    QStringList adbArgs;
    adbArgs << "tcpip";
    adbArgs << "5555";
    m_adb.execute(ui->serialBox->currentText().trimmed(), adbArgs);
}

void Dialog::outLog(const QString &log, bool newLine)
{
    // avoid sub thread update ui
    QString backLog = log;
    QTimer::singleShot(0, this, [this, backLog, newLine]() {
        ui->outEdit->append(backLog);
        if (newLine) {
            ui->outEdit->append("<br/>");
        }
    });
}

bool Dialog::filterLog(const QString &log)
{
    if (log.contains("app_proces")) {
        return true;
    }
    if (log.contains("Unable to set geometry")) {
        return true;
    }
    return false;
}

bool Dialog::checkAdbRun()
{
    if (m_adb.isRuning()) {
        outLog("wait for the end of the current command to run");
    }
    return m_adb.isRuning();
}

void Dialog::on_getIPBtn_clicked()
{
    if (checkAdbRun()) {
        return;
    }

    outLog("get ip...", false);
    // adb -s P7C0218510000537 shell ifconfig wlan0
    // or
    // adb -s P7C0218510000537 shell ip -f inet addr show wlan0
    QStringList adbArgs;
#if 0
    adbArgs << "shell";
    adbArgs << "ip";
    adbArgs << "-f";
    adbArgs << "inet";
    adbArgs << "addr";
    adbArgs << "show";
    adbArgs << "wlan0";
#else
    adbArgs << "shell";
    adbArgs << "ifconfig";
    adbArgs << "wlan0";
#endif
    m_adb.execute(ui->serialBox->currentText().trimmed(), adbArgs);
}

void Dialog::getIPbyIp()
{
    if (checkAdbRun()) {
        return;
    }

    QStringList adbArgs;
    adbArgs << "shell";
    adbArgs << "ip -o a";

    m_adb.execute(ui->serialBox->currentText().trimmed(), adbArgs);
}

void Dialog::onDeviceConnected(bool success, const QString &serial, const QString &deviceName, const QSize &size)
{
    Q_UNUSED(deviceName);
    if (!success) {
        return;
    }
    auto videoForm = new VideoForm(ui->framelessCheck->isChecked(), Config::getInstance().getSkin(), ui->showToolbar->isChecked(), ui->decodeModeBox->currentIndex());
    videoForm->setSerial(serial);

    qsc::IDeviceManage::getInstance().getDevice(serial)->setUserData(static_cast<void*>(videoForm));
    qsc::IDeviceManage::getInstance().getDevice(serial)->registerDeviceObserver(videoForm);


    videoForm->showFPS(ui->fpsCheck->isChecked());

    if (ui->alwaysTopCheck->isChecked()) {
        videoForm->staysOnTop();
    }

#ifndef Q_OS_WIN32
    // must be show before updateShowSize
    videoForm->show();
#endif
    QString name = Config::getInstance().getNickName(serial);
    if (name.isEmpty()) {
        name = Config::getInstance().getTitle();
    }
    videoForm->setWindowTitle(name + "-" + serial);
    videoForm->updateShowSize(size);

    bool deviceVer = size.height() > size.width();
    QRect rc = Config::getInstance().getRect(serial);
    bool rcVer = rc.height() > rc.width();
    // same width/height rate
    if (rc.isValid() && (deviceVer == rcVer)) {
        // mark: resize is for fix setGeometry magneticwidget bug
        videoForm->resize(rc.size());
        videoForm->setGeometry(rc);
    }

#ifdef Q_OS_WIN32
    // windows是show太早可以看到resize的过程
    QTimer::singleShot(200, videoForm, [videoForm](){videoForm->show();});
#endif

    GroupController::instance().addDevice(serial);
}

void Dialog::onDeviceDisconnected(QString serial)
{
    GroupController::instance().removeDevice(serial);
    auto device = qsc::IDeviceManage::getInstance().getDevice(serial);
    if (!device) {
        return;
    }
    auto data = device->getUserData();
    if (data) {
        VideoForm* vf = static_cast<VideoForm*>(data);
        qsc::IDeviceManage::getInstance().getDevice(serial)->deRegisterDeviceObserver(vf);
        vf->close();
        vf->deleteLater();
    }
}

void Dialog::on_wirelessDisConnectBtn_clicked()
{
    if (checkAdbRun()) {
        return;
    }
    QString addr = ui->deviceIpEdt->currentText().trimmed();
    outLog("wireless disconnect...", false);
    QStringList adbArgs;
    adbArgs << "disconnect";
    adbArgs << addr;
    m_adb.execute("", adbArgs);
}

void Dialog::on_selectRecordPathBtn_clicked()
{
    QFileDialog::Options options = QFileDialog::DontResolveSymlinks | QFileDialog::ShowDirsOnly;
    QString directory = QFileDialog::getExistingDirectory(this, tr("select path"), "", options);
    ui->recordPathEdt->setText(directory);
}

void Dialog::on_recordPathEdt_textChanged(const QString &arg1)
{
    ui->recordPathEdt->setToolTip(arg1.trimmed());
    ui->notDisplayCheck->setCheckable(!arg1.trimmed().isEmpty());
}

void Dialog::on_adbCommandBtn_clicked()
{
    execAdbCmd();
}

void Dialog::on_stopAdbBtn_clicked()
{
    m_adb.kill();
}

void Dialog::on_clearOut_clicked()
{
    ui->outEdit->clear();
}

void Dialog::on_stopAllServerBtn_clicked()
{
    qsc::IDeviceManage::getInstance().disconnectAllDevice();
}

void Dialog::on_refreshGameScriptBtn_clicked()
{
    ui->gameBox->clear();
    initializeKeyMapDirectory();
    const QDir userDir(getKeyMapPath());
    const QDir defaultDir(getDefaultKeyMapPath());
    if (!userDir.exists() && !defaultDir.exists()) {
        outLog("keymap directory not find", true);
        return;
    }
    QSet<QString> fileNames;
    const QList<QDir> directories {userDir, defaultDir};
    for (const QDir &dir : directories) {
        const QFileInfoList list = dir.entryInfoList(QStringList() << "*.json", QDir::Files | QDir::NoSymLinks);
        for (const QFileInfo &fileInfo : list) {
            if (!fileNames.contains(fileInfo.fileName())) {
                fileNames.insert(fileInfo.fileName());
                ui->gameBox->addItem(fileInfo.fileName());
            }
        }
    }
}

void Dialog::on_applyScriptBtn_clicked()
{
    auto curSerial = ui->serialBox->currentText().trimmed();
    auto device = qsc::IDeviceManage::getInstance().getDevice(curSerial);
    if (!device) {
        return;
    }

    device->updateScript(getGameScript(ui->gameBox->currentText()));
}

void Dialog::on_recordScreenCheck_clicked(bool checked)
{
    if (!checked) {
        return;
    }

    QString fileDir(ui->recordPathEdt->text().trimmed());
    if (fileDir.isEmpty()) {
        qWarning() << "please select record save path!!!";
        ui->recordScreenCheck->setChecked(false);
    }
}

void Dialog::on_usbConnectBtn_clicked()
{
    on_stopAllServerBtn_clicked();
    delayMs(200);
    on_updateDevice_clicked();
    delayMs(200);

    int firstUsbDevice = findDeviceFromeSerialBox(false);
    if (-1 == firstUsbDevice) {
        qWarning() << "No use device is found!";
        return;
    }
    ui->serialBox->setCurrentIndex(firstUsbDevice);

    on_startServerBtn_clicked();
}

int Dialog::findDeviceFromeSerialBox(bool wifi)
{
    QString regStr = "\\b(?:(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)\\.){3}(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)\\:([0-9]|[1-9]\\d|[1-9]\\d{2}|[1-9]\\d{3}|[1-5]\\d{4}|6[0-4]\\d{3}|65[0-4]\\d{2}|655[0-2]\\d|6553[0-5])\\b";
#if (QT_VERSION < QT_VERSION_CHECK(6, 0, 0))
    QRegExp regIP(regStr);
#else
    QRegularExpression regIP(regStr);
#endif
    for (int i = 0; i < ui->serialBox->count(); ++i) {
#if (QT_VERSION < QT_VERSION_CHECK(6, 0, 0))
        bool isWifi = regIP.exactMatch(ui->serialBox->itemText(i));
#else
        bool isWifi = regIP.match(ui->serialBox->itemText(i)).hasMatch();
#endif
        bool found = wifi ? isWifi : !isWifi;
        if (found) {
            return i;
        }
    }

    return -1;
}

void Dialog::on_wifiConnectBtn_clicked()
{
    on_stopAllServerBtn_clicked();
    delayMs(200);

    on_updateDevice_clicked();
    delayMs(200);

    int firstUsbDevice = findDeviceFromeSerialBox(false);
    if (-1 == firstUsbDevice) {
        qWarning() << "No use device is found!";
        return;
    }
    ui->serialBox->setCurrentIndex(firstUsbDevice);

    on_getIPBtn_clicked();
    delayMs(200);

    on_startAdbdBtn_clicked();
    delayMs(1000);

    on_wirelessConnectBtn_clicked();
    delayMs(2000);

    on_updateDevice_clicked();
    delayMs(200);

    int firstWifiDevice = findDeviceFromeSerialBox(true);
    if (-1 == firstWifiDevice) {
        qWarning() << "No wifi device is found!";
        return;
    }
    ui->serialBox->setCurrentIndex(firstWifiDevice);

    on_startServerBtn_clicked();
}

void Dialog::on_connectedPhoneList_itemDoubleClicked(QListWidgetItem *item)
{
    Q_UNUSED(item);
    ui->serialBox->setCurrentIndex(ui->connectedPhoneList->currentRow());
    on_startServerBtn_clicked();
}

void Dialog::on_updateNameBtn_clicked()
{
    if (ui->serialBox->count() != 0) {
        const QString serial = ui->serialBox->currentText().trimmed();
        const QString name = ui->userNameEdt->text().trimmed();
        Config::getInstance().setNickName(serial, name.isEmpty() ? QStringLiteral("Phone") : name);

        // 设备列表没变时自动刷新会跳过重建（避免打断输入），改名后需要原地更新显示
        const QString display = Config::getInstance().getNickName(serial) + "-" + serial;
        for (int i = 0; i < ui->connectedPhoneList->count(); ++i) {
            QListWidgetItem *item = ui->connectedPhoneList->item(i);
            if (item->text().endsWith("-" + serial)) {
                item->setText(display);
                break;
            }
        }
        for (int i = 0; i < m_wirelessDeviceList->count(); ++i) {
            QListWidgetItem *item = m_wirelessDeviceList->item(i);
            if (item->text().split(' ').first() == serial) {
                const bool offline = item->text().endsWith(" (offline)");
                item->setText(wirelessDisplayText(serial, offline));
                break;
            }
        }

        on_updateDevice_clicked();

        qDebug() << "Update OK!";
    } else {
        qWarning() << "No device is connected!";
    }
}

// ---- 设备管理页 ----
void Dialog::on_refreshWirelessDevices_clicked()
{
    outLog(tr("enumerate wireless devices..."), false);
    DeviceManager::instance().clearPortTable();
    DeviceManager::instance().enumerateWirelessDevices();
}

void Dialog::on_addDeviceBtn_clicked()
{
    QString ip = m_addDeviceIpEdit->text().trimmed();
    if (ip.isEmpty()) {
        m_addDeviceStatusLabel->setText(tr("Please enter device IP"));
        m_addDeviceStatusLabel->setStyleSheet(QStringLiteral("color: orange; font-size: 11px;"));
        return;
    }

    m_addDeviceIp = ip;
    m_addDeviceNickname = m_addDeviceNameEdit->text().trimmed();
    m_addDeviceBtn->setEnabled(false);
    setAddDeviceStatus(tr("Checking current connections..."), QStringLiteral("gray"));
    addDeviceStep_checkConnected(ip);
}

void Dialog::addDeviceStep_checkConnected(const QString &ip)
{
    // 设备其实已经连上（device 态）或正等确认（unauthorized 态）时直接给结论，
    // 不再重复 mDNS/扫描去"不停连"
    auto *adb = new qsc::AdbProcess(this);
    connect(adb, &qsc::AdbProcess::adbProcessResult, this,
            [this, adb, ip](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        if (result == qsc::AdbProcess::AER_SUCCESS_START) {
            return; // START is the process-started signal, not the command result
        }
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            const QString out = adb->getStdOut();
            adb->deleteLater();
            const QString escaped = QRegularExpression::escape(ip);
            // unauthorized = 授权框还挂在设备屏幕上
            QRegularExpression unauthorizedReg(
                QString("(%1):(\\d+)\\s+unauthorized").arg(escaped), QRegularExpression::CaseInsensitiveOption);
            QRegularExpressionMatch match = unauthorizedReg.match(out);
            if (match.hasMatch()) {
                const QString addr = QString("%1:%2").arg(ip, match.captured(2));
                setAddDeviceStatus(tr("Waiting for authorization on %1, please confirm on the device").arg(addr),
                                   QStringLiteral("orange"));
                m_addDeviceBtn->setEnabled(true);
                return;
            }
            QRegularExpression connectedReg(
                QString("(%1):(\\d+)\\s+device\\b").arg(escaped), QRegularExpression::CaseInsensitiveOption);
            match = connectedReg.match(out);
            if (match.hasMatch()) {
                const QString addr = QString("%1:%2").arg(ip, match.captured(2));
                applyAddDeviceNickname(addr);
                addWirelessDeviceToList(addr);
                m_fixSelectedDevicePortBtn->setEnabled(true);
                m_batchInstallBtn->setEnabled(true);
                setAddDeviceStatus(tr("Already connected: %1").arg(addr), QStringLiteral("green"));
                outLog(QString("device already connected: %1").arg(addr), false);
                m_addDeviceIpEdit->clear();
                m_addDeviceBtn->setEnabled(true);
                return;
            }
        } else {
            adb->deleteLater();
        }
        // 没有已连接的该 IP 设备，走正常发现流程
        outLog(QString("add device %1: trying mDNS...").arg(ip), false);
        addDeviceStep0_mdnsDiscover(ip);
    });

    QStringList args;
    args << "devices";
    adb->execute("", args);
}

// ---- 单播 mDNS 查询 QThread ----
// 直接向设备 5353 端口发 DNS 查询包，不依赖本机 mDNS 守护进程
// （浏览器占着 UDP 5353 时 adb mdns 失效，但单播查询照样能拿到端口）
namespace {
// 构造 _adb-tls-connect._tcp.local 的 PTR 查询包（QCLASS 0x8001 = QU 单播位 + IN）
QByteArray buildMdnsQuery()
{
    static const QByteArray nameLabels[] = {
        "_adb-tls-connect", "_tcp", "local"
    };
    QByteArray pkt;
    pkt.append('\x00').append('\x00'); // transaction ID = 0
    pkt.append('\x00').append('\x00'); // flags
    pkt.append('\x00').append('\x01'); // QDCOUNT = 1
    pkt.append('\x00').append('\x00'); // ANCOUNT
    pkt.append('\x00').append('\x00'); // NSCOUNT
    pkt.append('\x00').append('\x00'); // ARCOUNT
    for (const QByteArray &label : nameLabels) {
        pkt.append(static_cast<char>(label.size()));
        pkt.append(label);
    }
    pkt.append('\x00');             // 根标签结束
    pkt.append('\x00').append('\x0C'); // QTYPE = 12 (PTR)
    pkt.append('\x80').append('\x01'); // QCLASS = 0x8001 (QU + IN)
    return pkt;
}

// 跳过 DNS 域名（含压缩指针 0xC0 开头）
int skipDnsName(const QByteArray &data, int off)
{
    while (off < data.size()) {
        const char len = data.at(off);
        if (len == 0) {
            return off + 1;
        }
        if ((static_cast<quint8>(len) & 0xC0) == 0xC0) {
            return off + 2; // 压缩指针：2 字节
        }
        off += 1 + static_cast<quint8>(len);
    }
    return off;
}

// 从 mDNS 应答里解析 SRV 记录（TYPE=33）中的端口
quint16 parseMdnsSrvPort(const QByteArray &data)
{
    if (data.size() < 12) {
        return 0;
    }
    const quint16 anCount = (static_cast<quint8>(data.at(6)) << 8) | static_cast<quint8>(data.at(7));
    const quint16 nsCount = (static_cast<quint8>(data.at(8)) << 8) | static_cast<quint8>(data.at(9));
    const quint16 arCount = (static_cast<quint8>(data.at(10)) << 8) | static_cast<quint8>(data.at(11));

    // mDNS 应答的 QDCOUNT 通常为 0（应答不回显问题段），必须按包头实际值跳过
    const quint16 qdCount = (static_cast<quint8>(data.at(4)) << 8) | static_cast<quint8>(data.at(5));
    int off = 12;
    for (int i = 0; i < qdCount && off + 1 < data.size(); ++i) {
        off = skipDnsName(data, off);
        off += 4; // QTYPE + QCLASS
    }

    const int totalRecords = anCount + nsCount + arCount;
    for (int i = 0; i < totalRecords && off < data.size(); ++i) {
        off = skipDnsName(data, off);          // 名称
        if (off + 10 > data.size()) break;
        const quint16 type = (static_cast<quint8>(data.at(off)) << 8) | static_cast<quint8>(data.at(off + 1));
        const quint16 rdLen = (static_cast<quint8>(data.at(off + 8)) << 8) | static_cast<quint8>(data.at(off + 9));
        const int rdStart = off + 10;
        off = rdStart + rdLen;
        if (type == 33 && rdLen >= 6) { // SRV: prio(2) weight(2) port(2) target
            return (static_cast<quint8>(data.at(rdStart + 4)) << 8) | static_cast<quint8>(data.at(rdStart + 5));
        }
    }
    return 0;
}
} // namespace

class MdnsQueryWorker : public QThread
{
    Q_OBJECT
public:
    explicit MdnsQueryWorker(const QString &ip, QObject *parent = nullptr)
        : QThread(parent), m_ip(ip) {}

    quint16 foundPort() const { return m_port; }

protected:
    void run() override
    {
        qInfo() << "[adddev] worker run enter" << m_ip;
        QUdpSocket socket;
        const QByteArray query = buildMdnsQuery();
        if (!socket.writeDatagram(query, QHostAddress(m_ip), 5353)) {
            qInfo() << "[adddev] worker writeDatagram FAILED";
            return;
        }
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 1500) {
            if (socket.hasPendingDatagrams()) {
                QByteArray datagram;
                datagram.resize(socket.pendingDatagramSize());
                QHostAddress sender;
                quint16 senderPort = 0;
                socket.readDatagram(datagram.data(), datagram.size(), &sender, &senderPort);
                const quint16 port = parseMdnsSrvPort(datagram);
                qInfo() << "[adddev] worker got datagram" << datagram.size() << "parsed port" << port;
                if (port != 0) {
                    m_port = port;
                    qInfo() << "[adddev] worker FOUND port" << port << "elapsed" << timer.elapsed() << "ms";
                    return;
                }
            } else {
                socket.waitForReadyRead(200);
            }
        }
        qInfo() << "[adddev] worker TIMEOUT, elapsed" << timer.elapsed() << "ms";
    }

private:
    QString m_ip;
    quint16 m_port = 0;
};

// ---- 端口扫描器（主线程事件驱动）----
// 一波 QTcpSocket 靠 Qt 事件循环同时推进，不逐个阻塞等待；
// 对「丢 SYN 不回 RST」的设备（实测约 2.8s 才报失败），每个连接按
// 年龄 600ms 就放弃，不等系统级超时。LAN 内开放端口 SYN-ACK 毫秒级返回，
// 600ms 判死绰绰有余。
class PortScanner : public QObject
{
    Q_OBJECT
public:
    PortScanner(const QString &ip, int fromPort, int toPort, QObject *parent = nullptr)
        : QObject(parent), m_ip(ip), m_from(fromPort), m_to(toPort) {}

    quint16 foundPort() const { return m_foundPort; }

    void start()
    {
        if (!m_timer) {
            m_timer = new QTimer(this);
            connect(m_timer, &QTimer::timeout, this, &PortScanner::onTick);
        }
        m_timer->start(50);
        qInfo() << "[adddev] scan start" << m_from << "-" << m_to;
        launchNextWave();
    }

signals:
    void scanProgress(int tried, int total);
    void finished();

private slots:
    void onTick()
    {
        if (m_foundPort != 0) {
            finishScan();
            return;
        }
        // 清理本波中已失败（RST 拒绝）或超龄（丢包型设备）的连接
        const bool waveExpired = m_waveAge.elapsed() > kGiveUpMs;
        for (int i = m_sockets.size() - 1; i >= 0; --i) {
            QTcpSocket *s = m_sockets[i];
            const bool failed = s->state() == QAbstractSocket::UnconnectedState
                && s->error() != QAbstractSocket::UnknownSocketError;
            if (failed || waveExpired) {
                s->deleteLater();
                m_sockets.remove(i);
            }
        }
        if (!m_sockets.isEmpty()) {
            return; // 本波还在推进，等下一个 tick
        }
        emit scanProgress(m_waveEnd - m_from + 1, m_to - m_from + 1);
        if (m_waveEnd >= m_to) {
            finishScan(); // 整个范围扫完仍无开放端口
            return;
        }
        launchNextWave();
    }

private:
    void launchNextWave()
    {
        const int batchEnd = qMin(m_nextPort + kBatchSize - 1, m_to);
        m_waveAge.start();
        for (int port = m_nextPort; port <= batchEnd; ++port) {
            auto *s = new QTcpSocket(this);
            s->setProperty("port", port);
            connect(s, &QTcpSocket::connected, this, [this, s]() {
                m_foundPort = s->property("port").toInt();
            });
            s->connectToHost(QHostAddress(m_ip), static_cast<quint16>(port));
            m_sockets.append(s);
        }
        m_waveEnd = batchEnd;
        m_nextPort = batchEnd + 1;
        qInfo() << "[adddev] scan wave" << m_from << "->" << m_waveEnd;
    }

    void finishScan()
    {
        m_timer->stop();
        for (auto *s : m_sockets) s->deleteLater();
        m_sockets.clear();
        emit finished();
    }

    static constexpr int kBatchSize = 1024;
    static constexpr int kGiveUpMs = 600;
    QString m_ip;
    int m_from, m_to;
    int m_nextPort = 0;
    int m_waveEnd = 0;
    quint16 m_foundPort = 0;
    QTimer *m_timer = nullptr;
    QElapsedTimer m_waveAge;
    QVector<QTcpSocket *> m_sockets;
};
void Dialog::addDeviceStep0_mdnsDiscover(const QString &ip)
{
    qInfo() << "[adddev] step0 enter" << ip;
    // adb mdns services 列出局域网内 _adb-tls-connect._tcp 服务
    auto *adb = new qsc::AdbProcess(this);
    connect(adb, &qsc::AdbProcess::adbProcessResult, this,
            [this, adb, ip](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        if (result == qsc::AdbProcess::AER_SUCCESS_START) {
            return; // adbProcessResult fires for both START and EXEC; only EXEC is the command result
        }
        qInfo() << "[adddev] step0 adb result" << result << "out len" << adb->getStdOut().size();
        adb->deleteLater();
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            const QString out = adb->getStdOut();
            // 输出格式：adb-XXXX  _adb-tls-connect._tcp  192.168.5.42:37123
            // 按行匹配目标 IP
            const QStringList lines = out.split('\n');
            for (const QString &line : lines) {
                if (line.contains(ip, Qt::CaseInsensitive)) {
                    // 提取 ip:port
                    QRegularExpression reg(QString("(%1):(\\d+)").arg(QRegularExpression::escape(ip)));
                    QRegularExpressionMatch match = reg.match(line);
                    if (match.hasMatch()) {
                        quint16 port = match.captured(2).toUShort();
                        setAddDeviceStatus(tr("mDNS found port %1, connecting...").arg(port), QStringLiteral("gray"));
                        addDeviceStep3_connectFoundPort(ip, port);
                        return;
                    }
                }
            }
        }
        // adb mDNS 没找到，试单播 mDNS 查询（不依赖 adb 的 mDNS 守护进程）
        setAddDeviceStatus(tr("adb mDNS empty, trying unicast mDNS..."), QStringLiteral("gray"));
        addDeviceStep0b_unicastMdns(ip);
    });

    QStringList args;
    args << "mdns" << "services";
    adb->execute("", args);
}

void Dialog::addDeviceStep0b_unicastMdns(const QString &ip)
{
    qInfo() << "[adddev] step0b enter";
    // 直接向设备 5353 端口发 DNS 查询，~0.6s 出端口
    auto *worker = new MdnsQueryWorker(ip, this);
    connect(worker, &QThread::finished, this, [this, worker, ip]() {
        qInfo() << "[adddev] step0b finished, port" << worker->foundPort();
        const quint16 port = worker->foundPort();
        worker->deleteLater();
        if (port != 0) {
            setAddDeviceStatus(tr("mDNS found port %1, connecting...").arg(port), QStringLiteral("gray"));
            addDeviceStep3_connectFoundPort(ip, port);
            return;
        }
        // 单播 mDNS 也没响应，试 5555
        setAddDeviceStatus(tr("mDNS not found, trying port 5555..."), QStringLiteral("gray"));
        addDeviceStep1_tryConnect5555(ip);
    });
    worker->start();
}

void Dialog::addDeviceStep1_tryConnect5555(const QString &ip)
{
    qInfo() << "[adddev] step1 enter";
    auto *adb = new qsc::AdbProcess(this);
    connect(adb, &qsc::AdbProcess::adbProcessResult, this,
            [this, adb, ip](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        if (result == qsc::AdbProcess::AER_SUCCESS_START) {
            return; // START is the process-started signal, not the command result
        }
        qInfo() << "[adddev] step1 adb result" << result << "out:" << adb->getStdOut().trimmed();
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            const QString out = adb->getStdOut();
            if (out.contains("connected to", Qt::CaseInsensitive)
                    || out.contains("already connected", Qt::CaseInsensitive)) {
                adb->deleteLater();
                applyAddDeviceNickname(ip + ":5555");
                addWirelessDeviceToList(ip + ":5555");
                m_fixSelectedDevicePortBtn->setEnabled(true);
                m_batchInstallBtn->setEnabled(true);
                setAddDeviceStatus(tr("Connected: %1:5555").arg(ip), QStringLiteral("green"));
                outLog(QString("device added: %1:5555").arg(ip), false);
                m_addDeviceIpEdit->clear();
                m_addDeviceBtn->setEnabled(true);
                return;
            }
        }
        adb->deleteLater();
        // 5555 不通，扫描高位端口
        setAddDeviceStatus(tr("Port 5555 not open, scanning 30000-65535..."), QStringLiteral("gray"));
        addDeviceStep2_scanPort(ip);
    });

    QStringList args;
    args << "connect" << (ip + ":5555");
    adb->execute("", args);
    startConnectConfirmWatch(adb, ip + ":5555");
}


void Dialog::addDeviceStep2_scanPort(const QString &ip, int resumeFrom)
{
    const int fromPort = resumeFrom > 0 ? resumeFrom : 30000;
    setAddDeviceStatus(tr("Scanning ports on %1...").arg(ip), QStringLiteral("gray"));
    outLog(QString("add device %1: scanning %2-65535...").arg(ip).arg(fromPort), false);

    auto *scanner = new PortScanner(ip, fromPort, 65535, this);
    connect(scanner, &PortScanner::scanProgress, this,
            [this](int tried, int total) {
                if (tried > 0 && tried % 2000 == 0) {
                    setAddDeviceStatus(tr("Scanning... %1/%2").arg(tried).arg(total), QStringLiteral("gray"));
                }
            });
    connect(scanner, &PortScanner::finished, this, [this, scanner, ip, fromPort]() {
        quint16 port = scanner->foundPort();
        scanner->deleteLater();
        if (port == 0) {
            setAddDeviceStatus(tr("No open port found on %1").arg(ip), QStringLiteral("red"));
            outLog(QString("no open port found on %1").arg(ip), false);
            m_addDeviceBtn->setEnabled(true);
            return;
        }
        outLog(QString("scan found open port %1").arg(port), false);
        addDeviceStep3_connectFoundPort(ip, port);
    });
    scanner->start();
}

void Dialog::addDeviceStep3_connectFoundPort(const QString &ip, quint16 port)
{
    auto *adb = new qsc::AdbProcess(this);
    connect(adb, &qsc::AdbProcess::adbProcessResult, this,
            [this, adb, ip, port](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        if (result == qsc::AdbProcess::AER_SUCCESS_START) {
            return; // START is the process-started signal, not the command result
        }
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            const QString out = adb->getStdOut();
            if (out.contains("connected to", Qt::CaseInsensitive)
                    || out.contains("already connected", Qt::CaseInsensitive)) {
                adb->deleteLater();
                // 连接成功，尝试改回 5555
                const QString serial = QString("%1:%2").arg(ip).arg(port);
                setAddDeviceStatus(tr("Connected on %1, fixing to 5555...").arg(serial), QStringLiteral("gray"));
                addDeviceStep4_fixPort5555(ip, port);
                return;
            }
            // TCP 通但 adb connect 失败（offline）：adb disconnect 后从下一端口继续扫
            outLog(QString("adb connect to %1:%2 failed, trying next port...").arg(ip).arg(port), false);
            adb->deleteLater();
            auto *disconnectAdb = new qsc::AdbProcess(this);
            connect(disconnectAdb, &qsc::AdbProcess::adbProcessResult, this,
                    [this, ip, port](qsc::AdbProcess::ADB_EXEC_RESULT) {
                addDeviceStep2_scanPort(ip, port + 1);
            });
            QStringList discArgs;
            discArgs << "disconnect" << QString("%1:%2").arg(ip).arg(port);
            disconnectAdb->execute("", discArgs);
            return;
        }
        // 失败原因：adb 有时把详情发 stdout 而不是 stderr
        QString err = adb->getErrorOut().trimmed();
        if (err.isEmpty()) {
            err = adb->getStdOut().trimmed();
        }
        adb->deleteLater();
        setAddDeviceStatus(tr("Connect to port %1 failed: %2").arg(port).arg(
            err.isEmpty() ? QStringLiteral("unknown") : err), QStringLiteral("red"));
        outLog(QString("connect to %1:%2 failed").arg(ip).arg(port), false);
        m_addDeviceBtn->setEnabled(true);
    });

    QStringList args;
    args << "connect" << QString("%1:%2").arg(ip).arg(port);
    adb->execute("", args);
    // 首次连接设备会弹授权框等用户点确认，adb connect 进程挂着就切"等待确认"提示
    startConnectConfirmWatch(adb, QString("%1:%2").arg(ip).arg(port));
}

void Dialog::addDeviceStep4_fixPort5555(const QString &ip, quint16 foundPort)
{
    QString serial = QString("%1:%2").arg(ip).arg(foundPort);
    auto *adb = new qsc::AdbProcess(this);
    connect(adb, &qsc::AdbProcess::adbProcessResult, this,
            [this, adb, ip, foundPort, serial](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        if (result == qsc::AdbProcess::AER_SUCCESS_START) {
            return; // START is the process-started signal, not the command result
        }
        adb->deleteLater();
        if (result != qsc::AdbProcess::AER_SUCCESS_EXEC) {
            // tcpip 5555 失败，但已连上 foundPort，照样加入列表
            applyAddDeviceNickname(serial);
            addWirelessDeviceToList(serial);
            m_fixSelectedDevicePortBtn->setEnabled(true);
            m_batchInstallBtn->setEnabled(true);
            setAddDeviceStatus(tr("Connected: %1 (could not fix to 5555)").arg(serial), QStringLiteral("orange"));
            outLog(QString("device added: %1 (tcpip 5555 failed)").arg(serial), false);
            m_addDeviceIpEdit->clear();
            m_addDeviceBtn->setEnabled(true);
            return;
        }

        // tcpip 5555 成功：断开旧端口，连 5555
        setAddDeviceStatus(tr("Port fixed, connecting to 5555..."), QStringLiteral("gray"));
        auto *adb2 = new qsc::AdbProcess(this);
        connect(adb2, &qsc::AdbProcess::adbProcessResult, this,
                [this, adb2, ip, foundPort, serial](qsc::AdbProcess::ADB_EXEC_RESULT r2) {
            if (r2 == qsc::AdbProcess::AER_SUCCESS_START) {
                return; // START is the process-started signal, not the command result
            }
            adb2->deleteLater();
            // 无论 disconnect 成败都继续连 5555
            auto *adb3 = new qsc::AdbProcess(this);
            connect(adb3, &qsc::AdbProcess::adbProcessResult, this,
                    [this, adb3, ip, foundPort, serial](qsc::AdbProcess::ADB_EXEC_RESULT r3) {
                if (r3 == qsc::AdbProcess::AER_SUCCESS_START) {
                    return; // START is the process-started signal, not the command result
                }
                adb3->deleteLater();
                if (r3 == qsc::AdbProcess::AER_SUCCESS_EXEC) {
                    const QString out = adb3->getStdOut();
                    if (out.contains("connected to", Qt::CaseInsensitive)
                            || out.contains("already connected", Qt::CaseInsensitive)) {
                        finishAddDevice(ip, foundPort, ip + ":5555", true);
                        return;
                    }
                }
                // 连 5555 失败，用原端口
                finishAddDevice(ip, foundPort, serial, false);
            });
            QStringList args3;
            args3 << "connect" << (ip + ":5555");
            adb3->execute("", args3);
            // 5555 是旧式 tcpip 模式，首次连接弹的是 RSA USB 调试授权框，同样要等用户确认
            startConnectConfirmWatch(adb3, ip + ":5555");
        });
        QStringList args2;
        args2 << "disconnect" << serial;
        adb2->execute("", args2);
    });

    QStringList args;
    args << "tcpip" << "5555";
    adb->execute(serial, args);
}

void Dialog::finishAddDevice(const QString &, quint16 foundPort, const QString &finalAddr, bool fixedTo5555)
{
    if (fixedTo5555) {
        // 同一物理设备固定到 5555 后，清掉列表里同 IP 的其它临时端口条目
        const QString prefix = finalAddr.section(':', 0, 0) + ":";
        for (int i = m_wirelessDeviceList->count() - 1; i >= 0; --i) {
            const QString existing = m_wirelessDeviceList->item(i)->text().split(' ').first();
            if (existing != finalAddr && existing.startsWith(prefix)) {
                delete m_wirelessDeviceList->takeItem(i);
            }
        }
    }
    applyAddDeviceNickname(finalAddr);
    addWirelessDeviceToList(finalAddr);
    m_fixSelectedDevicePortBtn->setEnabled(true);
    m_batchInstallBtn->setEnabled(true);
    if (fixedTo5555) {
        setAddDeviceStatus(tr("Connected: %1 (was %2)").arg(finalAddr).arg(foundPort), QStringLiteral("green"));
        outLog(QString("device added: %1 (fixed from port %2)").arg(finalAddr).arg(foundPort), false);
    } else {
        setAddDeviceStatus(tr("Connected: %1 (could not fix to 5555)").arg(finalAddr), QStringLiteral("orange"));
        outLog(QString("device added: %1 (5555 connect failed)").arg(finalAddr), false);
    }
    m_addDeviceIpEdit->clear();
    m_addDeviceBtn->setEnabled(true);
}

void Dialog::setAddDeviceStatus(const QString &msg, const QString &color)
{
    m_addDeviceStatusLabel->setText(msg);
    m_addDeviceStatusLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 11px;").arg(color));
}

void Dialog::startConnectConfirmWatch(qsc::AdbProcess *adb, const QString &addr)
{
    // 计时器挂在 adb 进程上：进程销毁时计时器一起销毁，不会误报已结束的连接
    auto *timer = new QTimer(adb);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [this, addr]() {
        // adb connect 迟迟不返回 = 设备正弹授权框等用户点确认，不算失败
        setAddDeviceStatus(tr("Waiting for authorization on %1, please confirm on the device").arg(addr),
                           QStringLiteral("orange"));
    });
    timer->start(5000);
}

void Dialog::addWirelessDeviceToList(const QString &addr, bool offline)
{
    const QString serial = addr.split(' ').first();
    for (int i = 0; i < m_wirelessDeviceList->count(); ++i) {
        QListWidgetItem *item = m_wirelessDeviceList->item(i);
        if (item->text().split(' ').first() == serial) {
            if (!offline) {
                // 已在列表（可能是置灰离线项）→ 恢复为在线显示
                item->setText(wirelessDisplayText(serial));
                item->setData(Qt::ForegroundRole, QVariant());
            }
            return;
        }
    }
    if (offline) {
        // 记忆里处理过但当前不在线：置灰 + (offline) 标注，可选中修端口重连
        QListWidgetItem *item = new QListWidgetItem(wirelessDisplayText(serial, true));
        item->setForeground(QColor(128, 128, 128));
        m_wirelessDeviceList->addItem(item);
        return;
    }
    m_wirelessDeviceList->addItem(wirelessDisplayText(serial));
    Config::getInstance().rememberWirelessDevice(serial);
}

QString Dialog::wirelessDisplayText(const QString &serial, bool offline)
{
    QString display = serial;
    // 有自定义昵称就带上显示（默认名 "Phone" 不显示）
    const QString nick = Config::getInstance().getNickName(serial);
    if (!nick.isEmpty() && nick != QStringLiteral("Phone")) {
        display += QString(" (%1)").arg(nick);
    }
    if (offline) {
        display += " (offline)";
    }
    return display;
}

void Dialog::applyAddDeviceNickname(const QString &serial)
{
    if (!m_addDeviceNickname.isEmpty()) {
        Config::getInstance().setNickName(serial, m_addDeviceNickname);
        outLog(QString("nickname %1 -> %2").arg(serial).arg(m_addDeviceNickname), false);
    }
    m_addDeviceNickname.clear();
    if (m_addDeviceNameEdit) {
        m_addDeviceNameEdit->clear();
    }
}

void Dialog::on_fixSelectedDevicePort_clicked()
{
    const QList<QListWidgetItem *> items = m_wirelessDeviceList->selectedItems();
    if (items.isEmpty()) {
        qWarning() << "No wireless device selected!";
        return;
    }
    // 列表项文本可能带 " (port N)" 后缀，取空格前的 serial 部分
    // 多选时全部入队，逐台修正（PortFixer 一次只处理一台）
    m_pendingFixSerials.clear();
    for (QListWidgetItem *item : items) {
        m_pendingFixSerials << item->text().split(' ').first();
    }
    m_fixSelectedDevicePortBtn->setEnabled(false);
    outLog(QString("fix port of %1 device(s)...").arg(m_pendingFixSerials.size()), false);
    fixNextDevicePort();
}

void Dialog::fixNextDevicePort()
{
    if (m_pendingFixSerials.isEmpty()) {
        return;
    }
    const QString serial = m_pendingFixSerials.takeFirst();
    outLog(QString("fix port of %1...").arg(serial), false);
    m_portFixer->fixPort(serial);
}

void Dialog::on_selectApkFile_clicked()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("Select APK file"), QString(),
                                                      tr("APK files (*.apk)"));
    if (path.isEmpty()) {
        return;
    }
    m_apkFileEdit->setText(path);
    m_batchInstallBtn->setEnabled(!m_wirelessDeviceList->selectedItems().isEmpty());
}

void Dialog::on_batchInstallApk_clicked()
{
    if (m_apkFileEdit->text().trimmed().isEmpty()) {
        qWarning() << "No APK file selected!";
        return;
    }
    QStringList serials;
    const QList<QListWidgetItem *> items = m_wirelessDeviceList->selectedItems();
    if (items.isEmpty()) {
        qWarning() << "No device selected!";
        return;
    }
    for (QListWidgetItem *item : items) {
        serials << item->text().split(' ').first();
    }

    m_batchInstallBtn->setEnabled(false);
    m_installProgress->setRange(0, serials.size());
    m_installProgress->setValue(0);
    m_installStatusLabel->setText(tr("installing..."));
    outLog(QString("batch install %1 to %2 devices...").arg(m_apkFileEdit->text()).arg(serials.size()),
           false);
    if (!m_batchInstaller->start(m_apkFileEdit->text().trimmed(), serials,
                                 [this](int done, int total) {
                                     if (total > 0) {
                                         m_installProgress->setValue(done);
                                     }
                                 })) {
        // 已在跑或参数无效：恢复按钮并给出反馈，避免静默无操作
        m_batchInstallBtn->setEnabled(true);
        m_installStatusLabel->setText(tr("batch install already running"));
        outLog(tr("batch install already running"), false);
        return;
    }
}

void Dialog::on_useSingleModeCheck_clicked()
{
    if (ui->useSingleModeCheck->isChecked()) {
        ui->rightWidget->hide();
    } else {
        ui->rightWidget->show();
    }

    adjustSize();
}

void Dialog::on_serialBox_currentIndexChanged(const QString &arg1)
{
    // 列表重建（clear→归零→恢复原选中）会连发多次该信号，serial 没变时
    // 不重载昵称，避免自动刷新把用户正在输入的设备名覆盖掉
    if (arg1 == m_lastNickLoadedSerial) {
        return;
    }
    m_lastNickLoadedSerial = arg1;
    ui->userNameEdt->setText(Config::getInstance().getNickName(arg1));
}

quint32 Dialog::getBitRate()
{
    return ui->bitRateEdit->text().trimmed().toUInt() *
            (ui->bitRateBox->currentText() == QString("Mbps") ? 1000000 : 1000);
}

const QString &Dialog::getServerPath()
{
    static QString serverPath;
    if (serverPath.isEmpty()) {
        serverPath = QString::fromLocal8Bit(qgetenv("QTSCRCPY_SERVER_PATH"));
        QFileInfo fileInfo(serverPath);
        if (serverPath.isEmpty() || !fileInfo.isFile()) {
            serverPath = QCoreApplication::applicationDirPath() + "/scrcpy-server";
        }
    }
    return serverPath;
}

void Dialog::on_startAudioBtn_clicked()
{
    if (ui->serialBox->count() == 0) {
        qWarning() << "No device is connected!";
        return;
    }

    m_audioOutput.start(ui->serialBox->currentText(), 28200);
}

void Dialog::on_stopAudioBtn_clicked()
{
    m_audioOutput.stop();
}

void Dialog::on_installSndcpyBtn_clicked()
{
    if (ui->serialBox->count() == 0) {
        qWarning() << "No device is connected!";
        return;
    }
    m_audioOutput.installonly(ui->serialBox->currentText(), 28200);
}

void Dialog::on_autoUpdatecheckBox_toggled(bool checked)
{
    if (checked) {
        m_autoUpdatetimer.start(5000);
    } else {
        m_autoUpdatetimer.stop();
    }
}

void Dialog::loadIpHistory()
{
    QStringList ipList = Config::getInstance().getIpHistory();
    ui->deviceIpEdt->clear();
    ui->deviceIpEdt->addItems(ipList);

    if (ui->deviceIpEdt->lineEdit()) {
        ui->deviceIpEdt->lineEdit()->setFrame(false);
        ui->deviceIpEdt->lineEdit()->setTextMargins(0, 0, 0, 0);
        ui->deviceIpEdt->lineEdit()->setMaxLength(128);
        ui->deviceIpEdt->lineEdit()->setPlaceholderText("192.168.0.1");
    }
}

void Dialog::saveIpHistory(const QString &ip)
{
    if (ip.isEmpty()) {
        return;
    }
    
    Config::getInstance().saveIpHistory(ip);
    
    // 更新ComboBox
    loadIpHistory();
    ui->deviceIpEdt->setCurrentText(ip);
}

void Dialog::showIpEditMenu(const QPoint &pos)
{
    QMenu *menu = ui->deviceIpEdt->lineEdit()->createStandardContextMenu();
    menu->addSeparator();
    
    QAction *clearHistoryAction = new QAction(tr("Clear History"), menu);
    connect(clearHistoryAction, &QAction::triggered, this, [this]() {
        Config::getInstance().clearIpHistory();
        loadIpHistory();
    });
    
    menu->addAction(clearHistoryAction);
    menu->exec(ui->deviceIpEdt->lineEdit()->mapToGlobal(pos));
    delete menu;
}

void Dialog::loadPortHistory()
{
    QStringList portList = Config::getInstance().getPortHistory();
    ui->devicePortEdt->clear();
    ui->devicePortEdt->addItems(portList);

    if (ui->devicePortEdt->lineEdit()) {
        ui->devicePortEdt->lineEdit()->setFrame(false);
        ui->devicePortEdt->lineEdit()->setTextMargins(0, 0, 0, 0);
        ui->devicePortEdt->lineEdit()->setMaxLength(6);
        ui->devicePortEdt->lineEdit()->setPlaceholderText("5555");
    }
}

void Dialog::savePortHistory(const QString &port)
{
    if (port.isEmpty()) {
        return;
    }
    
    Config::getInstance().savePortHistory(port);
    
    // 更新ComboBox
    loadPortHistory();
    ui->devicePortEdt->setCurrentText(port);
}

void Dialog::showPortEditMenu(const QPoint &pos)
{
    QMenu *menu = ui->devicePortEdt->lineEdit()->createStandardContextMenu();
    menu->addSeparator();
    
    QAction *clearHistoryAction = new QAction(tr("Clear History"), menu);
    connect(clearHistoryAction, &QAction::triggered, this, [this]() {
        Config::getInstance().clearPortHistory();
        loadPortHistory();
    });
    
    menu->addAction(clearHistoryAction);
    menu->exec(ui->devicePortEdt->lineEdit()->mapToGlobal(pos));
    delete menu;
}


void Dialog::on_codecModeBox_currentIndexChanged(int index)
{
    // Block signals while updating bitrate to avoid recursive calls
    ui->bitRateEdit->blockSignals(true);
    ui->bitRateBox->blockSignals(true);

    const EncoderPreset *preset = nullptr;
    if (index > 0) {
        preset = &EncoderPresetRegistry::all().at(index - 1);
    }

    if (index == 0) {
        // Default: restore previous settings
        if (m_prevBitRate == 0) {
            ui->bitRateEdit->setText("2");
            ui->bitRateBox->setCurrentText("Mbps");
        } else if (m_prevBitRate % 1000000 == 0) {
            ui->bitRateEdit->setText(QString::number(m_prevBitRate / 1000000));
            ui->bitRateBox->setCurrentText("Mbps");
        } else {
            ui->bitRateEdit->setText(QString::number(m_prevBitRate / 1000));
            ui->bitRateBox->setCurrentText("Kbps");
        }
        // Restore previous max size
        ui->maxSizeBox->setCurrentIndex(m_prevMaxSizeIndex);
    } else {
        // Preset mode: save current settings for Default-mode restoration
        m_prevBitRate = getBitRate();
        m_prevMaxSizeIndex = ui->maxSizeBox->currentIndex();

        // Sync bitrate & maxSize to match the saved encoder tier
        UserBootConfig config = Config::getInstance().getUserBootConfig();
        int level = config.presetLevel;
        quint32 bitrate = preset->levelBitRate(level);
        if (bitrate > 0) {
            if (bitrate % 1000000 == 0) {
                ui->bitRateEdit->setText(QString::number(bitrate / 1000000));
                ui->bitRateBox->setCurrentText("Mbps");
            } else {
                ui->bitRateEdit->setText(QString::number(bitrate / 1000));
                ui->bitRateBox->setCurrentText("Kbps");
            }
        }
        int maxSizeIdx = preset->levelMaxSizeIndex(level);
        if (maxSizeIdx >= 0) {
            ui->maxSizeBox->setCurrentIndex(maxSizeIdx);
        }
    }

    // Show the encoder settings button only for presets with adjustable tiers
    ui->presetConfigBtn->setVisible(preset && preset->levelCount() >= 2);

    ui->bitRateEdit->blockSignals(false);
    ui->bitRateBox->blockSignals(false);
}

void Dialog::on_presetConfigBtn_clicked()
{
    const int codecModeIndex = ui->codecModeBox->currentIndex();
    if (codecModeIndex <= 0) {
        return;
    }
    const EncoderPreset &preset = EncoderPresetRegistry::all().at(codecModeIndex - 1);

    // (Re)create the dialog when the selected preset changes.
    if (!m_presetDialog || m_presetDialog->presetId() != preset.id) {
        m_presetDialog = new PresetConfigDialog(preset, this);
        // Only restore the saved tier on first creation — subsequent opens
        // preserve the user's last selection in the dialog.
        UserBootConfig bootConfig = Config::getInstance().getUserBootConfig();
        m_presetDialog->setLevel(bootConfig.presetLevel);

        // Sync bitrate & maxSize UI in real-time as the user switches tiers.
        connect(m_presetDialog.data(), &PresetConfigDialog::levelChanged,
                this, &Dialog::syncPresetLevelToUi);
    }

    m_presetDialog->exec();

    // Sync after dialog closes — covers the case where the initial tier was
    // restored via setLevel() above and no levelChanged signal fired.
    syncPresetLevelToUi();
}

void Dialog::syncPresetLevelToUi()
{
    const int codecModeIndex = ui->codecModeBox->currentIndex();
    if (codecModeIndex <= 0 || !m_presetDialog) {
        return;
    }
    const EncoderPreset &preset = EncoderPresetRegistry::all().at(codecModeIndex - 1);
    int level = m_presetDialog->selectedLevel();

    // Update bitrate
    quint32 bitrate = preset.levelBitRate(level);
    if (bitrate > 0) {
        ui->bitRateEdit->blockSignals(true);
        ui->bitRateBox->blockSignals(true);
        if (bitrate % 1000000 == 0) {
            ui->bitRateEdit->setText(QString::number(bitrate / 1000000));
            ui->bitRateBox->setCurrentText("Mbps");
        } else {
            ui->bitRateEdit->setText(QString::number(bitrate / 1000));
            ui->bitRateBox->setCurrentText("Kbps");
        }
        ui->bitRateEdit->blockSignals(false);
        ui->bitRateBox->blockSignals(false);
    }

    // Update max size (only when the tier prescribes one)
    int maxSizeIdx = preset.levelMaxSizeIndex(level);
    if (maxSizeIdx >= 0) {
        ui->maxSizeBox->setCurrentIndex(maxSizeIdx);
    }
}
#include "dialog.moc"
