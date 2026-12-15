#include "ui/mainwindow.h"

#include "diagnostics/diagnosticexporter.h"
#include "ui/developeraccess.h"
#include "ui/displayformat.h"
#include "ui/noisereductionpage.h"
#include "media/audioframedecoder.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStyleOptionSlider>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <limits>

namespace MicArray {
namespace {

QString elapsedText(qint64 milliseconds)
{
    const qint64 seconds = std::max<qint64>(0, milliseconds) / 1000;
    return QStringLiteral("%1:%2:%3")
        .arg(seconds / 3600, 2, 10, QLatin1Char('0'))
        .arg(seconds / 60 % 60, 2, 10, QLatin1Char('0'))
        .arg(seconds % 60, 2, 10, QLatin1Char('0'));
}

QLabel *fileLabel(QWidget *parent)
{
    auto *label = new QLabel(parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    label->hide();
    return label;
}

void setFileMessage(QLabel *label, const QString &text, const QString &path = {})
{
    label->setText(text);
    label->setToolTip(path);
    label->setVisible(!text.isEmpty());
}

const QString sessionFilter = QStringLiteral("MicArray 音视频录制 (*.mav)");

QString hostForConnection(QString text)
{
    text = text.trimmed();
    if (text.startsWith('[') && text.endsWith(']')) {
        text = text.sliced(1, text.size() - 2);
    }
    return text;
}

bool isDeviceHostValid(const QString &text)
{
    const QString host = hostForConnection(text);
    if (QHostAddress().setAddress(host)) {
        return true;
    }
    // Accept DNS names (including IDNs), but reject URLs, host:port and mistyped IPv4.
    const QByteArray ascii = QUrl::toAce(host);
    if (ascii.isEmpty() || ascii.size() > 254) {
        return false;
    }
    const auto labels = (ascii.endsWith('.') ? ascii.chopped(1) : ascii).split('.');
    bool numeric = true;
    for (const auto &label : labels) {
        if (label.isEmpty() || label.size() > 63 || label.startsWith('-') || label.endsWith('-')) {
            return false;
        }
        for (char c : label) {
            const bool digit = c >= '0' && c <= '9';
            if (!digit && !(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && c != '-') {
                return false;
            }
            numeric &= digit;
        }
    }
    return !numeric;
}

QString playbackTimeText(qint64 ms, qint64 duration)
{
    const QString time = elapsedText(ms);
    if (duration >= 3600000) {
        return time;
    }
    return duration < 10000 ? time.mid(3) + QStringLiteral(".%1").arg(ms % 1000, 3, 10, QLatin1Char('0'))
                            : time.mid(3);
}

class PlaybackSlider final : public QSlider
{
public:
    explicit PlaybackSlider(QWidget *parent) : QSlider(Qt::Horizontal, parent) {}

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton) {
            QSlider::mousePressEvent(event);
            return;
        }
        QStyleOptionSlider option;
        initStyleOption(&option);
        const QRect handle = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
        const int x = qRound(event->position().x());
        m_offset = handle.contains(event->position().toPoint()) ? x - handle.left() : handle.width() / 2;
        setFocus(Qt::MouseFocusReason);
        setSliderDown(true);
        moveTo(x);
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (isSliderDown()) {
            moveTo(qRound(event->position().x()));
        } else {
            QSlider::mouseMoveEvent(event);
        }
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && isSliderDown()) {
            moveTo(qRound(event->position().x()));
            setSliderDown(false);
            event->accept();
        } else {
            QSlider::mouseReleaseEvent(event);
        }
    }

private:
    void moveTo(int x)
    {
        QStyleOptionSlider option;
        initStyleOption(&option);
        const QRect groove = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderGroove, this);
        const QRect handle = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
        setSliderPosition(QStyle::sliderValueFromPosition(minimum(), maximum(), x - groove.left() - m_offset,
                                                          groove.width() - handle.width(), option.upsideDown));
    }

