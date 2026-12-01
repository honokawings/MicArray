#include "ui/livelocalizationpage.h"

#include "analysis/calibrationprofile.h"
#include "analysis/cameraviewcalibrator.h"
#include "analysis/directionprojection.h"
#include "media/audioframedecoder.h"
#include "ui/livelocalizationview.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineF>
#include <QMetaObject>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSlider>
#include <QTableWidget>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace MicArray {
namespace {

struct SpeedProfile {
    const char16_t *name;
    int intervalMs;
    int columns;
    int rows;
    int window;
};

constexpr std::array<SpeedProfile, 5> SpeedProfiles{{
    {u"精细", 250, 192, 108, 4096},
    {u"较精细", 150, 112, 63, 2048},
    {u"均衡", 100, 64, 36, 2048},
    {u"较快", 65, 48, 27, 1024},
    {u"快速", 40, 32, 18, 512},
}};

bool matchesSpeed(const LiveLocalizationSettings &settings, const SpeedProfile &profile)
{
    return settings.updateIntervalMs == profile.intervalMs
        && settings.heatmapGridColumns == profile.columns && settings.heatmapGridRows == profile.rows
        && settings.windowSamples == profile.window;
}

QDoubleSpinBox *angleSpin(QWidget *parent, const QString &objectName,
                          double minimum, double maximum)
{
    auto *spin = new QDoubleSpinBox(parent);
    spin->setObjectName(objectName);
    spin->setRange(minimum, maximum);
    spin->setDecimals(1);
    spin->setSingleStep(1.0);
    spin->setSuffix(QStringLiteral("°"));
    return spin;
}

} // namespace

