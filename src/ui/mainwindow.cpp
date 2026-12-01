#include "ui/mainwindow.h"

#include "diagnostics/diagnosticexporter.h"
#include "ui/developeraccess.h"
#include "ui/displayformat.h"
#include "ui/noisereductionpage.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>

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

QLabel *sectionTitle(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    QFont font = label->font();
    font.setBold(true);
    label->setFont(font);
    return label;
}

QLabel *fileLabel(QWidget *parent)
{
    auto *label = new QLabel(parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    return label;
}

const QString sessionFilter = QStringLiteral("MicArray 音视频录制 (*.mav)");

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    QFont uiFont = QApplication::font();
    uiFont.setFamilies({QStringLiteral("Segoe UI"), QStringLiteral("Microsoft YaHei UI"),
                        QStringLiteral("Noto Sans CJK SC"), QStringLiteral("sans-serif")});
    if (uiFont.pointSizeF() > 0 && uiFont.pointSizeF() < 10.5) {
        uiFont.setPointSizeF(10.5);
    }
    QApplication::setFont(uiFont);
    setWindowTitle(QStringLiteral("MicArray · 声学工作台"));
    resize(1280, 760);
    auto *central = new QWidget(this);
    setCentralWidget(central);
    auto *layout = new QVBoxLayout(central);
    layout->setContentsMargins(16, 12, 16, 16);
    layout->setSpacing(12);
    auto *toolbar = new QHBoxLayout;
    auto *title = sectionTitle(QStringLiteral("MicArray  声学工作台"), central);
    QFont titleFont = title->font();
    titleFont.setPointSizeF(titleFont.pointSizeF() + 3);
    title->setFont(titleFont);
    toolbar->addWidget(title);
    toolbar->addStretch();
    m_recordIndicator = new QPushButton(central);
    m_recordIndicator->setToolTip(QStringLiteral("停止录制并保存文件"));
    m_recordIndicator->hide();
    toolbar->addWidget(m_recordIndicator);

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
    menu->addSeparator();
    menu->addAction(m_access->action());
    options->setMenu(menu);
    toolbar->addWidget(options);
    layout->addLayout(toolbar);

    m_workspace = new NoiseReductionPage(&m_settings, central);
    layout->addWidget(m_workspace, 1);
    buildConnectionPanel();
    buildSourcePanel();
    buildDiagnostics();
    connectSignals();
    applyTheme(uiThemeFromName(m_settings.appearance().theme));
    updateConnection(m_client.state());
    updateTransport();
    m_logger.info(QStringLiteral("app"), QStringLiteral("声学工作台已启动"));
}

MainWindow::~MainWindow()
{
    disconnect(&m_client, nullptr, this, nullptr);
    m_player.close();
    if (m_recorder.isRecording()) {
        finishRecording();
    }
    // The processing workers use the settings store owned by this window.
    delete m_workspace;
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_recorder.isRecording()) {
        finishRecording();
    }
    QMainWindow::closeEvent(event);
}

void MainWindow::buildConnectionPanel()
{
    auto *slot = m_workspace->connectionSlot();
    auto *panel = new QFrame(slot);
    panel->setProperty("panel", true);
    slot->layout()->addWidget(panel);
    auto *layout = new QVBoxLayout(panel);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(8);
    auto *header = new QHBoxLayout;
    header->addWidget(sectionTitle(QStringLiteral("设备连接"), panel));
    header->addStretch();
    m_connectionState = new QLabel(panel);
    m_connectionState->setObjectName(QStringLiteral("connectionState"));
    header->addWidget(m_connectionState);
    layout->addLayout(header);

    const ConnectionSettings saved = m_settings.connection();
    m_host = new QComboBox(panel);
    m_host->setObjectName(QStringLiteral("deviceHost"));
    m_host->setEditable(true);
    m_host->setInsertPolicy(QComboBox::NoInsert);
    m_host->addItems({QStringLiteral("192.168.2.10"), QStringLiteral("192.168.5.1")});
    m_host->setCurrentText(saved.host);
    m_port = new QSpinBox(panel);
    m_port->setObjectName(QStringLiteral("devicePort"));
    m_port->setRange(1, 65535);
    m_port->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_port->setValue(saved.port);
    auto *address = new QGridLayout;
    auto *hostLabel = new QLabel(QStringLiteral("设备地址"), panel);
    auto *portLabel = new QLabel(QStringLiteral("端口"), panel);
    hostLabel->setBuddy(m_host);
    portLabel->setBuddy(m_port);
    address->addWidget(hostLabel, 0, 0);
    address->addWidget(portLabel, 0, 1);
    address->addWidget(m_host, 1, 0);
    address->addWidget(m_port, 1, 1);
    address->setColumnStretch(0, 1);
    layout->addLayout(address);

    auto *commands = new QHBoxLayout;
    m_autoReconnect = new QCheckBox(QStringLiteral("自动重连"), panel);
    m_autoReconnect->setChecked(saved.autoReconnect);
    commands->addWidget(m_autoReconnect);
    commands->addStretch();
    m_connect = new QPushButton(panel);
    m_connect->setObjectName(QStringLiteral("connectButton"));
    m_connect->setProperty("primaryAction", true);
    commands->addWidget(m_connect);
    layout->addLayout(commands);
}