    int m_offset = 0;
};

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    if (QApplication::style()->name().compare(QStringLiteral("fusion"), Qt::CaseInsensitive) != 0) {
        QApplication::setStyle(QStringLiteral("Fusion"));
    }
    QFont uiFont = QApplication::font();
    uiFont.setFamilies({QStringLiteral("Microsoft YaHei UI"), QStringLiteral("Segoe UI"),
                        QStringLiteral("Noto Sans CJK SC"), QStringLiteral("sans-serif")});
    if (uiFont.pointSizeF() > 0 && uiFont.pointSizeF() < 10.5) {
        uiFont.setPointSizeF(10.5);
    }
    QApplication::setFont(uiFont);
    // The window already exists when the application font changes. Let new children inherit it immediately.
    setFont(uiFont);
    setWindowTitle(QStringLiteral("MicArray · 声学工作台"));
    resize(QSize(1280, 760).boundedTo(screen()->availableGeometry().size() - QSize(24, 64)));
    auto *central = new QWidget(this);
    setCentralWidget(central);
    auto *layout = new QVBoxLayout(central);
    layout->setContentsMargins(16, 12, 16, 16);
    layout->setSpacing(12);
    auto *toolbar = new QHBoxLayout;
    auto *title = new QLabel(QStringLiteral("MicArray  声学工作台"), central);
    QFont titleFont = title->font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 3);
    title->setFont(titleFont);
    toolbar->addWidget(title);
    toolbar->addStretch();
    m_transport = new QWidget(central);
    auto *transportLayout = new QHBoxLayout(m_transport);
    transportLayout->setContentsMargins(0, 0, 0, 0);
    m_play = new QPushButton(m_transport);
    m_play->setObjectName(QStringLiteral("playButton"));
    transportLayout->addWidget(m_play);
    m_timeline = new PlaybackSlider(m_transport);
    m_timeline->setObjectName(QStringLiteral("sessionTimeline"));
    m_timeline->setAccessibleName(QStringLiteral("录制文件播放位置"));
    m_timeline->setMinimumWidth(80);
    transportLayout->addWidget(m_timeline, 1);
    m_playTime = new QLabel(m_transport);
    m_playTime->setAccessibleName(QStringLiteral("播放位置与录制时长"));
    transportLayout->addWidget(m_playTime);
    toolbar->addWidget(m_transport, 2);
    m_recordIndicator = new QPushButton(central);
    m_recordIndicator->setObjectName(QStringLiteral("stopRecordingButton"));
    m_recordIndicator->setToolTip(QStringLiteral("停止录制并保存文件"));
    m_recordIndicator->hide();
    toolbar->addWidget(m_recordIndicator);
    m_savedNotice = new QLabel(QStringLiteral("录制已保存"), central);
    m_savedNotice->hide();
    toolbar->addWidget(m_savedNotice);

    m_access = new DeveloperAccess(this);
    auto *options = new QToolButton(central);
    options->setObjectName(QStringLiteral("workspaceMenu"));
    options->setText(QStringLiteral("设置"));
    options->setMinimumSize(68, 30);
    options->setPopupMode(QToolButton::InstantPopup);
    auto *menu = new QMenu(options);
    m_darkMode = menu->addAction(QStringLiteral("深色外观"));
    m_darkMode->setObjectName(QStringLiteral("darkModeAction"));
    m_darkMode->setCheckable(true);
    auto *resetLayout = menu->addAction(QStringLiteral("恢复默认布局"));
    resetLayout->setObjectName(QStringLiteral("resetWorkspaceLayout"));
    menu->addSeparator();
    menu->addAction(m_access->action());
    auto *sliderDefaults = menu->addAction(tr("滑动条默认值…"));
    sliderDefaults->setObjectName(QStringLiteral("sliderDefaultsAction"));
    sliderDefaults->setVisible(m_access->isUnlocked());
    connect(m_access, &DeveloperAccess::unlockedChanged, sliderDefaults, &QAction::setVisible);
    connect(sliderDefaults, &QAction::triggered, this, &MainWindow::editSliderDefaults);
    auto *arrayRange = menu->addAction(tr("阵元色标范围…"));
    arrayRange->setObjectName(QStringLiteral("arrayLevelRangeAction"));
    arrayRange->setVisible(m_access->isUnlocked());
    connect(m_access, &DeveloperAccess::unlockedChanged, arrayRange, &QAction::setVisible);
    connect(arrayRange, &QAction::triggered, this, &MainWindow::editArrayLevelRange);
    menu->addAction(m_access->changePasswordAction());
    options->setMenu(menu);
    toolbar->addWidget(options);
    layout->addLayout(toolbar);

    m_workspace = new NoiseReductionPage(&m_settings, central);
    connect(resetLayout, &QAction::triggered, m_workspace, &NoiseReductionPage::resetPanelLayout);
    layout->addWidget(m_workspace, 1);
    buildConnectionPanel();
    buildSourcePanel();
    buildDiagnostics();
    connectSignals();
    applyTheme(uiThemeFromName(m_settings.appearance().theme));
    updateConnection(m_client.state());
    updateTransport();
    QWidget::setTabOrder(m_host, m_port);
    QWidget::setTabOrder(m_port, m_autoReconnect);
    QWidget::setTabOrder(m_autoReconnect, m_connect);
    auto *monitorEnabled = m_workspace->findChild<QCheckBox *>(QStringLiteral("monitorEnabledCheck"));
    auto *monitorSource = m_workspace->findChild<QComboBox *>(QStringLiteral("monitorSourceCombo"));
    QWidget::setTabOrder(m_connect, monitorEnabled);
    QWidget::setTabOrder(monitorEnabled, monitorSource);
    m_connect->setFocus(Qt::OtherFocusReason);
    m_logger.info(QStringLiteral("app"), QStringLiteral("声学工作台已启动"));
}