LiveLocalizationPage::LiveLocalizationPage(AppSettings *settings, LiveLocalizationView *view, QWidget *parent)
    : QWidget(parent)
    , m_settingsStore(settings)
    , m_worker(new LiveLocalizationWorker)
    , m_view(view)
{
    setObjectName(QStringLiteral("liveLocalizationPage"));
    buildUi();
    m_view->setSpatialResponseActive(false);
    restoreSettings();
    m_workerThread.setObjectName(QStringLiteral("LiveSourceLocalizationThread"));
    m_worker->moveToThread(&m_workerThread);
    connect(&m_workerThread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(this, &LiveLocalizationPage::configureWorkerRequested,
            m_worker, &LiveLocalizationWorker::configure, Qt::QueuedConnection);
    connect(this, &LiveLocalizationPage::workerActiveRequested,
            m_worker, &LiveLocalizationWorker::setActive, Qt::QueuedConnection);
    connect(this, &LiveLocalizationPage::spatialGridRequested,
            m_worker, &LiveLocalizationWorker::setSpatialGrid, Qt::QueuedConnection);
    connect(this, &LiveLocalizationPage::audioFrameRequested,
            m_worker, &LiveLocalizationWorker::pushAdjustedFrame, Qt::QueuedConnection);
    connect(m_worker, &LiveLocalizationWorker::audioFrameConsumed, this, [this] {
        m_pendingAudioFrames = std::max(0, m_pendingAudioFrames - 1);
    });
    connect(this, &LiveLocalizationPage::calibrationSampleRequested,
            m_worker, &LiveLocalizationWorker::captureStableDirection, Qt::QueuedConnection);
    connect(m_worker, &LiveLocalizationWorker::localizationReady, this,
             [this](const LiveLocalizationResult &result) {
                 if (!processingActive()
                     || result.generation
                         != m_gridGeneration) {
                    return;
                }
                m_lastComputeMs = result.elapsedMilliseconds;
                m_scheduledIntervalMs = result.scheduledIntervalMs;
                if (!m_speedSlider->isSliderDown()) {
                    updateSpeedTiming();
                }
                if (result.directions.isEmpty()) {
                    m_resultLabel->setText(QStringLiteral("方位角 --　俯仰角 --"));
                    return;
                }
                const auto &direction = result.directions.first();
                m_resultLabel->setText(
                    QStringLiteral("方位角 %1°　俯仰角 %2°　置信度 %3%　耗时 %4 ms")
                        .arg(direction.azimuthDegrees, 0, 'f', 1)
                        .arg(direction.elevationDegrees, 0, 'f', 1)
                        .arg(direction.confidence * 100.0, 0, 'f', 0)
                        .arg(result.elapsedMilliseconds));
            });
    connect(m_worker, &LiveLocalizationWorker::spatialResponseReady,
            m_view, &LiveLocalizationView::setSpatialResponse);
    connect(m_worker, &LiveLocalizationWorker::statusChanged, this,
            [this](const QString &status) {
                if (processingActive()) {
                    m_statusLabel->setText(status);
                }
            });
    connect(m_worker, &LiveLocalizationWorker::calibrationSampleReady,
            this, &LiveLocalizationPage::acceptCalibrationDirection);
    connectUi();
    m_workerThread.start();
    emit configureWorkerRequested(m_settings);
}

LiveLocalizationPage::~LiveLocalizationPage()
{
    persistSettings();
    if (m_workerThread.isRunning()) {
        QMetaObject::invokeMethod(m_worker, "shutdown", Qt::BlockingQueuedConnection);
        m_workerThread.quit();
        m_workerThread.wait();
    }
}

void LiveLocalizationPage::setActive(bool active)
{
    if (m_active == active) {
        return;
    }
    m_active = active;
    updateProcessingState();
}

void LiveLocalizationPage::updateProcessingState()
{
    const bool running = processingActive();
    if (!running && m_calibrating) {
        cancelCalibration();
    }
    m_startCalibrationButton->setEnabled(running && !m_videoFrame.isNull() && !m_calibrating);
    m_statusLabel->setText(!m_settings.enabled ? tr("定位已关闭")
                            : running ? tr("正在积累阵列音频") : tr("等待音视频"));
    m_audioGap = false;
    startNewProcessingEpoch();
    m_view->setSpatialResponseActive(running);
    refreshCalibrationOverlay();
    emit workerActiveRequested(running);
}

void LiveLocalizationPage::setVideoFrame(const QImage &image,
                                         quint32,
                                         quint32)
{
    const bool sizeChanged = image.size() != m_videoFrame.size();
    m_videoFrame = image;
    m_view->setFrame(image);
    if (sizeChanged) {
        if (m_calibrating) {
            cancelCalibration();
        }
        m_startCalibrationButton->setEnabled(processingActive() && !image.isNull());
        rebuildSpatialGrid();
    }
}

void LiveLocalizationPage::submitAdjustedAudioFrame(const QByteArray &payload,
                                                    quint32 timestampSeconds,
                                                    quint32 timestampMicros)
{
    if (!processingActive()) {
        return;
    }
    if (!canAcceptAudioFrame()) {
        m_audioGap = true;
        return;
    }
    if (m_audioGap) {
        QMetaObject::invokeMethod(m_worker, &LiveLocalizationWorker::discardIncompleteWindow, Qt::QueuedConnection);
        m_audioGap = false;
    }
    ++m_pendingAudioFrames;
    emit audioFrameRequested(payload, timestampSeconds, timestampMicros);
}

bool LiveLocalizationPage::saveCalibrationProfile(
    const QString &filePath, QString *errorMessage) const
{
    VideoCalibrationProfile profile;
    profile.camera = m_settings.camera;
    profile.referenceVideoSize = m_settings.calibrationReferenceVideoSize;
    profile.calibrationRmsPixels = m_settings.calibrationRmsPixels;
    profile.samples = m_settings.calibrationSamples;
    profile.savedAtUtc = QDateTime::currentDateTimeUtc();
    return VideoCalibrationProfileStore::save(filePath, profile, errorMessage);
}

bool LiveLocalizationPage::loadCalibrationProfile(
    const QString &filePath, QString *errorMessage)
{
    VideoCalibrationProfile profile;
    if (!VideoCalibrationProfileStore::load(filePath, &profile, errorMessage)) {
        return false;
    }

    m_calibrating = false;
    ++m_calibrationRequestId;
    m_workingSamples.clear();
    m_settings.camera = profile.camera;
    m_settings.calibrationReferenceVideoSize = profile.referenceVideoSize;
    m_settings.calibrationRmsPixels = profile.calibrationRmsPixels;
    m_settings.calibrationSamples = profile.samples;
    m_savedCamera = profile.camera;
    m_view->setCalibrationMode(false);
    m_startCalibrationButton->setEnabled(processingActive() && !m_videoFrame.isNull());
    m_cancelCalibrationButton->setEnabled(false);
    m_undoCalibrationButton->setEnabled(false);
    applyCameraToUi(profile.camera);
    m_view->setCameraView(profile.camera);
    m_rmsLabel->setText(profile.samples.size() == 4
        ? QStringLiteral("RMS 误差：%1 px").arg(profile.calibrationRmsPixels, 0, 'f', 1)
        : QStringLiteral("RMS 误差：--"));
    m_progressLabel->setText(profile.samples.size() == 4
        ? QStringLiteral("已载入四点校准")
        : QStringLiteral("已载入视角参数"));
    persistSettings();
    rebuildSpatialGrid();
    refreshCalibrationDetails();
    refreshCalibrationOverlay();
    return true;
}

void LiveLocalizationPage::buildUi()
{
    // Match the Window surface painted by the neighbouring scrollable tabs.
    setBackgroundRole(QPalette::Window);
    setAutoFillBackground(true);
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 14, 12, 12);
    root->setSpacing(12);
    auto *speedPanel = new QWidget(this);
    speedPanel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *speedLayout = new QVBoxLayout(speedPanel);
    speedLayout->setContentsMargins(0, 0, 0, 0);
    speedLayout->setSpacing(5);
    auto *speedRow = new QHBoxLayout;
    m_enabledCheck = new QCheckBox(tr("启用声源定位"), speedPanel);
    m_enabledCheck->setObjectName(QStringLiteral("liveLocalizationEnabledCheck"));
    speedRow->addWidget(m_enabledCheck);
    speedRow->addStretch();
    auto *speedLabel = new QLabel(QStringLiteral("处理速度"), speedPanel);
    m_speedName = new QLabel(speedPanel);
    m_speedName->setObjectName(QStringLiteral("localizationSpeedName"));
    speedRow->addWidget(speedLabel);
    speedRow->addWidget(m_speedName);
    speedLayout->addLayout(speedRow);
    m_speedSlider = new QSlider(Qt::Horizontal, speedPanel);
    m_speedSlider->setObjectName(QStringLiteral("localizationSpeedSlider"));
    m_speedSlider->setAccessibleName(QStringLiteral("声源定位处理速度"));
    m_speedSlider->setRange(0, static_cast<int>(SpeedProfiles.size()) - 1);
    m_speedSlider->setPageStep(1);
    m_speedSlider->setTracking(false);
    m_speedSlider->setToolTip(QStringLiteral("向右加快定位；向左增加方向网格密度和分析窗长。"));
    speedLabel->setBuddy(m_speedSlider);
    speedLayout->addWidget(m_speedSlider);
    m_speedDetails = new QLabel(speedPanel);
    m_speedDetails->setObjectName(QStringLiteral("localizationSpeedDetails"));
    m_speedDetails->setWordWrap(true);
    speedLayout->addWidget(m_speedDetails);
    root->addWidget(speedPanel, 0, Qt::AlignTop);
    auto *controlTabs = new QTabWidget(this);
    m_developerTabs = controlTabs;
    controlTabs->setObjectName(QStringLiteral("localizationDeveloperTabs"));
    controlTabs->setVisible(false);
    root->addWidget(controlTabs, 1);

    auto *realtimeTab = new QScrollArea(controlTabs);
    realtimeTab->setObjectName(
        QStringLiteral("liveLocalizationRealtimeTab"));
    realtimeTab->setWidgetResizable(true);
    realtimeTab->setFrameShape(QFrame::NoFrame);
    auto *realtimePanel = new QWidget(realtimeTab);
    auto *realtimePanelLayout = new QVBoxLayout(realtimePanel);

    auto *calibrationTab = new QWidget(controlTabs);
    auto *calibrationTabLayout =
        new QVBoxLayout(calibrationTab);
    calibrationTabLayout->setContentsMargins(4, 8, 4, 8);

    auto *localizationGroup = new QGroupBox(realtimePanel);
    localizationGroup->setAccessibleName(tr("实时定位"));
    auto *localizationLayout = new QFormLayout(localizationGroup);
    localizationLayout->setRowWrapPolicy(QFormLayout::WrapLongRows);
    m_spatialResolutionModeCombo =
        new QComboBox(localizationGroup);
    m_spatialResolutionModeCombo->setObjectName(
        QStringLiteral("liveSpatialResolutionModeCombo"));
    m_spatialResolutionModeCombo->addItem(
        QStringLiteral("实时增强"),
        static_cast<int>(
            SpatialResolutionMode::RealtimeEnhanced));
    m_spatialResolutionModeCombo->addItem(
        QStringLiteral("高精度"),
        static_cast<int>(
            SpatialResolutionMode::HighPrecision));
    m_neuralPeakEnhancementCheck =
        new QCheckBox(
            QStringLiteral("启用神经网络主峰锐化"),
            localizationGroup);
    m_neuralPeakEnhancementCheck->setObjectName(
        QStringLiteral(
            "liveLocalizationNeuralPeakEnhancementCheck"));
    m_neuralPeakEnhancementStrengthSpin =
        new QDoubleSpinBox(localizationGroup);
    m_neuralPeakEnhancementStrengthSpin->setObjectName(
        QStringLiteral(
            "liveLocalizationNeuralPeakEnhancementStrengthSpin"));
    m_neuralPeakEnhancementStrengthSpin->setRange(
        0.0, 1.0);
    m_neuralPeakEnhancementStrengthSpin->setDecimals(2);
    m_neuralPeakEnhancementStrengthSpin->setSingleStep(
        0.05);
    m_heatmapOpacitySpin = new QDoubleSpinBox(localizationGroup);
    m_heatmapOpacitySpin->setObjectName(QStringLiteral("liveHeatmapOpacitySpin"));
    m_heatmapOpacitySpin->setRange(0.0, 1.0);
    m_heatmapOpacitySpin->setSingleStep(0.05);
    m_heatmapFocusSpin = new QDoubleSpinBox(localizationGroup);
    m_heatmapFocusSpin->setObjectName(
        QStringLiteral("liveHeatmapFocusSpin"));
    m_heatmapFocusSpin->setRange(0.5, 4.0);
    m_heatmapFocusSpin->setDecimals(1);
    m_heatmapFocusSpin->setSingleStep(0.1);
    m_heatmapFocusSpin->setToolTip(
        QStringLiteral(
            "1.0 保持原始响应；数值越大，热力主峰显示越聚焦"));
    m_heatmapGridColumnsSpin = new QSpinBox(localizationGroup);
    m_heatmapGridColumnsSpin->setObjectName(
        QStringLiteral("liveHeatmapGridColumnsSpin"));
    m_heatmapGridColumnsSpin->setRange(16, 640);
    m_heatmapGridRowsSpin = new QSpinBox(localizationGroup);
    m_heatmapGridRowsSpin->setObjectName(QStringLiteral("liveHeatmapGridRowsSpin"));
    m_heatmapGridRowsSpin->setRange(9, 360);
    m_updateIntervalSpin = new QSpinBox(localizationGroup);
    m_updateIntervalSpin->setObjectName(
        QStringLiteral("liveLocalizationUpdateIntervalSpin"));
    m_updateIntervalSpin->setRange(20, 1000);
    m_updateIntervalSpin->setSuffix(QStringLiteral(" ms"));
    m_confidenceSpin = new QDoubleSpinBox(localizationGroup);
    m_confidenceSpin->setObjectName(
        QStringLiteral("liveLocalizationConfidenceSpin"));
    m_confidenceSpin->setRange(0.0, 1.0);
    m_confidenceSpin->setDecimals(2);
    m_confidenceSpin->setSingleStep(0.02);
    m_confidenceSpin->setToolTip(QStringLiteral(
        "综合判断声源是否可信的阈值。数值越低越容易检出弱声源，"
        "但误报风险越高；数值越高则判定越严格。建议从 0.40 开始调节。"));
    m_windowSizeCombo = new QComboBox(localizationGroup);
    for (const int size : {512, 1024, 2048, 4096, 8192}) {
        m_windowSizeCombo->addItem(QString::number(size), size);
    }
    m_soundSpeedSpin = new QDoubleSpinBox(localizationGroup);
    m_soundSpeedSpin->setRange(300.0, 380.0);
    m_soundSpeedSpin->setDecimals(1);
    m_soundSpeedSpin->setSuffix(QStringLiteral(" m/s"));
    m_smoothingSpin = new QDoubleSpinBox(localizationGroup);
    m_smoothingSpin->setRange(0.0, 1.0);
    m_smoothingSpin->setSingleStep(0.05);
    localizationLayout->addRow(QStringLiteral("分析窗长（采样点）"), m_windowSizeCombo);
    localizationLayout->addRow(QStringLiteral("声速"), m_soundSpeedSpin);
    localizationLayout->addRow(QStringLiteral("平滑系数"), m_smoothingSpin);
    localizationLayout->addRow(
        QStringLiteral("空间精度"),
        m_spatialResolutionModeCombo);
    localizationLayout->addRow(QStringLiteral("热力图透明度"), m_heatmapOpacitySpin);
    localizationLayout->addRow(
        QStringLiteral("热力聚焦强度"),
        m_heatmapFocusSpin);
    localizationLayout->addRow(QStringLiteral("方向网格宽度"), m_heatmapGridColumnsSpin);
    localizationLayout->addRow(QStringLiteral("方向网格高度"), m_heatmapGridRowsSpin);
    localizationLayout->addRow(QStringLiteral("更新周期"), m_updateIntervalSpin);
    auto *confidenceLabel = new QLabel(
        QStringLiteral("可信判定阈值"), localizationGroup);
    confidenceLabel->setObjectName(
        QStringLiteral("liveLocalizationConfidenceLabel"));
    confidenceLabel->setBuddy(m_confidenceSpin);
    localizationLayout->addRow(confidenceLabel, m_confidenceSpin);
    localizationLayout->addRow(
        m_neuralPeakEnhancementCheck);
    localizationLayout->addRow(
        QStringLiteral("神经锐化强度"),
        m_neuralPeakEnhancementStrengthSpin);
    realtimePanelLayout->addWidget(localizationGroup);
    realtimePanelLayout->addStretch();
    realtimeTab->setWidget(realtimePanel);

    auto *cameraGroup = new QGroupBox(calibrationTab);
    cameraGroup->setAccessibleName(tr("视频视角参数"));
    auto *cameraLayout = new QFormLayout(cameraGroup);
    cameraLayout->setRowWrapPolicy(QFormLayout::WrapLongRows);
    m_centerAzimuthSpin = angleSpin(
        cameraGroup, QStringLiteral("liveCameraCenterAzimuthSpin"), -180.0, 180.0);
    m_centerElevationSpin = angleSpin(
        cameraGroup, QStringLiteral("liveCameraCenterElevationSpin"), -89.0, 89.0);
    m_horizontalFovSpin = angleSpin(
        cameraGroup, QStringLiteral("liveCameraHorizontalFovSpin"), 1.1, 178.9);
    m_verticalFovSpin = angleSpin(
        cameraGroup, QStringLiteral("liveCameraVerticalFovSpin"), 1.1, 178.9);
    m_rollSpin = angleSpin(
        cameraGroup, QStringLiteral("liveCameraRollSpin"), -180.0, 180.0);
    cameraLayout->addRow(QStringLiteral("中心方位角"), m_centerAzimuthSpin);
    cameraLayout->addRow(QStringLiteral("中心俯仰角"), m_centerElevationSpin);
    cameraLayout->addRow(QStringLiteral("水平视场角"), m_horizontalFovSpin);
    cameraLayout->addRow(QStringLiteral("垂直视场角"), m_verticalFovSpin);
    cameraLayout->addRow(QStringLiteral("滚转角"), m_rollSpin);
    auto *restoreRow = new QHBoxLayout;
    m_restoreSavedButton = new QPushButton(QStringLiteral("还原本次调整"), cameraGroup);
    m_restoreSavedButton->setObjectName(QStringLiteral("restoreCameraAdjustmentsButton"));
    m_restoreSavedButton->setToolTip(QStringLiteral("还原到打开工作台、载入文件或完成四点校准时的视角。"));
    m_restoreDefaultsButton = new QPushButton(QStringLiteral("恢复默认"), cameraGroup);
    restoreRow->addWidget(m_restoreSavedButton);
    restoreRow->addWidget(m_restoreDefaultsButton);
    cameraLayout->addRow(restoreRow);
    calibrationTabLayout->addWidget(cameraGroup);

    auto *calibrationGroup = new QGroupBox(calibrationTab);
    calibrationGroup->setAccessibleName(tr("四点视频校准"));
    auto *calibrationLayout = new QVBoxLayout(calibrationGroup);
    auto *calibrationButtons = new QHBoxLayout;
    m_startCalibrationButton = new QPushButton(QStringLiteral("开始四点校准"),
                                               calibrationGroup);
    m_startCalibrationButton->setObjectName(
        QStringLiteral("startFourPointCalibrationButton"));
    m_startCalibrationButton->setEnabled(false);
    m_startCalibrationButton->setToolTip(QStringLiteral("收到视频后，可在画面中依次标记四个稳定声源位置。"));
    m_cancelCalibrationButton = new QPushButton(QStringLiteral("取消"),
                                                calibrationGroup);
    m_cancelCalibrationButton->setObjectName(
        QStringLiteral("cancelFourPointCalibrationButton"));
    m_clearCalibrationButton = new QPushButton(QStringLiteral("清除"),
                                               calibrationGroup);
    m_clearCalibrationButton->setObjectName(
        QStringLiteral("clearVideoCalibrationButton"));
    m_cancelCalibrationButton->setEnabled(false);
    calibrationButtons->addWidget(m_startCalibrationButton);
    calibrationButtons->addWidget(m_cancelCalibrationButton);
    m_undoCalibrationButton = new QPushButton(QStringLiteral("撤销上一点"),
                                              calibrationGroup);
    m_undoCalibrationButton->setObjectName(
        QStringLiteral("undoCalibrationPointButton"));
    m_undoCalibrationButton->setEnabled(false);
    auto *editPoints = new QHBoxLayout;
    editPoints->addWidget(m_undoCalibrationButton);
    editPoints->addWidget(m_clearCalibrationButton);
    m_showCalibrationOverlayCheck = new QCheckBox(QStringLiteral("显示已完成校准点"),
                                                  calibrationGroup);
    m_showCalibrationOverlayCheck->setObjectName(
        QStringLiteral("showCalibrationOverlayCheck"));
    m_calibrationSamplesTable = new QTableWidget(4, 7, calibrationGroup);
    m_calibrationSamplesTable->setObjectName(
        QStringLiteral("calibrationSamplesTable"));
    m_calibrationSamplesTable->setHorizontalHeaderLabels({
        QStringLiteral("点位"), QStringLiteral("方位角"), QStringLiteral("俯仰角"),
        QStringLiteral("置信度"), QStringLiteral("角波动"),
        QStringLiteral("视频 X"), QStringLiteral("视频 Y"),
    });
    m_calibrationSamplesTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_calibrationSamplesTable->setSelectionMode(QAbstractItemView::NoSelection);
    m_calibrationSamplesTable->verticalHeader()->setVisible(false);
    m_calibrationSamplesTable->horizontalHeader()->setSectionResizeMode(
        QHeaderView::ResizeToContents);
    m_calibrationSamplesTable->setVerticalScrollBarPolicy(
        Qt::ScrollBarAlwaysOff);
    m_calibrationSamplesTable->setHorizontalScrollBarPolicy(
        Qt::ScrollBarAsNeeded);
    updateCalibrationTableHeight();
    m_exportCalibrationButton = new QPushButton(QStringLiteral("保存文件"),
                                                calibrationGroup);
    m_exportCalibrationButton->setObjectName(
        QStringLiteral("exportVideoCalibrationButton"));
    m_importCalibrationButton = new QPushButton(QStringLiteral("载入文件"),
                                                calibrationGroup);
    m_importCalibrationButton->setObjectName(
        QStringLiteral("importVideoCalibrationButton"));
    auto *profileButtons = new QHBoxLayout;
    profileButtons->addWidget(m_exportCalibrationButton);
    profileButtons->addWidget(m_importCalibrationButton);
    m_progressLabel = new QLabel(QStringLiteral("尚未开始校准"), calibrationGroup);
    m_progressLabel->setObjectName(QStringLiteral("liveCalibrationProgressLabel"));
    m_progressLabel->setWordWrap(true);
    m_rmsLabel = new QLabel(QStringLiteral("RMS 误差：--"), calibrationGroup);
    m_rmsLabel->setObjectName(QStringLiteral("liveCalibrationRmsLabel"));
    calibrationLayout->addLayout(calibrationButtons);
    calibrationLayout->addLayout(editPoints);
    calibrationLayout->addWidget(m_showCalibrationOverlayCheck);
    calibrationLayout->addWidget(m_calibrationSamplesTable);
    calibrationLayout->addLayout(profileButtons);
    calibrationLayout->addWidget(m_progressLabel);
    calibrationLayout->addWidget(m_rmsLabel);
    calibrationTabLayout->addWidget(calibrationGroup, 1);
    controlTabs->addTab(
        realtimeTab, QStringLiteral("实时定位"));
    auto *calibrationScroll = new QScrollArea(controlTabs);
    calibrationScroll->setObjectName(QStringLiteral("liveLocalizationCalibrationTab"));
    calibrationScroll->setFrameShape(QFrame::NoFrame);
    calibrationScroll->setWidgetResizable(true);
    calibrationScroll->setWidget(calibrationTab);
    m_calibrationPanel = calibrationScroll;
    m_calibrationPanel->installEventFilter(this);
    controlTabs->addTab(calibrationScroll, QStringLiteral("视角校准"));
    m_resultLabel = new QLabel(QStringLiteral("方位角 --　俯仰角 --"), realtimePanel);
    m_resultLabel->setWordWrap(true);
    m_statusLabel = new QLabel(QStringLiteral("等待音视频"), this);
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setVisible(false);
    root->addWidget(m_statusLabel);
    realtimePanelLayout->insertWidget(1, m_resultLabel);
    for (auto *spin : controlTabs->findChildren<QAbstractSpinBox *>()) {
        spin->setKeyboardTracking(false);
        spin->installEventFilter(this);
    }
    for (auto *combo : controlTabs->findChildren<QComboBox *>()) {
        combo->installEventFilter(this);
    }
    root->setAlignment(Qt::AlignTop);
}