void MainWindow::buildSourcePanel()
{
    auto *page = m_workspace->sourcePage();
    auto *layout = qobject_cast<QVBoxLayout *>(page->layout());
    m_source = new QComboBox(page);
    m_source->setObjectName(QStringLiteral("sourceCombo"));
    m_source->setAccessibleName(QStringLiteral("音视频来源"));
    m_source->addItems({QStringLiteral("实时设备"), QStringLiteral("离线录制文件")});
    layout->addWidget(m_source);
    m_sourceActions = new QStackedWidget(page);
    layout->addWidget(m_sourceActions);
    layout->addStretch();

    auto *live = new QWidget(page);
    m_sourceActions->addWidget(live);
    auto *recordLayout = new QVBoxLayout(live);
    recordLayout->setContentsMargins(0, 12, 0, 0);
    recordLayout->addWidget(sectionTitle(QStringLiteral("同步录制"), live));
    recordLayout->addWidget(new QLabel(QStringLiteral("48 通道原始音频  ·  48 kHz  ·  视频"), live));
    m_record = new QPushButton(QStringLiteral("开始录制…"), live);
    m_record->setObjectName(QStringLiteral("recordButton"));
    recordLayout->addWidget(m_record);
    m_recordMessage = fileLabel(live);
    recordLayout->addWidget(m_recordMessage);
    m_reviewRecording = new QPushButton(QStringLiteral("分析刚录制的文件"), live);
    m_reviewRecording->setObjectName(QStringLiteral("reviewRecording"));
    recordLayout->addWidget(m_reviewRecording);
    recordLayout->addStretch();

    auto *offlinePage = new QWidget(page);
    m_sourceActions->addWidget(offlinePage);
    auto *fileLayout = new QVBoxLayout(offlinePage);
    fileLayout->setContentsMargins(0, 12, 0, 0);
    auto *open = new QPushButton(QStringLiteral("打开录制文件…"), offlinePage);
    open->setObjectName(QStringLiteral("openSessionButton"));
    fileLayout->addWidget(open);
    m_offlineFile = fileLabel(offlinePage);
    fileLayout->addWidget(m_offlineFile);
    m_play = new QPushButton(offlinePage);
    m_play->setObjectName(QStringLiteral("playButton"));
    fileLayout->addWidget(m_play);
    m_playTime = new QLabel(offlinePage);
    fileLayout->addWidget(m_playTime);
    m_playError = fileLabel(offlinePage);
    fileLayout->addWidget(m_playError);
    fileLayout->addStretch();
    connect(open, &QPushButton::clicked, this, [this] {
        const QString initial = m_playPath.isEmpty() ? m_lastRecording : m_playPath;
        const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("打开录制文件"),
                                                         initial, sessionFilter);
        if (!path.isEmpty()) {
            openSession(path);
        }
    });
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
    auto *save = new QPushButton(QStringLiteral("导出诊断包…"), m_diagnostics);
    layout->addWidget(save);
    m_diagnostics->hide();
    connect(save, &QPushButton::clicked, this, &MainWindow::exportDiagnostics);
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
    connect(m_host, &QComboBox::editTextChanged, this, [this] {
        m_connect->setEnabled(!m_host->currentText().trimmed().isEmpty());
    });
    connect(m_source, &QComboBox::currentIndexChanged, this, &MainWindow::updateSource);
    connect(m_record, &QPushButton::clicked, this, &MainWindow::toggleRecording);
    connect(m_recordIndicator, &QPushButton::clicked, this, &MainWindow::finishRecording);
    connect(m_play, &QPushButton::clicked, this, &MainWindow::togglePlayback);
    connect(m_reviewRecording, &QPushButton::clicked, this, [this] { openSession(m_lastRecording); });

    connect(&m_client, &DeviceClient::stateChanged, this, &MainWindow::updateConnection);
    connect(&m_client, &DeviceClient::logMessage, &m_logger, &Logger::info);
    connect(&m_client, &DeviceClient::warningMessage, &m_logger, &Logger::warning);
    connect(&m_client, &DeviceClient::errorMessage, &m_logger, &Logger::error);
    connect(&m_logger, &Logger::messageLogged, this,
            [this](LogLevel, const QString &, const QString &, const QString &line) {
                m_logView->appendPlainText(line);
            });
    const auto liveFrame = [this](const HostFrame &frame) {
        if (offline() || m_client.state() != DeviceState::Connected) {
            return;
        }
        if (m_recorder.isRecording()) {
            m_recorder.append(frame);
        }
        processFrame(frame);
    };
    connect(&m_client, &DeviceClient::audioFrameReceived, this, liveFrame);
    connect(&m_client, &DeviceClient::videoFrameReceived, this, liveFrame);
    connect(&m_player, &AvSessionPlayer::frameReady, this, [this](const HostFrame &frame) {
        if (offline()) {
            processFrame(frame);
        }
    });
    connect(&m_player, &AvSessionPlayer::finished, this, &MainWindow::updateTransport);
    connect(&m_player, &AvSessionPlayer::failed, this, [this](const QString &error) {
        m_playError->setText(error);
        m_logger.warning(QStringLiteral("playback"), error);
        updateTransport();
    });
    connect(&m_recorder, &AvSessionRecorder::failed, this, [this](const QString &error) {
        m_recordMessage->setText(error);
        m_logger.error(QStringLiteral("record"), error);
        updateTransport();
        QMessageBox::warning(this, QStringLiteral("录制失败"), error);
    });

    connect(&m_videoDecode, &QFutureWatcher<QImage>::finished, this, [this] {
        m_decoding = false;
        if (m_decodeGeneration == m_generation) {
            const QImage image = m_videoDecode.result();
            if (image.isNull()) {
                ++m_droppedVideoFrames;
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

void MainWindow::connectOrDisconnect()
{
    const DeviceState state = m_client.state();
    if (state == DeviceState::Connected || state == DeviceState::Connecting
        || state == DeviceState::Reconnecting) {
        m_client.disconnectFromDevice();
        return;
    }
    const ConnectionSettings settings{m_host->currentText().trimmed(),
                                      static_cast<quint16>(m_port->value()),
                                      m_autoReconnect->isChecked()};
    if (settings.host.isEmpty()) {
        m_host->setFocus();
        return;
    }
    m_settings.saveConnection(settings);
    m_client.setAutoReconnect(settings.autoReconnect);
    m_connectedAt = QDateTime::currentDateTime();
    m_connectionTimer.start();
    m_previousBytes = 0;
    m_previousSampleMs = 0;
    m_peakMbps = 0.0;
    m_client.connectToDevice(settings.host, settings.port);
}

void MainWindow::updateConnection(DeviceState state)
{
    const bool connected = state == DeviceState::Connected;
    const bool pending = state == DeviceState::Connecting || state == DeviceState::Reconnecting;
    m_host->setEnabled(!connected && !pending);
    m_port->setEnabled(!connected && !pending);
    m_autoReconnect->setEnabled(!connected && !pending);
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
    m_workspace->setActive(offline() || m_client.state() == DeviceState::Connected);
}

void MainWindow::updateSource()
{
    m_player.stop();
    m_sourceActions->setCurrentIndex(m_source->currentIndex());
    resetProcessing();
    updateTransport();
}

void MainWindow::updateTransport()
{
    const bool recording = m_recorder.isRecording();
    m_source->setEnabled(!recording);
    m_record->setEnabled(!offline() && m_client.state() == DeviceState::Connected);
    m_record->setText(recording ? QStringLiteral("停止并保存") : QStringLiteral("开始录制…"));
    m_record->setToolTip(m_record->isEnabled() ? QString() : QStringLiteral("请先连接设备"));
    m_reviewRecording->setVisible(!recording && !m_lastRecording.isEmpty());
    m_recordIndicator->setVisible(recording);
    m_play->setEnabled(!m_playPath.isEmpty());
    m_play->setText(m_player.isPlaying() ? QStringLiteral("暂停")
                    : m_player.isPaused() ? QStringLiteral("继续播放") : QStringLiteral("播放"));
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
    QFileDialog dialog(this, QStringLiteral("保存音视频录制"), QDir(directory).filePath(name), sessionFilter);
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setDefaultSuffix(QStringLiteral("mav"));
    if (dialog.exec() != QDialog::Accepted || m_client.state() != DeviceState::Connected) {
        return;
    }
    const QString path = dialog.selectedFiles().value(0);
    QString error;
    if (!m_recorder.start(path, &error)) {
        m_recordMessage->setText(error);
        return;
    }
    m_recordPath = path;
    m_recordMessage->setText(QFileInfo(path).fileName());
    updateTransport();
}

void MainWindow::finishRecording()
{
    if (!m_recorder.isRecording()) {
        return;
    }
    QString error;
    if (m_recorder.stop(&error)) {
        m_lastRecording = m_recordPath;
        m_recordMessage->setText(QStringLiteral("已保存 %1").arg(QFileInfo(m_recordPath).fileName()));
        m_recordMessage->setToolTip(m_recordPath);
    } else {
        m_recordMessage->setText(error);
        m_logger.error(QStringLiteral("record"), error);
        QMessageBox::warning(this, QStringLiteral("录制未保存"), error);
    }
    updateTransport();
}

void MainWindow::openSession(const QString &path)
{
    if (path.isEmpty() || m_recorder.isRecording()) {
        return;
    }
    QString error;
    if (!m_player.open(path, &error)) {
        m_playError->setText(error);
        if (!offline()) {
            m_recordMessage->setText(error);
        }
        updateTransport();
        return;
    }
    if (!offline()) {
        m_source->setCurrentIndex(1);
    } else {
        resetProcessing();
    }
    m_playPath = path;
    m_offlineFile->setText(QFileInfo(path).fileName());
    m_offlineFile->setToolTip(path);
    m_playError->clear();
    m_player.play();
    updateTransport();
}

void MainWindow::togglePlayback()
{
    if (m_player.isPlaying()) {
        m_player.pause();
    } else if (m_player.isPaused()) {
        m_player.resume();
    } else if (offline() && !m_playPath.isEmpty()) {
        resetProcessing();
        m_playError->clear();
        m_player.play();
    }
    updateTransport();
}

void MainWindow::processFrame(const HostFrame &frame)
{
    if (frame.type == FrameType::Audio) {
        m_workspace->submitRawAudioFrame(frame.payload, frame.timestampSeconds, frame.timestampMicros);
    } else if (frame.type == FrameType::Video) {
        if (m_decoding) {
            if (m_nextVideo) {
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
    if (offline()) {
        m_playTime->setText(m_playPath.isEmpty() ? QString()
            : QStringLiteral("%1  /  %2").arg(elapsedText(m_player.positionMs()), elapsedText(m_player.durationMs())));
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
            .arg(m_workspace->droppedAudioFrames()).arg(m_droppedVideoFrames));
    }
}

void MainWindow::exportDiagnostics()
{
    if (!m_access->isUnlocked()) {
        return;
    }
    const QString directory = QFileDialog::getExistingDirectory(this, QStringLiteral("导出诊断包"));
    if (directory.isEmpty()) {
        return;
    }
    DiagnosticBundle bundle;
    auto &session = bundle.session;
    session.startedAt = m_connectedAt.isValid() ? m_connectedAt : QDateTime::currentDateTime();
    session.endedAt = QDateTime::currentDateTime();
    session.totalBytes = m_client.bytesReceived();
    session.totalFrames = m_client.framesReceived();
    session.parseErrors = m_client.parseErrorCount();
    session.reconnectCount = m_client.reconnectCount();
    session.audioDroppedFrames = m_workspace->droppedAudioFrames();
    session.videoDroppedFrames = m_droppedVideoFrames;
    session.peakReceiveMbps = m_peakMbps;
    if (m_connectionTimer.isValid()) {
        session.averageReceiveMbps = session.totalBytes * 8.0 / (1000.0 * std::max<qint64>(1, m_connectionTimer.elapsed()));
    }
    bundle.settings.insert(QStringLiteral("host"), m_client.host());
    bundle.settings.insert(QStringLiteral("port"), m_client.port());
    bundle.settings.insert(QStringLiteral("sampleRate"), 48000);
    bundle.settings.insert(QStringLiteral("channels"), 48);
    bundle.events = m_logView->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QString error;
    const QString path = DiagnosticExporter::exportBundle(directory, bundle, m_logger.logFiles(), &error);
    if (path.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("导出失败"), error);
    } else {
        QMessageBox::information(this, QStringLiteral("诊断包已保存"), path);
    }
}

} // namespace MicArray