MainWindow::~MainWindow()
{
    disconnect(&m_client, nullptr, this, nullptr);
    m_player.close();
    flushRecording();
    // The processing workers use the settings store owned by this window.
    delete m_workspace;
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    flushRecording();
    QMainWindow::closeEvent(event);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Wheel && (watched == m_host || watched == m_port || watched == m_source)) {
        event->ignore();
        return true;
    }
    if (watched == m_port && event->type() == QEvent::KeyPress
        && m_port->hasAcceptableInput() && m_connect->isEnabled()) {
        const int key = static_cast<QKeyEvent *>(event)->key();
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            m_port->interpretText();
            m_connect->click();
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::buildConnectionPanel()
{
    auto *slot = m_workspace->connectionSlot();
    auto *panel = new QFrame(slot);
    panel->setProperty("panel", true);
    panel->setAccessibleName(tr("设备连接"));
    slot->layout()->addWidget(panel);
    auto *layout = new QVBoxLayout(panel);
    layout->setContentsMargins(14, 9, 14, 9);
    layout->setAlignment(Qt::AlignTop);
    layout->setSpacing(6);
    const ConnectionSettings saved = m_settings.connection();
    m_host = new QComboBox(panel);
    m_host->setObjectName(QStringLiteral("deviceHost"));
    m_host->setEditable(true);
    m_host->installEventFilter(this);
    m_host->setInsertPolicy(QComboBox::NoInsert);
    m_host->addItems({QStringLiteral("192.168.2.10"), QStringLiteral("192.168.5.1")});
    m_host->setCurrentText(saved.host);
    m_port = new QSpinBox(panel);
    m_port->setObjectName(QStringLiteral("devicePort"));
    m_port->installEventFilter(this);
    m_port->setRange(1, 65535);
    m_port->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_port->setValue(saved.port);
    auto *address = new QGridLayout;
    address->setVerticalSpacing(3);
    auto *hostLabel = new QLabel(QStringLiteral("设备地址"), panel);
    auto *portLabel = new QLabel(QStringLiteral("端口"), panel);
    hostLabel->setBuddy(m_host);
    portLabel->setBuddy(m_port);
    auto *hostHeader = new QHBoxLayout;
    hostHeader->setSpacing(10);
    hostHeader->addWidget(hostLabel);
    m_connectionState = new QLabel(panel);
    m_connectionState->setObjectName(QStringLiteral("connectionState"));
    m_connectionState->setForegroundRole(QPalette::Dark);
    hostHeader->addWidget(m_connectionState);
    hostHeader->addStretch();
    address->addLayout(hostHeader, 0, 0);
    address->addWidget(portLabel, 0, 1);
    address->addWidget(m_host, 1, 0);
    address->addWidget(m_port, 1, 1);
    address->setColumnStretch(0, 1);
    layout->addLayout(address);

    auto *commands = new QHBoxLayout;
    m_autoReconnect = new QCheckBox(QStringLiteral("自动重连"), panel);
    m_autoReconnect->setObjectName(QStringLiteral("autoReconnect"));
    m_autoReconnect->setChecked(saved.autoReconnect);
    commands->addWidget(m_autoReconnect);
    commands->addStretch();
    m_connect = new QPushButton(panel);
    m_connect->setObjectName(QStringLiteral("connectButton"));
    m_connect->setProperty("primaryAction", true);
    commands->addWidget(m_connect);
    layout->addLayout(commands);
    m_connectionFeedback = fileLabel(panel);
    m_connectionFeedback->setObjectName(QStringLiteral("connectionFeedback"));
    layout->addWidget(m_connectionFeedback);
}

void MainWindow::buildSourcePanel()
{
    auto *page = m_workspace->sourcePage();
    auto *layout = qobject_cast<QVBoxLayout *>(page->layout());
    m_source = new QComboBox(page);
    m_source->setObjectName(QStringLiteral("sourceCombo"));
    m_source->installEventFilter(this);
    m_source->setAccessibleName(QStringLiteral("音视频来源"));
    m_source->addItems({QStringLiteral("实时设备"), QStringLiteral("离线录制文件")});
    layout->addWidget(m_source);
    m_liveActions = new QWidget(page);
    m_liveActions->setAccessibleName(tr("同步录制"));
    layout->addWidget(m_liveActions);
    auto *recordLayout = new QVBoxLayout(m_liveActions);
    recordLayout->setContentsMargins(0, 12, 0, 0);
    auto *format = new QLabel(QStringLiteral("48 通道原始音频  ·  48 kHz  ·  视频"), m_liveActions);
    format->setWordWrap(true);
    recordLayout->addWidget(format);
    m_recordReference = new QCheckBox(tr("同时录制参考麦克风 B3"), m_liveActions);
    m_recordReference->setObjectName(QStringLiteral("recordReferenceTrack"));
    m_recordReference->setToolTip(tr("在降噪处理页启用 B3 并选择参考麦克风。录制完成后可在回放中单独开关。"));
    recordLayout->addWidget(m_recordReference);
    m_record = new QPushButton(QStringLiteral("开始录制…"), m_liveActions);
    m_record->setObjectName(QStringLiteral("recordButton"));
    recordLayout->addWidget(m_record);
    m_recordMessage = fileLabel(m_liveActions);
    recordLayout->addWidget(m_recordMessage);
    m_reviewRecording = new QPushButton(QStringLiteral("分析上次录制"), m_liveActions);
    m_reviewRecording->setObjectName(QStringLiteral("reviewRecording"));
    recordLayout->addWidget(m_reviewRecording);
    m_offlineActions = new QWidget(page);
    layout->addWidget(m_offlineActions);
    m_offlineActions->hide();
    layout->addStretch();
    auto *fileLayout = new QVBoxLayout(m_offlineActions);
    fileLayout->setContentsMargins(0, 12, 0, 0);
    m_open = new QPushButton(m_offlineActions);
    m_open->setObjectName(QStringLiteral("openSessionButton"));
    fileLayout->addWidget(m_open);
    m_offlineFile = fileLabel(m_offlineActions);
    fileLayout->addWidget(m_offlineFile);
    m_playReference = fileLabel(m_offlineActions);
    m_playReference->setObjectName(QStringLiteral("fileReferenceInfo"));
    fileLayout->addWidget(m_playReference);
    m_playError = fileLabel(m_offlineActions);
    m_playError->setObjectName(QStringLiteral("playbackFeedback"));
    fileLayout->addWidget(m_playError);
    connect(m_open, &QPushButton::clicked, this, [this] {
        const QString initial = m_playPath.isEmpty() ? m_lastRecording : m_playPath;
        const bool wasPlaying = m_player.isPlaying();
        if (wasPlaying) {
            togglePlayback();
        }
        auto *dialog = new QFileDialog(this, QStringLiteral("打开录制文件"), initial, sessionFilter);
        dialog->setFileMode(QFileDialog::ExistingFile);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &QFileDialog::finished, this, [this, dialog, wasPlaying](int result) {
            if (result == QDialog::Accepted && offline() && !dialog->selectedFiles().isEmpty()) {
                openSession(dialog->selectedFiles().first(), wasPlaying);
                return;
            }
            if (wasPlaying && offline() && m_player.isPaused()) {
                togglePlayback();
            }
        });
        dialog->open();
    });
}