void LiveLocalizationPage::setDeveloperMode(bool enabled)
{
    m_developerMode = enabled;
    if (!enabled && m_calibrating) {
        cancelCalibration();
    }
    m_developerTabs->setVisible(enabled);
    m_statusLabel->setVisible(enabled);
    refreshCalibrationOverlay();
}

void LiveLocalizationPage::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (m_calibrationSamplesTable == nullptr) {
        return;
    }
    if (event->type() == QEvent::StyleChange
        || event->type() == QEvent::FontChange
        || event->type() == QEvent::ApplicationFontChange
        || event->type() == QEvent::Polish) {
        QTimer::singleShot(
            0, this,
            &LiveLocalizationPage::updateCalibrationTableHeight);
    }
}

bool LiveLocalizationPage::eventFilter(
    QObject *watched, QEvent *event)
{
    if (watched == m_calibrationPanel && m_calibrating
        && (event->type() == QEvent::Show || event->type() == QEvent::Hide)) {
        refreshCalibrationOverlay();
    }
    if (watched != m_calibrationPanel && event->type() == QEvent::Wheel) {
        event->ignore();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void LiveLocalizationPage::updateCalibrationTableHeight()
{
    if (m_calibrationSamplesTable == nullptr) {
        return;
    }
    m_calibrationSamplesTable->ensurePolished();
    m_calibrationSamplesTable->resizeRowsToContents();
    int rowsHeight = 0;
    for (int row = 0;
         row < m_calibrationSamplesTable->rowCount();
         ++row) {
        rowsHeight += m_calibrationSamplesTable->rowHeight(row);
    }
    const int headerHeight = std::max(
        m_calibrationSamplesTable->horizontalHeader()->height(),
        m_calibrationSamplesTable->horizontalHeader()
            ->sizeHint().height());
    const int requiredHeight = headerHeight + rowsHeight
        + m_calibrationSamplesTable->horizontalScrollBar()->sizeHint().height()
        + 2 * m_calibrationSamplesTable->frameWidth() + 2;
    if (m_calibrationSamplesTable->minimumHeight()
        != requiredHeight) {
        m_calibrationSamplesTable->setMinimumHeight(
            requiredHeight);
    }
}

void LiveLocalizationPage::connectUi()
{
    connect(m_enabledCheck, &QCheckBox::toggled, this, [this](bool enabled) {
        m_settings.enabled = enabled;
        emit configureWorkerRequested(m_settings);
        updateProcessingState();
        persistSettings();
    });
    connect(m_speedSlider, &QSlider::valueChanged, this, &LiveLocalizationPage::applySpeed);
    connect(m_speedSlider, &QSlider::sliderMoved, this, [this](int position) {
        const auto &profile = SpeedProfiles.at(position);
        m_speedName->setText(QString::fromUtf16(profile.name));
        m_speedDetails->setText(QStringLiteral("%1 × %2 网格 · 目标 %3 ms/次")
                                    .arg(profile.columns).arg(profile.rows).arg(profile.intervalMs));
    });
    connect(m_speedSlider, &QSlider::sliderReleased, this, [this] {
        applySpeed(m_speedSlider->sliderPosition());
    });
    auto updateAnalysis = [this] {
        m_settings.windowSamples = m_windowSizeCombo->currentData().toInt();
        m_settings.soundSpeedMetersPerSecond = m_soundSpeedSpin->value();
        m_settings.smoothingFactor = m_smoothingSpin->value();
        startNewProcessingEpoch();
        persistSettings();
        emit configureWorkerRequested(m_settings);
    };
    connect(m_windowSizeCombo, &QComboBox::currentIndexChanged, this, updateAnalysis);
    connect(m_soundSpeedSpin, &QDoubleSpinBox::valueChanged, this, updateAnalysis);
    connect(m_smoothingSpin, &QDoubleSpinBox::valueChanged, this, updateAnalysis);
    connect(m_spatialResolutionModeCombo,
            &QComboBox::currentIndexChanged,
            this, [this](int index) {
        m_settings.spatialResolutionMode =
            static_cast<SpatialResolutionMode>(
                m_spatialResolutionModeCombo->itemData(
                    index).toInt());
        startNewProcessingEpoch();
        persistSettings();
        emit configureWorkerRequested(m_settings);
    });
    connect(
        m_neuralPeakEnhancementCheck,
        &QCheckBox::toggled,
        this,
        [this](bool enabled) {
        m_settings.neuralPeakEnhancementEnabled =
            enabled;
        m_neuralPeakEnhancementStrengthSpin
            ->setEnabled(enabled);
        startNewProcessingEpoch();
        persistSettings();
        emit configureWorkerRequested(m_settings);
    });
    connect(
        m_neuralPeakEnhancementStrengthSpin,
        &QDoubleSpinBox::valueChanged,
        this,
        [this](double value) {
        m_settings.neuralPeakEnhancementStrength =
            value;
        startNewProcessingEpoch();
        persistSettings();
        emit configureWorkerRequested(m_settings);
    });
    connect(m_heatmapOpacitySpin, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        m_settings.heatmapOpacity = value;
        m_view->setHeatmapOpacity(value);
        persistSettings();
    });
    connect(
        m_heatmapFocusSpin,
        &QDoubleSpinBox::valueChanged,
        this,
        [this](double value) {
        m_settings.heatmapFocusExponent = value;
        m_view->setHeatmapFocusExponent(value);
        persistSettings();
    });
    connect(m_heatmapGridColumnsSpin, &QSpinBox::valueChanged, this, [this](int value) {
        m_settings.heatmapGridColumns = value;
        rebuildSpatialGrid();
        persistSettings();
    });
    connect(m_heatmapGridRowsSpin, &QSpinBox::valueChanged, this, [this](int value) {
        m_settings.heatmapGridRows = value;
        rebuildSpatialGrid();
        persistSettings();
    });
    connect(m_updateIntervalSpin, &QSpinBox::valueChanged, this, [this](int value) {
        m_settings.updateIntervalMs = value;
        startNewProcessingEpoch();
        emit configureWorkerRequested(m_settings);
        persistSettings();
    });
    connect(m_confidenceSpin, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        m_settings.confidenceThreshold = value;
        startNewProcessingEpoch();
        emit configureWorkerRequested(m_settings);
        persistSettings();
    });
    auto bindCameraAngle = [this](QDoubleSpinBox *spin, double CameraViewSettings::*angle) {
        connect(spin, &QDoubleSpinBox::valueChanged, this,
                [this, angle](double value) {
                    CameraViewSettings camera = m_settings.camera;
                    camera.*angle = value;
                    updateCameraView(camera);
                });
        connect(spin, &QDoubleSpinBox::editingFinished, this, &LiveLocalizationPage::persistSettings);
    };
    bindCameraAngle(m_centerAzimuthSpin, &CameraViewSettings::centerAzimuthDegrees);
    bindCameraAngle(m_centerElevationSpin, &CameraViewSettings::centerElevationDegrees);
    bindCameraAngle(m_horizontalFovSpin, &CameraViewSettings::horizontalFovDegrees);
    bindCameraAngle(m_verticalFovSpin, &CameraViewSettings::verticalFovDegrees);
    bindCameraAngle(m_rollSpin, &CameraViewSettings::rollDegrees);
    connect(m_startCalibrationButton, &QPushButton::clicked,
            this, &LiveLocalizationPage::startCalibration);
    connect(m_cancelCalibrationButton, &QPushButton::clicked,
            this, &LiveLocalizationPage::cancelCalibration);
    connect(m_view, &LiveLocalizationView::calibrationCancelRequested, this, [this] {
        cancelCalibration();
        m_startCalibrationButton->setFocus(Qt::ShortcutFocusReason);
    });
    connect(m_undoCalibrationButton, &QPushButton::clicked,
            this, &LiveLocalizationPage::undoLastCalibrationPoint);
    connect(m_clearCalibrationButton, &QPushButton::clicked,
            this, &LiveLocalizationPage::clearCalibration);
    connect(m_showCalibrationOverlayCheck, &QCheckBox::toggled,
            this, [this](bool visible) {
                m_settings.showCalibrationOverlay = visible;
                persistSettings();
                refreshCalibrationOverlay();
            });
    connect(m_exportCalibrationButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(
            this, QStringLiteral("保存视频校准"),
            QStringLiteral("video-calibration.json"),
            QStringLiteral("JSON 校准文件 (*.json)"));
        if (path.isEmpty()) {
            return;
        }
        QString error;
        m_progressLabel->setText(saveCalibrationProfile(path, &error)
            ? QStringLiteral("校准文件已保存：%1").arg(path)
            : QStringLiteral("保存校准文件失败：%1").arg(error));
    });
    connect(m_importCalibrationButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, QStringLiteral("载入视频校准"), {},
            QStringLiteral("JSON 校准文件 (*.json)"));
        if (path.isEmpty()) {
            return;
        }
        QString error;
        m_progressLabel->setText(loadCalibrationProfile(path, &error)
            ? QStringLiteral("校准文件已载入：%1").arg(path)
            : QStringLiteral("载入校准文件失败：%1").arg(error));
    });
    connect(m_restoreSavedButton, &QPushButton::clicked, this, [this] {
        applyCameraToUi(m_savedCamera);
        updateCameraView(m_savedCamera);
        persistSettings();
    });
    connect(m_restoreDefaultsButton, &QPushButton::clicked, this, [this] {
        applyCameraToUi(CameraViewSettings {});
        updateCameraView(CameraViewSettings {});
        persistSettings();
    });
    connect(m_view, &LiveLocalizationView::calibrationPointClicked,
            this, [this](const QPointF &point) {
                if (!m_calibrating) {
                    return;
                }
                if (m_workingSamples.size() >= 4) {
                    m_progressLabel->setText(
                        QStringLiteral("拟合未通过，请先撤销上一点再重新采样"));
                    return;
                }
                m_pendingCalibrationPoint = point;
                emit calibrationSampleRequested(++m_calibrationRequestId);
                m_progressLabel->setText(QStringLiteral("正在评估第 %1/4 点的声源稳定性…")
                                             .arg(m_workingSamples.size() + 1));
            });
}

void LiveLocalizationPage::restoreSettings()
{
    m_settings = m_settingsStore != nullptr
        ? m_settingsStore->liveLocalization() : LiveLocalizationSettings {};
    m_savedCamera = m_settings.camera;
    m_enabledCheck->setChecked(m_settings.enabled);
    if (!m_settings.enabled) {
        m_statusLabel->setText(tr("定位已关闭"));
    }
    m_settings.displayMode = QStringLiteral("heatmap");
    m_settings.locatorId = LiveLocalizationSettings{}.locatorId;
    m_windowSizeCombo->setCurrentIndex(m_windowSizeCombo->findData(m_settings.windowSamples));
    m_soundSpeedSpin->setValue(m_settings.soundSpeedMetersPerSecond);
    m_smoothingSpin->setValue(m_settings.smoothingFactor);
    m_spatialResolutionModeCombo->setCurrentIndex(
        std::max(0, m_spatialResolutionModeCombo->findData(
            static_cast<int>(
                m_settings.spatialResolutionMode))));
    m_heatmapOpacitySpin->setValue(m_settings.heatmapOpacity);
    m_heatmapFocusSpin->setValue(
        m_settings.heatmapFocusExponent);
    m_neuralPeakEnhancementCheck->setChecked(
        m_settings.neuralPeakEnhancementEnabled);
    m_neuralPeakEnhancementStrengthSpin->setValue(
        m_settings.neuralPeakEnhancementStrength);
    m_neuralPeakEnhancementStrengthSpin->setEnabled(
        m_settings.neuralPeakEnhancementEnabled);
    m_heatmapGridColumnsSpin->setValue(m_settings.heatmapGridColumns);
    m_heatmapGridRowsSpin->setValue(m_settings.heatmapGridRows);
    m_updateIntervalSpin->setValue(m_settings.updateIntervalMs);
    refreshSpeed();
    m_confidenceSpin->setValue(m_settings.confidenceThreshold);
    m_showCalibrationOverlayCheck->setChecked(m_settings.showCalibrationOverlay);
    applyCameraToUi(m_settings.camera);
    m_view->setCameraView(m_settings.camera);
    m_view->setDisplayMode(m_settings.displayMode);
    m_view->setHeatmapOpacity(m_settings.heatmapOpacity);
    m_view->setHeatmapFocusExponent(
        m_settings.heatmapFocusExponent);
    m_rmsLabel->setText(m_settings.calibrationSamples.size() == 4
        ? QStringLiteral("RMS 误差：%1 px").arg(m_settings.calibrationRmsPixels, 0, 'f', 1)
        : QStringLiteral("RMS 误差：--"));
    refreshCalibrationDetails();
    refreshCalibrationOverlay();
}