void MainWindow::editSliderDefaults()
{
    auto *dialog = new QDialog(this);
    dialog->setObjectName(QStringLiteral("sliderDefaultsDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("滑动条默认值"));
    auto *layout = new QFormLayout(dialog);
    const SliderDefaults saved = m_settings.sliderDefaults();
    auto *gain = new QDoubleSpinBox(dialog);
    gain->setObjectName(QStringLiteral("defaultMonitorGain"));
    gain->setDecimals(2);
    gain->setRange(-60.0, 48.0);
    gain->setSingleStep(0.5);
    gain->setSuffix(tr(" dB"));
    gain->setValue(saved.monitorGainDb);
    gain->setToolTip(tr("仅用于阵元和波束监听。降噪输出的增益单独保存，复位为 0 dB。"));
    layout->addRow(tr("阵元与波束监听增益"), gain);
    auto *referenceGain = new QDoubleSpinBox(dialog);
    referenceGain->setObjectName(QStringLiteral("defaultExternalReferenceGain"));
    referenceGain->setDecimals(2);
    referenceGain->setRange(ExternalReferenceMinimumGainDb, ExternalReferenceMaximumGainDb);
    referenceGain->setSingleStep(0.5);
    referenceGain->setSuffix(tr(" dB"));
    referenceGain->setValue(saved.externalReferenceGainDb);
    layout->addRow(tr("外置参考增益"), referenceGain);

    auto *grid = new QHBoxLayout;
    auto *columns = new QSpinBox(dialog);
    auto *rows = new QSpinBox(dialog);
    columns->setObjectName(QStringLiteral("defaultGridColumns"));
    rows->setObjectName(QStringLiteral("defaultGridRows"));
    columns->setAccessibleName(tr("定位网格列数"));
    rows->setAccessibleName(tr("定位网格行数"));
    columns->setRange(LiveLocalizationSettings::MinimumGridSize.width(), LiveLocalizationSettings::MaximumGridSize.width());
    rows->setRange(LiveLocalizationSettings::MinimumGridSize.height(), LiveLocalizationSettings::MaximumGridSize.height());
    columns->setValue(saved.localizationGrid.width());
    rows->setValue(saved.localizationGrid.height());
    grid->addWidget(columns, 1);
    grid->addWidget(new QLabel(QStringLiteral("×"), dialog));
    grid->addWidget(rows, 1);
    layout->addRow(tr("定位网格"), grid);

    auto *outline = new QSpinBox(dialog);
    outline->setObjectName(QStringLiteral("defaultBeamOutline"));
    outline->setRange(BeamOutlineMinimumPercent, BeamOutlineMaximumPercent);
    outline->setSuffix(QStringLiteral("%"));
    outline->setSingleStep(5);
    outline->setValue(saved.beamOutlineScalePercent);
    layout->addRow(tr("虚线范围"), outline);
    auto *buttons = new QDialogButtonBox(dialog);
    auto *save = buttons->addButton(tr("保存"), QDialogButtonBox::AcceptRole);
    save->setDefault(true);
    save->setProperty("primaryAction", true);
    buttons->addButton(tr("取消"), QDialogButtonBox::RejectRole);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::accepted, this, [this, gain, referenceGain, columns, rows, outline] {
        const SliderDefaults defaults{gain->value(), {columns->value(), rows->value()}, outline->value(), referenceGain->value()};
        m_settings.saveSliderDefaults(defaults);
        m_workspace->setSliderDefaults(defaults);
    });
    dialog->open();
}

void MainWindow::editArrayLevelRange()
{
    const ArrayLevelRange saved = m_settings.arrayLevelRange();
    auto *dialog = new QDialog(this);
    dialog->setObjectName(QStringLiteral("arrayLevelRangeDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("阵元色标范围"));
    auto *layout = new QFormLayout(dialog);
    auto *low = new QSpinBox(dialog);
    auto *high = new QSpinBox(dialog);
    low->setObjectName(QStringLiteral("arrayMinimumDbfs"));
    high->setObjectName(QStringLiteral("arrayMaximumDbfs"));
    low->setSuffix(QStringLiteral(" dBFS"));
    high->setSuffix(QStringLiteral(" dBFS"));
    low->setRange(ArrayLevelRange::FloorDbfs, saved.maximumDbfs - 1);
    high->setRange(saved.minimumDbfs + 1, ArrayLevelRange::CeilingDbfs);
    low->setValue(saved.minimumDbfs);
    high->setValue(saved.maximumDbfs);
    low->setKeyboardTracking(false);
    high->setKeyboardTracking(false);
    layout->addRow(tr("下限"), low);
    layout->addRow(tr("上限"), high);
    const auto preview = [this, low, high] {
        high->setMinimum(low->value() + 1);
        low->setMaximum(high->value() - 1);
        m_workspace->setArrayLevelRange({low->value(), high->value()});
    };
    connect(low, &QSpinBox::valueChanged, dialog, preview);
    connect(high, &QSpinBox::valueChanged, dialog, preview);
    auto *buttons = new QDialogButtonBox(dialog);
    auto *save = buttons->addButton(tr("保存"), QDialogButtonBox::AcceptRole);
    save->setProperty("primaryAction", true);
    save->setDefault(true);
    buttons->addButton(tr("取消"), QDialogButtonBox::RejectRole);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::accepted, this, [this, low, high] {
        m_settings.saveArrayLevelRange({low->value(), high->value()});
    });
    connect(dialog, &QDialog::rejected, this, [this, saved] { m_workspace->setArrayLevelRange(saved); });
    dialog->open();
}

void MainWindow::buildDiagnostics()
{
    auto *tabs = m_workspace->functionTabs();
    m_diagnostics = new QWidget(tabs);
    m_diagnostics->setObjectName(QStringLiteral("developerDiagnostics"));
    auto *layout = new QVBoxLayout(m_diagnostics);
    m_metrics = new QLabel(m_diagnostics);
    m_metrics->setWordWrap(true);
    layout->addWidget(m_metrics);
    m_logView = new QPlainTextEdit(m_diagnostics);
    m_logView->setReadOnly(true);
    m_logView->setMaximumBlockCount(200);
    m_logView->setAccessibleName(QStringLiteral("会话日志"));
    layout->addWidget(m_logView, 1);
    m_export = new QPushButton(QStringLiteral("导出诊断包…"), m_diagnostics);
    m_export->setObjectName(QStringLiteral("exportDiagnosticsButton"));
    layout->addWidget(m_export);
    m_diagnostics->hide();
    connect(m_export, &QPushButton::clicked, this, [this] {
        auto *dialog = new QFileDialog(this, QStringLiteral("导出诊断包"));
        dialog->setFileMode(QFileDialog::Directory);
        dialog->setOption(QFileDialog::ShowDirsOnly);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &QFileDialog::fileSelected, this, &MainWindow::exportDiagnostics);
        dialog->open();
    });
    connect(m_access, &DeveloperAccess::unlockedChanged, this, [this, tabs](bool unlocked) {
        m_workspace->setDeveloperMode(unlocked);
        if (unlocked) {
            tabs->addTab(m_diagnostics, QStringLiteral("诊断"));
            refreshIndicators();
        } else {
            tabs->removeTab(tabs->indexOf(m_diagnostics));
            m_diagnostics->hide();
        }
    });
}

void MainWindow::connectSignals()
{
    m_player.setAudioReadyCheck([this] { return m_workspace->canAcceptAudioFrame(); });
    connect(m_workspace, &NoiseReductionPage::warningRaised, this, [this](const QString &message) {
        m_logger.warning(QStringLiteral("audio"), message);
    });
    connect(m_darkMode, &QAction::triggered, this, [this](bool dark) {
        applyTheme(dark ? UiTheme::Dark : UiTheme::Light);
        m_settings.saveAppearance({uiThemeName(dark ? UiTheme::Dark : UiTheme::Light)});
    });
    connect(m_connect, &QPushButton::clicked, this, &MainWindow::connectOrDisconnect);
    connect(m_host, &QComboBox::editTextChanged, this, &MainWindow::updateAddressFeedback);
    connect(m_port, &QSpinBox::valueChanged, this, &MainWindow::updateAddressFeedback);
    connect(m_host->lineEdit(), &QLineEdit::returnPressed, this, [this] {
        if (m_host->isEnabled() && m_connect->isEnabled()) {
            connectOrDisconnect();
        }
    });
    connect(m_source, &QComboBox::currentIndexChanged, this, &MainWindow::updateSource);
    connect(m_record, &QPushButton::clicked, this, &MainWindow::toggleRecording);
    connect(m_recordIndicator, &QPushButton::clicked, this, &MainWindow::finishRecording);
    connect(m_play, &QPushButton::clicked, this, &MainWindow::togglePlayback);
    connect(m_timeline, &QSlider::valueChanged, this, [this] {
        if (m_timeline->isSliderDown()) {
            refreshIndicators();
        } else {
            seekPlayback();
        }
    });
    connect(m_timeline, &QSlider::sliderReleased, this, &MainWindow::seekPlayback);
    connect(m_reviewRecording, &QPushButton::clicked, this, [this] { openSession(m_lastRecording); });

    connect(&m_client, &DeviceClient::stateChanged, this, &MainWindow::updateConnection);
    connect(&m_client, &DeviceClient::connectionProblem, this, [this](const QString &message) {
        m_connectionFeedback->setText(message);
        m_connectionFeedback->setVisible(!message.isEmpty());
    });
    connect(&m_client, &DeviceClient::logMessage, &m_logger, &Logger::info);
    connect(&m_client, &DeviceClient::warningMessage, &m_logger, &Logger::warning);
    connect(&m_client, &DeviceClient::errorMessage, &m_logger, &Logger::error);
    connect(&m_logger, &Logger::messageLogged, this,
            [this](LogLevel, const QString &, const QString &, const QString &line) {
                m_logView->appendPlainText(line);
            });
    connect(m_workspace, &NoiseReductionPage::referenceBlockReady, this,
            [this](quint64 token, const QByteArray &block) {
        if (!m_recorder.isRecording() || token != m_referenceToken || !m_recordReference->isChecked()) return;
        // Capture and array callbacks arrive in different bursts. Bound skew and
        // explicitly mark gaps rather than recycling old microphone samples.
        constexpr int limit = AudioFrameDecoder::DefaultSampleRate / 10 * 2;
        if (block.isEmpty() || m_referenceQueue.size() + block.size() > limit) {
            m_referenceQueue.clear();
            m_referencePrimed = false;
        }
        m_referenceQueue.append(block.right(limit));
    });
    const auto liveFrame = [this](const HostFrame &frame) {
        if (offline() || m_client.state() != DeviceState::Connected) {
            return;
        }
        if (m_recorder.isRecording()) {
            if (frame.type == FrameType::Audio && m_recordReference->isChecked()) {
                HostFrame recorded = frame;
                constexpr int bytes = AudioFrameDecoder::SamplesPerFrame * 2;
                ++m_recordedArrayFrames;
                // Prime for 25 ms. A gap has no track payload, not a synthetic zero sample.
                if (m_referenceQueue.size() >= 6 * bytes) m_referencePrimed = true;
                if (m_referencePrimed && m_referenceQueue.size() >= bytes && m_workspace->canRecordReference()) {
                    recorded.recordedReference = m_referenceQueue.left(bytes);
                    m_referenceQueue.remove(0, bytes);
                    ++m_recordedReferenceFrames;
                } else if (m_referencePrimed) {
                    m_referencePrimed = false;
                    m_referenceQueue.clear();
                }
                m_recorder.append(recorded);
            } else {
                m_recorder.append(frame);
            }
        }
        processFrame(frame);
    };
    connect(&m_client, &DeviceClient::audioFrameReceived, this, liveFrame);
    connect(&m_client, &DeviceClient::videoFrameReceived, this, liveFrame);
    connect(&m_player, &AvSessionPlayer::opened, this, [this](const QString &path, const QString &error) {
        if (!error.isEmpty()) {
            setFileMessage(offline() ? m_playError : m_recordMessage, error);
            m_workspace->functionTabs()->setCurrentIndex(0);
            if (m_resumeOnOpenFailure && offline() && m_player.isPaused()) {
                togglePlayback();
            }
        } else {
            m_playPath = path;
            if (!offline()) {
                m_source->setCurrentIndex(1);
            }
            setFileMessage(m_offlineFile, QFileInfo(path).fileName(), path);
            setFileMessage(m_playReference, m_player.isSimulatedReference()
                ? tr("模拟 B3 · 来自阵列，非参考麦实录")
                : m_player.hasRecordedReference() ? tr("含参考麦克风 B3 实录")
                                                : tr("无 B3 轨道 · 仅回放阵列和视频"));
            setFileMessage(m_playError, {});
            m_player.play();
            resetProcessing();
        }
        m_resumeOnOpenFailure = false;
        updateTransport();
    });
    connect(&m_player, &AvSessionPlayer::frameReady, this, [this](const HostFrame &frame) {
        if (offline()) {
            processFrame(frame);
        }
    });
    connect(&m_player, &AvSessionPlayer::finished, this, [this] {
        m_workspace->finishMonitorStream();
        updateTransport();
    });
    connect(&m_player, &AvSessionPlayer::failed, this, [this](const QString &error) {
        resetProcessing();
        setFileMessage(m_playError, error);
        m_logger.warning(QStringLiteral("playback"), error);
        m_workspace->functionTabs()->setCurrentIndex(0);
        updateTransport();
    });
    connect(&m_recorder, &AvSessionRecorder::failed, this, [this](const QString &error) {
        setFileMessage(m_recordMessage, error);
        m_logger.error(QStringLiteral("record"), error);
        stopReferenceRecording();
        updateTransport();
        QMessageBox::warning(this, QStringLiteral("录制失败"), error);
    });
    connect(&m_recorder, &AvSessionRecorder::saved, this, &MainWindow::recordingSaved);

    connect(&m_videoDecode, &QFutureWatcher<QImage>::finished, this, [this] {
        m_decoding = false;
        if (m_decodeGeneration == m_generation) {
            const QImage image = m_videoDecode.result();
            if (image.isNull()) {
                if (offline()) {
                    setFileMessage(m_playError, QStringLiteral("录制中有无法解码的视频帧。"));
                } else {
                    ++m_droppedVideoFrames;
                }
                m_logger.warning(QStringLiteral("video"), QStringLiteral("视频帧无法解码"));
            } else {
                m_workspace->setVideoFrame(image, m_videoSeconds, m_videoMicros);
            }
        }
        if (m_nextVideo) {
            const HostFrame frame = std::move(*m_nextVideo);
            m_nextVideo.reset();
            decodeVideo(frame);
        }
    });
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &MainWindow::refreshIndicators);
    timer->start(250);
}