void LiveLocalizationPage::persistSettings()
{
    if (m_settingsStore != nullptr) {
        m_settingsStore->saveLiveLocalization(m_settings);
    }
}

void LiveLocalizationPage::applySpeed(int position)
{
    const auto &profile = SpeedProfiles.at(position);
    if (!matchesSpeed(m_settings, profile)) {
        const QSignalBlocker interval(m_updateIntervalSpin), columns(m_heatmapGridColumnsSpin),
            rows(m_heatmapGridRowsSpin), window(m_windowSizeCombo);
        m_settings.updateIntervalMs = profile.intervalMs;
        m_settings.heatmapGridColumns = profile.columns;
        m_settings.heatmapGridRows = profile.rows;
        m_settings.windowSamples = profile.window;
        m_updateIntervalSpin->setValue(profile.intervalMs);
        m_heatmapGridColumnsSpin->setValue(profile.columns);
        m_heatmapGridRowsSpin->setValue(profile.rows);
        m_windowSizeCombo->setCurrentIndex(m_windowSizeCombo->findData(profile.window));
        emit configureWorkerRequested(m_settings);
        startNewProcessingEpoch();
        persistSettings();
    }
    refreshSpeed();
}

void LiveLocalizationPage::refreshSpeed()
{
    const auto closest = std::min_element(SpeedProfiles.begin(), SpeedProfiles.end(),
        [this](const SpeedProfile &a, const SpeedProfile &b) {
            return std::abs(a.intervalMs - m_settings.updateIntervalMs)
                < std::abs(b.intervalMs - m_settings.updateIntervalMs);
        });
    const QSignalBlocker slider(m_speedSlider);
    m_speedSlider->setValue(static_cast<int>(closest - SpeedProfiles.begin()));
    m_speedName->setText(matchesSpeed(m_settings, *closest) ? QString::fromUtf16(closest->name)
                                                           : QStringLiteral("自定义"));
    updateSpeedTiming();
}

void LiveLocalizationPage::updateSpeedTiming()
{
    const QString grid = QStringLiteral("%1 × %2 网格").arg(m_settings.heatmapGridColumns).arg(m_settings.heatmapGridRows);
    const QString timing = m_lastComputeMs < 0
        ? QStringLiteral("目标 %1 ms/次").arg(m_settings.updateIntervalMs)
        : QStringLiteral("计算 %1 ms").arg(m_lastComputeMs);
    m_speedDetails->setText(QStringLiteral("%1 · %2").arg(grid, timing));
    const QString description = QStringLiteral("分析窗 %1 点（%2 ms），目标周期 %3 ms，当前调度间隔 %4 ms。")
        .arg(m_settings.windowSamples)
        .arg(1000.0 * m_settings.windowSamples / AudioFrameDecoder::DefaultSampleRate, 0, 'f', 1)
        .arg(m_settings.updateIntervalMs)
        .arg(std::max<qint64>(m_settings.updateIntervalMs, m_scheduledIntervalMs));
    m_speedDetails->setToolTip(description);
    m_speedSlider->setAccessibleDescription(m_speedName->text() + QStringLiteral("。") + description);
}

void LiveLocalizationPage::applyCameraToUi(const CameraViewSettings &camera)
{
    const QSignalBlocker a(m_centerAzimuthSpin);
    const QSignalBlocker b(m_centerElevationSpin);
    const QSignalBlocker c(m_horizontalFovSpin);
    const QSignalBlocker d(m_verticalFovSpin);
    const QSignalBlocker e(m_rollSpin);
    m_centerAzimuthSpin->setValue(camera.centerAzimuthDegrees);
    m_centerElevationSpin->setValue(camera.centerElevationDegrees);
    m_horizontalFovSpin->setValue(camera.horizontalFovDegrees);
    m_verticalFovSpin->setValue(camera.verticalFovDegrees);
    m_rollSpin->setValue(camera.rollDegrees);
    m_restoreSavedButton->setEnabled(camera != m_savedCamera);
}