void MainWindow::applyTheme(UiTheme theme)
{
    QApplication::setPalette(paletteForUiTheme(theme));
    qApp->setStyleSheet(styleSheetForUiTheme(theme));
    m_darkMode->setChecked(theme == UiTheme::Dark);
}

bool MainWindow::offline() const
{
    return m_source->currentIndex() == 1;
}

void MainWindow::updateAddressFeedback()
{
    if (!m_host->isEnabled()) {
        return;
    }
    const QString text = m_host->currentText();
    const bool valid = isDeviceHostValid(text);
    m_connect->setEnabled(valid);
    m_connectionFeedback->setText(valid ? QString() : text.trimmed().isEmpty()
        ? QStringLiteral("请输入设备地址。") : QStringLiteral("请输入 IP 地址或主机名，端口填在右侧。"));
    m_connectionFeedback->setVisible(!valid);
}

void MainWindow::connectOrDisconnect()
{
    const DeviceState state = m_client.state();
    if (state == DeviceState::Connected || state == DeviceState::Connecting
        || state == DeviceState::Reconnecting) {
        m_connectionFeedback->clear();
        m_connectionFeedback->hide();
        m_client.disconnectFromDevice();
        return;
    }
    const ConnectionSettings settings{hostForConnection(m_host->currentText()),
                                      static_cast<quint16>(m_port->value()),
                                      m_autoReconnect->isChecked()};
    if (!isDeviceHostValid(m_host->currentText())) {
        updateAddressFeedback();
        m_host->setFocus();
        return;
    }
    m_settings.saveConnection(settings);
    m_client.setAutoReconnect(settings.autoReconnect);
    m_connectedAt = QDateTime::currentDateTime();
    m_disconnectedAt = {};
    m_connectionTimer.start();
    m_previousBytes = 0;
    m_previousSampleMs = 0;
    m_peakMbps = 0.0;
    m_droppedVideoFrames = 0;
    m_audioDropsAtConnect = m_workspace->droppedAudioFrames();
    m_connectionFeedback->clear();
    m_connectionFeedback->hide();
    m_client.connectToDevice(settings.host, settings.port);
}