void LiveLocalizationPage::updateCameraView(const CameraViewSettings &camera)
{
    m_settings.camera = camera;
    m_restoreSavedButton->setEnabled(camera != m_savedCamera);
    m_view->setCameraView(m_settings.camera);
    rebuildSpatialGrid();
    refreshCalibrationOverlay();
}

void LiveLocalizationPage::startNewProcessingEpoch()
{
    m_view->setDirections({});
    m_view->setSpatialResponse({});
    m_resultLabel->setText(
        QStringLiteral("方位角 --　俯仰角 --"));
    rebuildSpatialGrid();
}

void LiveLocalizationPage::rebuildSpatialGrid()
{
    m_lastComputeMs = -1;
    m_scheduledIntervalMs = 0;
    refreshSpeed();
    const quint64 generation = ++m_gridGeneration;
    m_view->setExpectedSpatialResponseGeneration(generation);
    SpatialResponseGrid grid;
    if (m_videoFrame.isNull() || !m_settings.enabled) {
        emit spatialGridRequested(grid, generation);
        return;
    }
    grid.columns = m_settings.heatmapGridColumns;
    grid.rows = m_settings.heatmapGridRows;
    grid.directions.reserve(grid.columns * grid.rows);
    for (int row = 0; row < grid.rows; ++row) {
        for (int column = 0; column < grid.columns; ++column) {
            grid.directions.append(unprojectVideoPoint(
                {static_cast<double>(column + 0.5) / grid.columns,
                 static_cast<double>(row + 0.5) / grid.rows},
                m_settings.camera));
        }
    }
    emit spatialGridRequested(grid, generation);
}

void LiveLocalizationPage::startCalibration()
{
    if (!m_developerMode || !processingActive() || m_videoFrame.isNull() || m_calibrating) {
        return;
    }
    m_calibrating = true;
    m_workingSamples.clear();
    m_view->setDirections({});
    m_view->setSpatialResponse({});
    refreshCalibrationOverlay();
    m_startCalibrationButton->setEnabled(false);
    m_cancelCalibrationButton->setEnabled(true);
    m_undoCalibrationButton->setEnabled(false);
    m_view->setFocus(Qt::OtherFocusReason);
    refreshCalibrationDetails();
    m_progressLabel->setText(
        QStringLiteral("第 1/4 点：点击稳定声源，或用方向键移动准星后按回车。"));
}

void LiveLocalizationPage::cancelCalibration()
{
    m_calibrating = false;
    ++m_calibrationRequestId;
    m_workingSamples.clear();
    m_view->setCalibrationMode(false);
    m_startCalibrationButton->setEnabled(processingActive() && !m_videoFrame.isNull());
    m_cancelCalibrationButton->setEnabled(false);
    m_undoCalibrationButton->setEnabled(false);
    m_progressLabel->setText(QStringLiteral("校准已取消"));
    refreshCalibrationDetails();
    refreshCalibrationOverlay();
}

void LiveLocalizationPage::undoLastCalibrationPoint()
{
    if (!m_calibrating || m_workingSamples.isEmpty()) {
        return;
    }
    m_workingSamples.removeLast();
    ++m_calibrationRequestId;
    m_undoCalibrationButton->setEnabled(!m_workingSamples.isEmpty());
    m_progressLabel->setText(
        QStringLiteral("第 %1/4 点：保持声源稳定并点击视频中的声源位置")
            .arg(m_workingSamples.size() + 1));
    refreshCalibrationDetails();
    refreshCalibrationOverlay();
}