void MainWindow::updateConnection(DeviceState state)
{
    const bool connected = state == DeviceState::Connected;
    const bool pending = state == DeviceState::Connecting || state == DeviceState::Reconnecting;
    m_host->setEnabled(!connected && !pending);
    m_port->setEnabled(!connected && !pending);
    m_autoReconnect->setEnabled(!connected && !pending);
    m_connect->setEnabled(connected || pending || isDeviceHostValid(m_host->currentText()));
    if (connected) {
        m_connectionFeedback->clear();
        m_connectionFeedback->hide();
    } else if (!pending && m_connectedAt.isValid() && !m_disconnectedAt.isValid()) {
        m_disconnectedAt = QDateTime::currentDateTime();
    }
    m_connect->setText(connected ? QStringLiteral("断开连接")
                                 : pending ? QStringLiteral("取消连接") : QStringLiteral("连接设备"));
    switch (state) {
    case DeviceState::Disconnected: m_connectionState->setText(QStringLiteral("未连接")); break;
    case DeviceState::Connecting: m_connectionState->setText(QStringLiteral("正在连接")); break;
    case DeviceState::Connected: m_connectionState->setText(QStringLiteral("已连接")); break;
    case DeviceState::Reconnecting: m_connectionState->setText(QStringLiteral("正在重连")); break;
    case DeviceState::Error: m_connectionState->setText(QStringLiteral("连接失败")); break;
    }
    if (!connected && m_recorder.isRecording()) {
        finishRecording();
    }
    if (!offline()) {
        resetProcessing();
    }
    updateTransport();
}

void MainWindow::resetProcessing()
{
    ++m_generation;
    m_nextVideo.reset();
    m_workspace->setActive(false);
    const bool hasFile = offline() && !m_playPath.isEmpty();
    m_workspace->setSessionPlayback(offline(), hasFile && m_player.hasRecordedReference(),
                                    hasFile && m_player.isSimulatedReference());
    if (hasFile) {
        // A stopped or paused file can show a seek preview without opening the microphone.
        m_workspace->setMonitorPaused(!m_player.isPlaying());
    }
    m_workspace->setActive(hasFile || (!offline() && m_client.state() == DeviceState::Connected));
}

void MainWindow::updateSource()
{
    m_savedNotice->hide();
    m_player.cancelOpen();
    m_resumeOnOpenFailure = false;
    m_player.stop();
    m_liveActions->setVisible(!offline());
    m_offlineActions->setVisible(offline());
    resetProcessing();
    updateTransport();
}

void MainWindow::updateTransport()
{
    const bool recording = m_recorder.isRecording();
    const bool saving = m_recorder.isSaving();
    const bool opening = m_player.isOpening();
    m_source->setEnabled(!recording && !saving);
    m_recordReference->setEnabled(!recording && !saving);
    m_record->setEnabled(!offline() && m_client.state() == DeviceState::Connected && !opening && !saving);
    m_record->setText(saving ? QStringLiteral("正在保存…") : recording ? QStringLiteral("停止并保存") : QStringLiteral("开始录制…"));
    m_record->setToolTip(m_client.state() == DeviceState::Connected ? QString() : QStringLiteral("请先连接设备"));
    m_reviewRecording->setVisible(!recording && !saving && !m_lastRecording.isEmpty());
    m_open->setEnabled(!opening);
    m_open->setText(opening ? QStringLiteral("正在读取录制文件…") : QStringLiteral("打开录制文件…"));
    m_reviewRecording->setEnabled(!opening);
    m_reviewRecording->setText(opening ? QStringLiteral("正在读取录制文件…") : QStringLiteral("分析上次录制"));
    m_recordIndicator->setVisible(recording || saving);
    m_recordIndicator->setEnabled(recording);
    if (saving) {
        m_recordIndicator->setText(QStringLiteral("正在保存…"));
    }
    const bool fileLoaded = offline() && !m_playPath.isEmpty();
    m_transport->setVisible(fileLoaded);
    m_transport->setEnabled(!opening);
    m_play->setEnabled(!m_playPath.isEmpty());
    m_play->setText(m_player.isPlaying() ? QStringLiteral("暂停回放") : m_player.isPaused()
        ? QStringLiteral("继续播放") : m_player.positionMs() > 0 ? QStringLiteral("重新播放") : QStringLiteral("播放"));
    const qint64 duration = m_player.durationMs();
    const int range = static_cast<int>(std::min<qint64>(duration, std::numeric_limits<int>::max()));
    {
        const QSignalBlocker blocker(m_timeline);
        m_timeline->setRange(0, range);
        const double unitsPerMs = duration ? double(range) / duration : 1.0;
        m_timeline->setSingleStep(std::max(1, qRound(unitsPerMs * (duration < 10000 ? 100 : 1000))));
        m_timeline->setPageStep(std::max(1, qRound(unitsPerMs * (duration < 10000 ? 1000 : 10000))));
    }
    setWindowTitle(fileLoaded ? QStringLiteral("%1 — MicArray 声学工作台").arg(QFileInfo(m_playPath).fileName())
                              : QStringLiteral("MicArray · 声学工作台"));
    m_workspace->setEmptyVideoText(offline()
        ? (fileLoaded ? QStringLiteral("等待录制画面") : QStringLiteral("在「源选择」中打开录制文件"))
        : (m_client.state() == DeviceState::Connected ? QStringLiteral("等待设备发送视频")
                                                     : QStringLiteral("连接设备，或在「源选择」中打开录制文件")));
    refreshIndicators();
}

void MainWindow::toggleRecording()
{
    if (m_recorder.isRecording()) {
        finishRecording();
        return;
    }
    if (offline() || m_client.state() != DeviceState::Connected) {
        return;
    }
    const QString directory = m_lastRecording.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::MoviesLocation)
        : QFileInfo(m_lastRecording).absolutePath();
    const QString name = QDateTime::currentDateTime().toString(QStringLiteral("'MicArray-'yyyyMMdd-HHmmss'.mav'"));
    auto *dialog = new QFileDialog(this, QStringLiteral("保存音视频录制"), QDir(directory).filePath(name), sessionFilter);
    dialog->setAcceptMode(QFileDialog::AcceptSave);
    dialog->setDefaultSuffix(QStringLiteral("mav"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QFileDialog::finished, this, [this, dialog, generation = m_generation](int result) {
        if (result != QDialog::Accepted) {
            return;
        }
        if (generation != m_generation || offline() || m_client.state() != DeviceState::Connected) {
            setFileMessage(m_recordMessage, QStringLiteral("设备连接已变化，请重新开始录制。"));
            return;
        }
        const QString path = dialog->selectedFiles().value(0);
        QString error;
        if (m_recordReference->isChecked() && !m_workspace->canRecordReference()) {
            setFileMessage(m_recordMessage, tr("请在降噪处理页启用 B3 并选择已连接的麦克风，或取消同时录制 B3。"));
            return;
        }
        if (!m_recorder.start(path, &error)) {
            setFileMessage(m_recordMessage, error);
            return;
        }
        m_recordedArrayFrames = m_recordedReferenceFrames = 0;
        if (m_recordReference->isChecked()) {
            m_workspace->setReferenceRecording(++m_referenceToken);
        }
        m_recordPath = path;
        m_savedNotice->hide();
        setFileMessage(m_recordMessage, QFileInfo(path).fileName(), path);
        updateTransport();
    });
    dialog->open();
}

void MainWindow::stopReferenceRecording()
{
    ++m_referenceToken;
    m_workspace->setReferenceRecording(0);
    m_referenceQueue.clear();
    m_referencePrimed = false;
}

void MainWindow::finishRecording()
{
    if (!m_recorder.isRecording()) {
        return;
    }
    stopReferenceRecording();
    m_recorder.stopAsync();
    updateTransport();
}

void MainWindow::flushRecording()
{
    if (!m_recorder.isRecording() && !m_recorder.isSaving()) {
        return;
    }
    QString error;
    stopReferenceRecording();
    m_recorder.stop(&error);
    recordingSaved(error);
}

void MainWindow::recordingSaved(const QString &error)
{
    if (error.isEmpty()) {
        m_lastRecording = m_recordPath;
        m_reviewRecording->setToolTip(m_recordPath);
        QString saved = tr("已保存 %1").arg(QFileInfo(m_recordPath).fileName());
        if (m_recordedArrayFrames > 0) {
            saved += m_recordedReferenceFrames
                ? tr("\nB3 有数据的帧占 %1%").arg(100. * m_recordedReferenceFrames / m_recordedArrayFrames, 0, 'f', 1)
                : tr("\n未收到 B3，仅保存阵列和视频");
        }
        setFileMessage(m_recordMessage, saved, m_recordPath);
        if (m_workspace->functionTabs()->currentIndex() != 0) {
            m_savedNotice->setToolTip(m_recordPath);
            m_savedNotice->show();
            QTimer::singleShot(4000, m_savedNotice, &QWidget::hide);
        }
    } else {
        setFileMessage(m_recordMessage, error);
        m_logger.error(QStringLiteral("record"), error);
        QMessageBox::warning(this, QStringLiteral("录制未保存"), error);
    }
    updateTransport();
}

void MainWindow::openSession(const QString &path, bool resumeOnFailure)
{
    if (path.isEmpty() || m_recorder.isRecording()) {
        return;
    }
    setFileMessage(m_playError, {});
    m_resumeOnOpenFailure = resumeOnFailure;
    m_player.openAsync(path);
    updateTransport();
}

void MainWindow::togglePlayback()
{
    if (m_player.isPlaying()) {
        m_player.pause();
        m_workspace->setMonitorPaused(true);
    } else if (m_player.isPaused()) {
        m_workspace->setMonitorPaused(false);
        m_player.resume();
    } else if (offline() && !m_playPath.isEmpty()) {
        setFileMessage(m_playError, {});
        m_player.play();
        resetProcessing();
    }
    updateTransport();
}