void LiveLocalizationPage::clearCalibration()
{
    cancelCalibration();
    m_settings.calibrationSamples.clear();
    m_settings.calibrationRmsPixels = 0.0;
    m_settings.calibrationReferenceVideoSize = {0, 0};
    m_settings.showCalibrationOverlay = false;
    {
        const QSignalBlocker blocker(m_showCalibrationOverlayCheck);
        m_showCalibrationOverlayCheck->setChecked(false);
    }
    m_settings.camera = CameraViewSettings {};
    m_savedCamera = m_settings.camera;
    applyCameraToUi(m_settings.camera);
    updateCameraView(m_settings.camera);
    persistSettings();
    m_rmsLabel->setText(QStringLiteral("RMS 误差：--"));
    m_progressLabel->setText(QStringLiteral("校准数据已清除"));
    refreshCalibrationDetails();
    refreshCalibrationOverlay();
}

void LiveLocalizationPage::acceptCalibrationDirection(
    quint64 requestId, bool valid, VideoCalibrationSample sample,
    const QString &message)
{
    if (!m_calibrating || requestId != m_calibrationRequestId) {
        return;
    }
    if (m_workingSamples.size() >= 4) {
        return;
    }
    if (!valid) {
        m_progressLabel->setText(QStringLiteral("点击被拒绝：%1，请重试第 %2/4 点")
                                     .arg(message)
                                     .arg(m_workingSamples.size() + 1));
        return;
    }
    sample.normalizedVideoPoint = m_pendingCalibrationPoint;
    for (const VideoCalibrationSample &existing : std::as_const(m_workingSamples)) {
        if (std::hypot(existing.direction.azimuthDegrees
                           - sample.direction.azimuthDegrees,
                       existing.direction.elevationDegrees
                           - sample.direction.elevationDegrees) < 2.0
            || QLineF(existing.normalizedVideoPoint,
                      sample.normalizedVideoPoint).length() < 0.02) {
            m_progressLabel->setText(
                QStringLiteral("点击被拒绝：与已有校准点过近，请移动声源"));
            return;
        }
    }
    m_workingSamples.append(sample);
    m_undoCalibrationButton->setEnabled(true);
    refreshCalibrationDetails();
    refreshCalibrationOverlay();
    if (m_workingSamples.size() == 4) {
        finishCalibration();
    } else {
        m_progressLabel->setText(
            QStringLiteral("第 %1/4 点：保持声源稳定并点击视频中的声源位置")
                .arg(m_workingSamples.size() + 1));
    }
}

void LiveLocalizationPage::finishCalibration()
{
    const CameraViewFitResult fitted =
        fitCameraView(m_workingSamples, m_settings.camera, m_videoFrame.size());
    if (!fitted.valid) {
        m_progressLabel->setText(QStringLiteral("校准失败：%1").arg(fitted.error));
        return;
    }
    m_calibrating = false;
    m_settings.camera = fitted.camera;
    m_settings.calibrationSamples = m_workingSamples;
    m_settings.calibrationRmsPixels = fitted.rmsPixels;
    m_settings.calibrationReferenceVideoSize = m_videoFrame.size();
    m_settings.showCalibrationOverlay = false;
    {
        const QSignalBlocker blocker(m_showCalibrationOverlayCheck);
        m_showCalibrationOverlayCheck->setChecked(false);
    }
    m_savedCamera = fitted.camera;
    applyCameraToUi(fitted.camera);
    m_view->setCameraView(fitted.camera);
    m_view->setCalibrationMode(false);
    m_startCalibrationButton->setEnabled(processingActive() && !m_videoFrame.isNull());
    m_cancelCalibrationButton->setEnabled(false);
    m_undoCalibrationButton->setEnabled(false);
    m_progressLabel->setText(QStringLiteral("四点校准完成"));
    m_rmsLabel->setText(
        QStringLiteral("RMS 误差：%1 px").arg(fitted.rmsPixels, 0, 'f', 1));
    persistSettings();
    rebuildSpatialGrid();
    refreshCalibrationDetails();
    refreshCalibrationOverlay();
}

void LiveLocalizationPage::refreshCalibrationOverlay()
{
    QVector<QPointF> predicted;
    QVector<VideoCalibrationSample> samples;
    const bool capturing = m_calibrating && m_developerMode && m_calibrationPanel->isVisible();
    m_view->setCalibrationMode(capturing);
    if (capturing) {
        samples = m_workingSamples;
    } else if (m_settings.enabled && !m_calibrating && m_developerMode && m_settings.showCalibrationOverlay) {
        samples = m_settings.calibrationSamples;
    }
    predicted.reserve(samples.size());
    for (const VideoCalibrationSample &sample : samples) {
        SoundSourceDirection direction;
        direction.azimuthDegrees = sample.direction.azimuthDegrees;
        direction.elevationDegrees = sample.direction.elevationDegrees;
        predicted.append(projectDirection(direction, m_settings.camera).normalizedPoint);
    }
    m_view->setCalibrationSamples(samples, predicted);
}

void LiveLocalizationPage::refreshCalibrationDetails()
{
    const QVector<VideoCalibrationSample> &samples = m_calibrating
        ? m_workingSamples : m_settings.calibrationSamples;
    for (int row = 0; row < 4; ++row) {
        const bool available = row < samples.size();
        const VideoCalibrationSample sample =
            available ? samples.at(row) : VideoCalibrationSample {};
        const QStringList values {
            QString::number(row + 1),
            available ? QString::number(sample.direction.azimuthDegrees, 'f', 1)
                      : QStringLiteral("--"),
            available ? QString::number(sample.direction.elevationDegrees, 'f', 1)
                      : QStringLiteral("--"),
            available ? QString::number(sample.confidence, 'f', 2)
                      : QStringLiteral("--"),
            available ? QString::number(sample.angularDeviationDegrees, 'f', 1)
                      : QStringLiteral("--"),
            available ? QString::number(sample.normalizedVideoPoint.x(), 'f', 4)
                      : QStringLiteral("--"),
            available ? QString::number(sample.normalizedVideoPoint.y(), 'f', 4)
                      : QStringLiteral("--"),
        };
        for (int column = 0; column < values.size(); ++column) {
            QTableWidgetItem *item = m_calibrationSamplesTable->item(row, column);
            if (!item) {
                item = new QTableWidgetItem;
                item->setTextAlignment(Qt::AlignCenter);
                m_calibrationSamplesTable->setItem(row, column, item);
            }
            item->setText(values.at(column));
        }
    }
}

} // namespace MicArray