qint64 MainWindow::timelinePositionMs() const
{
    if (m_timeline->maximum() == 0) {
        return 0;
    }
    return qRound64(double(m_timeline->sliderPosition()) / m_timeline->maximum() * m_player.durationMs());
}

void MainWindow::seekPlayback()
{
    if (!offline() || m_playPath.isEmpty()) {
        return;
    }
    const qint64 target = timelinePositionMs();
    setFileMessage(m_playError, {});
    m_player.seek(target);
    resetProcessing();
    updateTransport();
}

void MainWindow::processFrame(const HostFrame &frame)
{
    if (frame.type == FrameType::Audio) {
        m_workspace->submitRawAudioFrame(frame.payload, frame.timestampSeconds, frame.timestampMicros,
                                         frame.recordedReference);
    } else if (frame.type == FrameType::Video) {
        if (m_decoding) {
            if (m_nextVideo && !offline()) {
                ++m_droppedVideoFrames;
            }
            m_nextVideo = frame;
        } else {
            decodeVideo(frame);
        }
    }
}

void MainWindow::decodeVideo(const HostFrame &frame)
{
    m_decoding = true;
    m_decodeGeneration = m_generation;
    m_videoSeconds = frame.timestampSeconds;
    m_videoMicros = frame.timestampMicros;
    m_videoDecode.setFuture(QtConcurrent::run([payload = frame.payload] {
        return QImage::fromData(payload, "JPEG");
    }));
}

void MainWindow::refreshIndicators()
{
    if (m_recorder.isRecording()) {
        m_recordIndicator->setText(QStringLiteral("停止录制  %1").arg(elapsedText(m_recorder.elapsedMs())));
    }
    if (offline() && !m_playPath.isEmpty()) {
        const qint64 duration = m_player.durationMs();
        const qint64 position = m_timeline->isSliderDown() ? timelinePositionMs() : m_player.positionMs();
        if (!m_timeline->isSliderDown() && duration > 0) {
            const QSignalBlocker blocker(m_timeline);
            m_timeline->setValue(qRound(double(position) / duration * m_timeline->maximum()));
        }
        m_playTime->setText(QStringLiteral("%1  /  %2").arg(playbackTimeText(position, duration),
                                                            playbackTimeText(duration, duration)));
    }
    const qint64 elapsed = m_connectionTimer.isValid() ? m_connectionTimer.elapsed() : 0;
    const qint64 interval = elapsed - m_previousSampleMs;
    if (interval >= 250) {
        const quint64 bytes = m_client.bytesReceived();
        const double rate = static_cast<double>(bytes - std::min(bytes, m_previousBytes)) * 8.0 / (interval * 1000.0);
        m_peakMbps = std::max(m_peakMbps, rate);
        m_previousBytes = bytes;
        m_previousSampleMs = elapsed;
    }
    if (m_access->isUnlocked()) {
        m_metrics->setText(QStringLiteral("接收 %1 · %2 帧\n协议错误 %3 · 重连 %4\n音频丢帧 %5 · 视频丢帧 %6")
            .arg(formatByteSize(m_client.bytesReceived())).arg(m_client.framesReceived())
            .arg(m_client.parseErrorCount()).arg(m_client.reconnectCount())
            .arg(m_workspace->droppedAudioFrames() - m_audioDropsAtConnect).arg(m_droppedVideoFrames));
    }
}

void MainWindow::exportDiagnostics(const QString &directory)
{
    if (directory.isEmpty() || !m_access->isUnlocked() || !m_export->isEnabled()) {
        return;
    }
    DiagnosticBundle bundle;
    auto &session = bundle.session;
    session.startedAt = m_connectedAt.isValid() ? m_connectedAt : QDateTime::currentDateTime();
    session.endedAt = m_disconnectedAt.isValid() ? m_disconnectedAt : QDateTime::currentDateTime();
    session.totalBytes = m_client.bytesReceived();
    session.totalFrames = m_client.framesReceived();
    session.parseErrors = m_client.parseErrorCount();
    session.reconnectCount = m_client.reconnectCount();
    session.audioDroppedFrames = m_workspace->droppedAudioFrames() - m_audioDropsAtConnect;
    session.videoDroppedFrames = m_droppedVideoFrames;
    session.peakReceiveMbps = m_peakMbps;
    if (m_connectionTimer.isValid()) {
        session.averageReceiveMbps = session.totalBytes * 8.0
            / (1000.0 * std::max<qint64>(1, session.startedAt.msecsTo(session.endedAt)));
    }
    bundle.settings.insert(QStringLiteral("host"), m_client.host());
    bundle.settings.insert(QStringLiteral("port"), m_client.port());
    bundle.settings.insert(QStringLiteral("sampleRate"), 48000);
    bundle.settings.insert(QStringLiteral("channels"), 48);
    bundle.events = m_logView->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    m_export->setEnabled(false);
    m_export->setText(QStringLiteral("正在导出…"));
    using ExportResult = QPair<QString, QString>;
    auto *watcher = new QFutureWatcher<ExportResult>(this);
    connect(watcher, &QFutureWatcher<ExportResult>::finished, this, [this, watcher] {
        const auto [path, error] = watcher->result();
        watcher->deleteLater();
        m_export->setText(QStringLiteral("导出诊断包…"));
        m_export->setEnabled(true);
        if (m_access->isUnlocked() && isVisible()) {
            auto *notice = new QMessageBox(path.isEmpty() ? QMessageBox::Warning : QMessageBox::Information,
                path.isEmpty() ? QStringLiteral("导出失败") : QStringLiteral("诊断包已保存"),
                {}, QMessageBox::Ok, this);
            notice->setAttribute(Qt::WA_DeleteOnClose);
            notice->setTextFormat(Qt::PlainText);
            notice->setText(path.isEmpty() ? error : path);
            notice->open();
        }
    });
    watcher->setFuture(QtConcurrent::run([directory, bundle, logs = m_logger.logFiles()] {
        QString error;
        const QString path = DiagnosticExporter::exportBundle(directory, bundle, logs, &error);
        return ExportResult{path, error};
    }));
}

} // namespace MicArray
