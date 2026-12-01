#include "ui/noisereductionpage.h"

#include "media/audioframedecoder.h"
#include "media/bandpassfilter.h"
#include "ui/coefficientpad.h"
#include "ui/livelocalizationpage.h"
#include "ui/noisereductionvideowidget.h"
#include "ui/powerspectrumwidget.h"
#include "ui/processingnodelistwidget.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace MicArray {
namespace {

void addNoiseSources(QComboBox *combo)
{
    combo->addItem(QStringLiteral("第一阵元"), static_cast<int>(NoiseSignalSource::FirstElement));
    combo->addItem(QStringLiteral("目标声源 A"), static_cast<int>(NoiseSignalSource::EnhancedA));
    combo->addItem(QStringLiteral("抑制方向 B1"), static_cast<int>(NoiseSignalSource::SuppressionB1));
    combo->addItem(QStringLiteral("抑制方向 B2"), static_cast<int>(NoiseSignalSource::SuppressionB2));
    combo->addItem(QStringLiteral("降噪输出"), static_cast<int>(NoiseSignalSource::Denoised));
}

void selectData(QComboBox *combo, int value)
{
    const int index = combo->findData(value);
    if (index >= 0) {
        combo->setCurrentIndex(index);
    }
}

} // namespace

NoiseReductionPage::NoiseReductionPage(AppSettings *settings, QWidget *parent)
    : QWidget(parent)
    , m_settingsStore(settings)
    , m_worker(new NoiseReductionWorker)
{
    setObjectName(QStringLiteral("noiseReductionPage"));
    buildUi();
    restoreSettings();
    connectUi();
    m_workerThread.setObjectName(QStringLiteral("NoiseReductionThread"));
    m_worker->moveToThread(&m_workerThread);
    connect(&m_workerThread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(this, &NoiseReductionPage::configureWorkerRequested,
            m_worker, &NoiseReductionWorker::configure);
    connect(this, &NoiseReductionPage::workerActiveRequested,
            m_worker, &NoiseReductionWorker::setActive);
    connect(this, &NoiseReductionPage::rawAudioFrameRequested,
            m_worker, &NoiseReductionWorker::processRawFrame);
    connect(m_worker, &NoiseReductionWorker::warningRaised,
            this, &NoiseReductionPage::warningRaised);
    connect(m_worker, &NoiseReductionWorker::frameConsumed, this, [this] {
        m_pendingAudioFrames = std::max(0, m_pendingAudioFrames - 1);
    });
    connect(m_worker, &NoiseReductionWorker::plotFrameReady, this,
            [this](const NoiseReductionPlotFrame &frame) {
        if (m_active && m_streamGeneration == frame.streamGeneration
            && frame.first.source == m_settings.monitorSource) {
            m_spectrum->setSpectrum(noiseSignalSourceName(frame.first.source),
                                    frame.first.spectrumDbfs, frame.sampleRate);
        }
    });
    m_workerThread.start();
    configure(false);
}

NoiseReductionPage::~NoiseReductionPage()
{
    QMetaObject::invokeMethod(m_worker, &NoiseReductionWorker::shutdown, Qt::BlockingQueuedConnection);
    m_workerThread.quit();
    m_workerThread.wait();
}

void NoiseReductionPage::setActive(bool active)
{
    if (m_active == active) {
        return;
    }
    m_active = active;
    advanceStreamGeneration();
    if (!active) {
        m_spectrum->clear();
        setVideoFrame({}, 0, 0);
    }
    m_localization->setActive(active);
    emit workerActiveRequested(active);
}

void NoiseReductionPage::setDeveloperMode(bool enabled)
{
    if (!enabled && m_controlTabs->currentWidget() == m_developerPanel) {
        m_controlTabs->setCurrentIndex(1);
    }
    m_controlTabs->setTabVisible(m_controlTabs->indexOf(m_developerPanel), enabled);
    m_localization->setDeveloperMode(enabled);
}

void NoiseReductionPage::advanceStreamGeneration()
{
    const quint64 generation = ++m_streamGeneration;
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, generation] {
        worker->setStreamGeneration(generation);
    });
}

void NoiseReductionPage::setMonitorPaused(bool paused)
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, paused] {
        worker->setMonitorPaused(paused);
    }, Qt::QueuedConnection);
}

void NoiseReductionPage::finishMonitorStream()
{
    QMetaObject::invokeMethod(m_worker, &NoiseReductionWorker::finishMonitorStream, Qt::QueuedConnection);
}

void NoiseReductionPage::setEmptyVideoText(const QString &text)
{
    m_videoView->setEmptyVideoText(text);
}

void NoiseReductionPage::setVideoFrame(const QImage &image, quint32 seconds, quint32 micros)
{
    m_localization->setVideoFrame(image, seconds, micros);
}

bool NoiseReductionPage::canAcceptAudioFrame() const
{
    return m_active && m_pendingAudioFrames < MaximumPendingFrames
        && m_localization->canAcceptAudioFrame();
}

void NoiseReductionPage::submitRawAudioFrame(const QByteArray &payload, quint32 seconds, quint32 micros)
{
    if (!m_active) {
        return;
    }
    m_localization->submitAdjustedAudioFrame(payload, seconds, micros);
    if (m_pendingAudioFrames >= MaximumPendingFrames) {
        ++m_droppedAudioFrames;
        return;
    }
    ++m_pendingAudioFrames;
    ++m_submittedAudioFrames;
    emit rawAudioFrameRequested(payload, seconds, micros);
}

void NoiseReductionPage::buildUi()
{
    auto *root = new QHBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(14);
    auto *sidebar = new QWidget(this);
    sidebar->setMinimumWidth(260);
    sidebar->setMaximumWidth(390);
    auto *left = new QVBoxLayout(sidebar);
    left->setContentsMargins(0, 0, 0, 0);
    left->setSpacing(12);
    m_connectionSlot = new QWidget(sidebar);
    auto *connectionLayout = new QVBoxLayout(m_connectionSlot);
    connectionLayout->setContentsMargins(0, 0, 0, 0);
    left->addWidget(m_connectionSlot);
    m_controlTabs = new QTabWidget(sidebar);
    m_controlTabs->setObjectName(QStringLiteral("functionTabs"));
    m_controlTabs->setUsesScrollButtons(true);
    left->addWidget(m_controlTabs, 1);
    root->addWidget(sidebar, 1);

    auto *right = new QVBoxLayout;
    right->setSpacing(12);
    m_videoView = new NoiseReductionVideoWidget(this);
    m_videoView->setProjectionMode(NoiseDirectionProjectionMode::CalibratedPinhole);
    right->addWidget(m_videoView, 1);
    auto *monitor = new QFrame(this);
    monitor->setProperty("panel", true);
    auto *monitorLayout = new QVBoxLayout(monitor);
    monitorLayout->setContentsMargins(12, 8, 12, 8);
    monitorLayout->setSpacing(6);
    auto *monitorRow = new QHBoxLayout;
    auto *monitorLabel = new QLabel(QStringLiteral("监听频谱"), monitor);
    m_monitorSourceCombo = new QComboBox(monitor);
    m_monitorSourceCombo->setObjectName(QStringLiteral("monitorSourceCombo"));
    m_monitorSourceCombo->setAccessibleName(QStringLiteral("监听源"));
    addNoiseSources(m_monitorSourceCombo);
    monitorLabel->setBuddy(m_monitorSourceCombo);
    monitorRow->addWidget(monitorLabel);
    monitorRow->addStretch();
    m_monitorEnabledCheck = new QCheckBox(QStringLiteral("监听"), monitor);
    m_monitorEnabledCheck->setAccessibleName(QStringLiteral("播放监听音频"));
    monitorRow->addWidget(m_monitorEnabledCheck);
    monitorRow->addWidget(m_monitorSourceCombo);
    monitorLayout->addLayout(monitorRow);
    m_spectrum = new PowerSpectrumWidget(monitor);
    m_spectrum->setObjectName(QStringLiteral("monitorSpectrum"));
    m_spectrum->setAccessibleName(QStringLiteral("所选监听源的频谱"));
    m_spectrum->setFixedHeight(108);
    monitorLayout->addWidget(m_spectrum);
    right->addWidget(monitor);
    root->addLayout(right, 3);

    m_sourcePage = new QWidget(m_controlTabs);
    new QVBoxLayout(m_sourcePage);
    auto *sourceScroll = new QScrollArea(m_controlTabs);
    sourceScroll->setFrameShape(QFrame::NoFrame);
    sourceScroll->setWidgetResizable(true);
    sourceScroll->setWidget(m_sourcePage);
    m_controlTabs->addTab(sourceScroll, QStringLiteral("源选择"));

    auto *noise = new QWidget(m_controlTabs);
    auto *noiseLayout = new QVBoxLayout(noise);
    noiseLayout->setContentsMargins(14, 16, 14, 12);
    noiseLayout->setSpacing(10);
    auto *coeffHeader = new QHBoxLayout;
    coeffHeader->addWidget(new QLabel(QStringLiteral("双点抑制"), noise));
    coeffHeader->addStretch();
    m_coefficientValues = new QLabel(noise);
    coeffHeader->addWidget(m_coefficientValues);
    noiseLayout->addLayout(coeffHeader);
    m_pad = new CoefficientPad(noise);
    m_pad->setMaximumHeight(205);
    noiseLayout->addWidget(m_pad);
    auto *direction = new QLabel(QStringLiteral("视频标记"), noise);
    m_directionSelectionCombo = new QComboBox(noise);
    m_directionSelectionCombo->setObjectName(QStringLiteral("directionTargetCombo"));
    m_directionSelectionCombo->addItem(QStringLiteral("A　目标声源"), static_cast<int>(NoiseDirectionSelection::EnhancedA));
    m_directionSelectionCombo->addItem(QStringLiteral("B1　抑制方向"), static_cast<int>(NoiseDirectionSelection::SuppressionB1));
    m_directionSelectionCombo->addItem(QStringLiteral("B2　抑制方向"), static_cast<int>(NoiseDirectionSelection::SuppressionB2));
    direction->setBuddy(m_directionSelectionCombo);
    auto *directions = new QFormLayout;
    directions->addRow(direction, m_directionSelectionCombo);
    noiseLayout->addLayout(directions);
    auto *hint = new QLabel(QStringLiteral("点击视频放置标记，拖动或用方向键微调。"), noise);
    hint->setWordWrap(true);
    noiseLayout->addWidget(hint);
    noiseLayout->addStretch();
    auto *noiseScroll = new QScrollArea(m_controlTabs);
    noiseScroll->setFrameShape(QFrame::NoFrame);
    noiseScroll->setWidgetResizable(true);
    noiseScroll->setWidget(noise);
    m_controlTabs->addTab(noiseScroll, QStringLiteral("降噪处理"));
    connect(m_controlTabs, &QTabWidget::currentChanged, this, [this, noiseScroll] {
        m_videoView->setMarkersVisible(m_controlTabs->currentWidget() == noiseScroll);
    });

    m_localization = new LiveLocalizationPage(m_settingsStore, m_videoView, m_controlTabs);
    m_controlTabs->addTab(m_localization, QStringLiteral("声源定位"));
    m_developerPanel = buildDeveloperPanel();
    m_controlTabs->addTab(m_developerPanel, QStringLiteral("处理参数"));
    m_controlTabs->setCurrentIndex(1);
    setDeveloperMode(false);
}

QWidget *NoiseReductionPage::buildDeveloperPanel()
{
    auto *scroll = new QScrollArea(m_controlTabs);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *panel = new QWidget(scroll);
    auto *layout = new QVBoxLayout(panel);
    m_processingNodeList = new ProcessingNodeListWidget(panel);
    layout->addWidget(m_processingNodeList);
    auto *moveRow = new QHBoxLayout;
    auto *moveUp = new QPushButton(QStringLiteral("上移"), panel);
    auto *moveDown = new QPushButton(QStringLiteral("下移"), panel);
    moveUp->setObjectName(QStringLiteral("moveProcessingNodeUpButton"));
    moveDown->setObjectName(QStringLiteral("moveProcessingNodeDownButton"));
    moveRow->addWidget(moveUp);
    moveRow->addWidget(moveDown);
    layout->addLayout(moveRow);
    auto setMoveAvailability = [this, moveUp, moveDown] {
        const int row = m_processingNodeList->currentRow();
        moveUp->setEnabled(row > 1);
        moveDown->setEnabled(row > 0 && row < m_processingNodeList->count() - 1);
    };
    connect(m_processingNodeList, &QListWidget::currentRowChanged, this, setMoveAvailability);
    setMoveAvailability();
    auto moveNode = [this](int offset) {
        const int from = m_processingNodeList->currentRow() - 1;
        auto order = m_processingNodeList->postProcessingOrder();
        if (from < 0 || from + offset < 0 || from + offset >= order.size()) {
            return;
        }
        order.move(from, from + offset);
        m_processingNodeList->setPostProcessingOrder(order);
        applyDeveloperSettings();
    };
    connect(moveUp, &QPushButton::clicked, this, [moveNode] { moveNode(-1); });
    connect(moveDown, &QPushButton::clicked, this, [moveNode] { moveNode(1); });
    m_nodeParameterStack = new QStackedWidget(panel);
    m_nodeParameterStack->addWidget(new QLabel(QStringLiteral("请在降噪处理页调整双点系数。"), panel));
    layout->addWidget(m_nodeParameterStack);
    auto *bandPassGroup =
        new QGroupBox(QStringLiteral("输出带通滤波"), panel);
    bandPassGroup->setObjectName(
        QStringLiteral("noiseReductionBandPassParameters"));
    auto *bandPassLayout = new QFormLayout(bandPassGroup);
    m_bandPassEnabledCheck =
        new QCheckBox(QStringLiteral("启用带通滤波"), bandPassGroup);
    m_bandPassEnabledCheck->setObjectName(
        QStringLiteral("noiseReductionBandPassEnabledCheck"));
    m_bandPassPresetCombo = new QComboBox(bandPassGroup);
    m_bandPassPresetCombo->setObjectName(
        QStringLiteral("noiseReductionBandPassPresetCombo"));
    m_bandPassPresetCombo->addItem(
        QStringLiteral("人声（100–8000 Hz）"),
        static_cast<int>(BandPassPreset::Voice));
    m_bandPassPresetCombo->addItem(
        QStringLiteral("音乐（40–16000 Hz）"),
        static_cast<int>(BandPassPreset::Music));
    m_bandPassPresetCombo->addItem(
        QStringLiteral("自定义"),
        static_cast<int>(BandPassPreset::Custom));
    m_bandPassLowSpin = new QDoubleSpinBox(bandPassGroup);
    m_bandPassLowSpin->setObjectName(
        QStringLiteral("noiseReductionBandPassLowSpin"));
    m_bandPassLowSpin->setDecimals(0);
    m_bandPassLowSpin->setSingleStep(10.0);
    m_bandPassLowSpin->setSuffix(QStringLiteral(" Hz"));
    m_bandPassHighSpin = new QDoubleSpinBox(bandPassGroup);
    m_bandPassHighSpin->setObjectName(
        QStringLiteral("noiseReductionBandPassHighSpin"));
    m_bandPassHighSpin->setDecimals(0);
    m_bandPassHighSpin->setSingleStep(100.0);
    m_bandPassHighSpin->setSuffix(QStringLiteral(" Hz"));
    bandPassLayout->addRow(m_bandPassEnabledCheck);
    bandPassLayout->addRow(QStringLiteral("参数预设"),
                           m_bandPassPresetCombo);
    bandPassLayout->addRow(QStringLiteral("下限频率"),
                           m_bandPassLowSpin);
    bandPassLayout->addRow(QStringLiteral("上限频率"),
                           m_bandPassHighSpin);
    m_nodeParameterStack->addWidget(bandPassGroup);

    auto *logMmseGroup =
        new QGroupBox(QStringLiteral("LogMMSE 降噪"), panel);
    logMmseGroup->setObjectName(
        QStringLiteral("noiseReductionLogMmseParameters"));
    auto *logMmseLayout = new QFormLayout(logMmseGroup);
    m_logMmseEnabledCheck =
        new QCheckBox(QStringLiteral("启用 LogMMSE"), logMmseGroup);
    m_logMmseEnabledCheck->setObjectName(
        QStringLiteral("noiseReductionLogMmseEnabledCheck"));
    m_logMmseFftSizeCombo = new QComboBox(logMmseGroup);
    m_logMmseFftSizeCombo->setObjectName(
        QStringLiteral("noiseReductionLogMmseFftSizeCombo"));
    for (int fftSize : {256, 512, 1024, 2048}) {
        m_logMmseFftSizeCombo->addItem(
            QString::number(fftSize), fftSize);
    }
    m_logMmseOverlapSpin = new QDoubleSpinBox(logMmseGroup);
    m_logMmseOverlapSpin->setObjectName(
        QStringLiteral("noiseReductionLogMmseOverlapSpin"));
    m_logMmseOverlapSpin->setRange(0.0, 0.875);
    m_logMmseOverlapSpin->setDecimals(3);
    m_logMmseOverlapSpin->setSingleStep(0.125);
    m_logMmsePriorSnrSpin = new QDoubleSpinBox(logMmseGroup);
    m_logMmsePriorSnrSpin->setObjectName(
        QStringLiteral("noiseReductionLogMmsePriorSnrSpin"));
    m_logMmsePriorSnrSpin->setRange(0.0, 0.999);
    m_logMmsePriorSnrSpin->setDecimals(3);
    m_logMmsePriorSnrSpin->setSingleStep(0.01);
    m_logMmseNoiseSmoothingSpin =
        new QDoubleSpinBox(logMmseGroup);
    m_logMmseNoiseSmoothingSpin->setObjectName(
        QStringLiteral("noiseReductionLogMmseNoiseSmoothingSpin"));
    m_logMmseNoiseSmoothingSpin->setRange(0.0, 0.999);
    m_logMmseNoiseSmoothingSpin->setDecimals(3);
    m_logMmseNoiseSmoothingSpin->setSingleStep(0.01);
    m_logMmseMinimumGainSpin =
        new QDoubleSpinBox(logMmseGroup);
    m_logMmseMinimumGainSpin->setObjectName(
        QStringLiteral("noiseReductionLogMmseMinimumGainSpin"));
    m_logMmseMinimumGainSpin->setRange(-80.0, 0.0);
    m_logMmseMinimumGainSpin->setDecimals(1);
    m_logMmseMinimumGainSpin->setSuffix(QStringLiteral(" dB"));
    logMmseLayout->addRow(m_logMmseEnabledCheck);
    logMmseLayout->addRow(QStringLiteral("FFT 点数"),
                          m_logMmseFftSizeCombo);
    logMmseLayout->addRow(QStringLiteral("重叠比例"),
                          m_logMmseOverlapSpin);
    logMmseLayout->addRow(QStringLiteral("先验 SNR 平滑"),
                          m_logMmsePriorSnrSpin);
    logMmseLayout->addRow(QStringLiteral("噪声功率平滑"),
                          m_logMmseNoiseSmoothingSpin);
    logMmseLayout->addRow(QStringLiteral("最小增益"),
                          m_logMmseMinimumGainSpin);
    m_nodeParameterStack->addWidget(logMmseGroup);

    auto *agcGroup =
        new QGroupBox(QStringLiteral("自动增益控制"), panel);
    agcGroup->setObjectName(
        QStringLiteral("noiseReductionAgcParameters"));
    auto *agcLayout = new QFormLayout(agcGroup);
    m_agcEnabledCheck =
        new QCheckBox(QStringLiteral("启用 AGC"), agcGroup);
    m_agcEnabledCheck->setObjectName(
        QStringLiteral("noiseReductionAgcEnabledCheck"));
    auto createAgcSpin = [agcGroup](
                             const QString &objectName,
                             double minimum,
                             double maximum,
                             const QString &suffix) {
        auto *spin = new QDoubleSpinBox(agcGroup);
        spin->setObjectName(objectName);
        spin->setRange(minimum, maximum);
        spin->setDecimals(1);
        spin->setSingleStep(1.0);
        spin->setSuffix(suffix);
        return spin;
    };
    m_agcTargetSpin = createAgcSpin(
        QStringLiteral("noiseReductionAgcTargetSpin"),
        -60.0, 0.0, QStringLiteral(" dBFS"));
    m_agcMaximumGainSpin = createAgcSpin(
        QStringLiteral("noiseReductionAgcMaximumGainSpin"),
        0.0, 60.0, QStringLiteral(" dB"));
    m_agcMaximumAttenuationSpin = createAgcSpin(
        QStringLiteral("noiseReductionAgcMaximumAttenuationSpin"),
        -60.0, 0.0, QStringLiteral(" dB"));
    m_agcAttackSpin = createAgcSpin(
        QStringLiteral("noiseReductionAgcAttackSpin"),
        1.0, 1000.0, QStringLiteral(" ms"));
    m_agcReleaseSpin = createAgcSpin(
        QStringLiteral("noiseReductionAgcReleaseSpin"),
        1.0, 5000.0, QStringLiteral(" ms"));
    m_agcLimiterSpin = createAgcSpin(
        QStringLiteral("noiseReductionAgcLimiterSpin"),
        -20.0, 0.0, QStringLiteral(" dBFS"));
    agcLayout->addRow(m_agcEnabledCheck);
    agcLayout->addRow(QStringLiteral("目标电平"), m_agcTargetSpin);
    agcLayout->addRow(QStringLiteral("最大增益"),
                      m_agcMaximumGainSpin);
    agcLayout->addRow(QStringLiteral("最大衰减"),
                      m_agcMaximumAttenuationSpin);
    agcLayout->addRow(QStringLiteral("启动时间"), m_agcAttackSpin);
    agcLayout->addRow(QStringLiteral("释放时间"), m_agcReleaseSpin);
    agcLayout->addRow(QStringLiteral("限幅电平"), m_agcLimiterSpin);
    m_nodeParameterStack->addWidget(agcGroup);

    auto *monitorGroup = new QGroupBox(QStringLiteral("监听输出"), panel);
    auto *monitorLayout = new QFormLayout(monitorGroup);
    m_monitorGainSpin = new QDoubleSpinBox(monitorGroup);
    m_monitorGainSpin->setRange(-60.0, 48.0);
    m_monitorGainSpin->setSuffix(QStringLiteral(" dB"));
    m_monitorBufferSpin = new QSpinBox(monitorGroup);
    m_monitorBufferSpin->setRange(50, 1000);
    m_monitorBufferSpin->setSingleStep(50);
    m_monitorBufferSpin->setSuffix(QStringLiteral(" ms"));
    monitorLayout->addRow(QStringLiteral("增益"), m_monitorGainSpin);
    monitorLayout->addRow(QStringLiteral("缓冲"), m_monitorBufferSpin);
    layout->addWidget(monitorGroup);
    for (auto *form : panel->findChildren<QFormLayout *>()) {
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    }
    for (auto *spin : panel->findChildren<QAbstractSpinBox *>()) {
        spin->setKeyboardTracking(false);
        spin->installEventFilter(this);
    }
    for (auto *combo : panel->findChildren<QComboBox *>()) {
        combo->installEventFilter(this);
    }
    layout->addStretch();
    scroll->setWidget(panel);
    return scroll;
}

void NoiseReductionPage::restoreSettings()
{
    m_settings = m_settingsStore ? m_settingsStore->noiseReduction() : NoiseReductionSettings {};
    m_settings.enabled = true;
    m_settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    m_settings.reuseLocalizationVideoCalibration = true;
    m_settings.algorithm = NoiseReductionAlgorithm::FixedParameterWiener;
    m_settings.mode = NoiseReductionMode::TwoPoint;
    m_settings.mapping = {-180.0, 180.0, -90.0, 90.0};
    m_settings.showMarkers = true;
    if (!m_settingsStore || !m_settingsStore->hasSavedNoiseDirections()) {
        const auto left = m_videoView->unprojectVideoPointForCurrentMode({0.25, 0.5});
        const auto center = m_videoView->unprojectVideoPointForCurrentMode({0.5, 0.5});
        const auto right = m_videoView->unprojectVideoPointForCurrentMode({0.75, 0.5});
        m_settings.enhancedA = {center.azimuthDegrees, center.elevationDegrees};
        m_settings.suppressionB1 = {left.azimuthDegrees, left.elevationDegrees};
        m_settings.suppressionB2 = {right.azimuthDegrees, right.elevationDegrees};
    }
    m_settings.firstPlotSource = m_settings.monitorSource;
    m_settings.secondPlotSource = m_settings.monitorSource;
    m_pad->setCoefficients(m_settings.dualB1SuppressionCoefficient, m_settings.dualB2SuppressionCoefficient);
    refreshCoefficients();
    refreshDirectionMarkers();
    m_monitorEnabledCheck->setChecked(m_settings.monitorEnabled);
    selectData(m_monitorSourceCombo,
               static_cast<int>(m_settings.monitorSource));
    m_monitorGainSpin->setValue(m_settings.monitorGainDb);
    m_monitorBufferSpin->setValue(
        m_settings.monitorBufferMilliseconds);
    m_bandPassEnabledCheck->setChecked(m_settings.bandPass.enabled);
    setBandPassCutoffs(m_settings.bandPass.lowCutoffHz, m_settings.bandPass.highCutoffHz);
    auto &filter = m_settings.bandPass;
    filter.lowCutoffHz = m_bandPassLowSpin->value();
    filter.highCutoffHz = m_bandPassHighSpin->value();
    if ((filter.preset == BandPassPreset::Voice && (filter.lowCutoffHz != 100 || filter.highCutoffHz != 8000))
        || (filter.preset == BandPassPreset::Music && (filter.lowCutoffHz != 40 || filter.highCutoffHz != 16000))) {
        filter.preset = BandPassPreset::Custom;
    }
    selectData(m_bandPassPresetCombo, static_cast<int>(filter.preset));
    m_processingNodeList->setPostProcessingOrder(
        m_settings.postProcessingOrder);
    m_logMmseEnabledCheck->setChecked(
        m_settings.logMmse.enabled);
    selectData(m_logMmseFftSizeCombo,
               m_settings.logMmse.fftSize);
    m_logMmseOverlapSpin->setValue(
        m_settings.logMmse.overlapRatio);
    m_settings.logMmse.overlapRatio = m_logMmseOverlapSpin->value();
    m_logMmsePriorSnrSpin->setValue(
        m_settings.logMmse.priorSnrSmoothing);
    m_logMmseNoiseSmoothingSpin->setValue(
        m_settings.logMmse.noisePowerSmoothing);
    m_logMmseMinimumGainSpin->setValue(
        m_settings.logMmse.minimumGainDb);
    m_agcEnabledCheck->setChecked(
        m_settings.automaticGainControl.enabled);
    m_agcTargetSpin->setValue(
        m_settings.automaticGainControl.targetLevelDbfs);
    m_agcMaximumGainSpin->setValue(
        m_settings.automaticGainControl.maximumGainDb);
    m_agcMaximumAttenuationSpin->setValue(
        m_settings.automaticGainControl.maximumAttenuationDb);
    m_agcAttackSpin->setValue(
        m_settings.automaticGainControl.attackMilliseconds);
    m_agcReleaseSpin->setValue(
        m_settings.automaticGainControl.releaseMilliseconds);
    m_agcLimiterSpin->setValue(
        m_settings.automaticGainControl.limiterLevelDbfs);
    refreshNodeSummaries();
}

void NoiseReductionPage::connectUi()
{
    auto settingsChanged = [this] { applyDeveloperSettings(); };
    connect(m_monitorEnabledCheck, &QCheckBox::toggled, this, [this](bool enabled) {
        m_settings.monitorEnabled = enabled;
        configure();
    });
    connect(m_monitorSourceCombo, &QComboBox::currentIndexChanged, this, [this] {
        advanceStreamGeneration();
        m_settings.monitorSource = static_cast<NoiseSignalSource>(m_monitorSourceCombo->currentData().toInt());
        m_settings.firstPlotSource = m_settings.monitorSource;
        m_settings.secondPlotSource = m_settings.monitorSource;
        m_spectrum->clear();
        configure();
    });
    connect(m_monitorGainSpin, &QDoubleSpinBox::valueChanged, this, settingsChanged);
    connect(m_monitorBufferSpin, &QSpinBox::valueChanged, this, settingsChanged);
    connect(m_bandPassEnabledCheck, &QCheckBox::toggled,
            this, settingsChanged);
    connect(m_bandPassPresetCombo, &QComboBox::currentIndexChanged,
            this, [this] {
                const BandPassPreset preset =
                    static_cast<BandPassPreset>(
                        m_bandPassPresetCombo->currentData().toInt());
                if (preset == BandPassPreset::Voice
                    || preset == BandPassPreset::Music) {
                    setBandPassCutoffs(preset == BandPassPreset::Voice ? 100.0 : 40.0,
                                       preset == BandPassPreset::Voice ? 8000.0 : 16000.0);
                }
                applyDeveloperSettings();
            });
    auto customBandPassChanged = [this] {
        setBandPassCutoffs(m_bandPassLowSpin->value(), m_bandPassHighSpin->value());
        if (static_cast<BandPassPreset>(
                m_bandPassPresetCombo->currentData().toInt())
            != BandPassPreset::Custom) {
            const QSignalBlocker blocker(m_bandPassPresetCombo);
            selectData(m_bandPassPresetCombo,
                       static_cast<int>(BandPassPreset::Custom));
        }
        applyDeveloperSettings();
    };
    connect(m_bandPassLowSpin, &QDoubleSpinBox::valueChanged,
            this, customBandPassChanged);
    connect(m_bandPassHighSpin, &QDoubleSpinBox::valueChanged,
            this, customBandPassChanged);
    connect(m_processingNodeList, &ProcessingNodeListWidget::postProcessingOrderChanged, this, settingsChanged);
    connect(m_processingNodeList, &ProcessingNodeListWidget::currentNodeChanged, this, [this](int nodeId) {
        m_nodeParameterStack->setCurrentIndex(nodeId + 1);
    });
    connect(m_logMmseEnabledCheck, &QCheckBox::toggled,
            this, settingsChanged);
    connect(m_logMmseFftSizeCombo,
            &QComboBox::currentIndexChanged,
            this, settingsChanged);
    for (QDoubleSpinBox *spin : {
             m_logMmseOverlapSpin,
             m_logMmsePriorSnrSpin,
             m_logMmseNoiseSmoothingSpin,
             m_logMmseMinimumGainSpin,
             m_agcTargetSpin,
             m_agcMaximumGainSpin,
             m_agcMaximumAttenuationSpin,
             m_agcAttackSpin,
             m_agcReleaseSpin,
             m_agcLimiterSpin,
         }) {
        connect(spin, &QDoubleSpinBox::valueChanged,
                this, settingsChanged);
    }
    connect(m_agcEnabledCheck, &QCheckBox::toggled,
            this, settingsChanged);

    connect(m_pad, &CoefficientPad::coefficientsChanged, this, [this](double b1, double b2) {
        m_settings.dualB1SuppressionCoefficient = b1;
        m_settings.dualB2SuppressionCoefficient = b2;
        refreshCoefficients();
        configure(false);
    });
    connect(m_pad, &CoefficientPad::editingFinished, this, [this] {
        if (m_settingsStore) {
            m_settingsStore->saveNoiseReduction(m_settings);
        }
    });
    connect(m_directionSelectionCombo, &QComboBox::currentIndexChanged, this, [this] {
        m_videoView->setCurrentSelection(static_cast<NoiseDirectionSelection>(
            m_directionSelectionCombo->currentData().toInt()));
    });
    connect(m_videoView, &NoiseReductionVideoWidget::directionDragStarted, this, [this](NoiseDirectionSelection selection) {
        selectData(m_directionSelectionCombo, static_cast<int>(selection));
    });
    connect(m_videoView, &NoiseReductionVideoWidget::videoPointClicked, this, [this](const QPointF &point) {
        moveDirection(static_cast<NoiseDirectionSelection>(m_directionSelectionCombo->currentData().toInt()), point, true);
    });
    connect(m_videoView, &NoiseReductionVideoWidget::directionDragged, this, [this](NoiseDirectionSelection selection, const QPointF &point) {
        moveDirection(selection, point, false);
    });
    connect(m_videoView, &NoiseReductionVideoWidget::directionDragCanceled, this, [this] {
        refreshDirectionMarkers();
        configure(false);
    });
    connect(m_videoView, &NoiseReductionVideoWidget::directionDragFinished, this, [this](NoiseDirectionSelection selection, const QPointF &point) {
        moveDirection(selection, point, true);
    });
}

void NoiseReductionPage::refreshCoefficients()
{
    m_coefficientValues->setText(QStringLiteral("B1  %1     B2  %2")
        .arg(m_settings.dualB1SuppressionCoefficient, 0, 'f', 2)
        .arg(m_settings.dualB2SuppressionCoefficient, 0, 'f', 2));
}

void NoiseReductionPage::refreshDirectionMarkers()
{
    m_videoView->setControlMapping(m_settings.mapping);
    m_videoView->setDirectionTargets(m_settings.enhancedA, m_settings.suppressionB1, m_settings.suppressionB2);
}

void NoiseReductionPage::moveDirection(NoiseDirectionSelection selection, const QPointF &point, bool finished)
{
    const auto direction = m_videoView->unprojectVideoPointForCurrentMode(point);
    const ContinuousDirectionTarget target{direction.azimuthDegrees, direction.elevationDegrees};
    NoiseReductionSettings next = m_settings;
    switch (selection) {
    case NoiseDirectionSelection::EnhancedA: next.enhancedA = target; break;
    case NoiseDirectionSelection::SuppressionB1: next.suppressionB1 = target; break;
    case NoiseDirectionSelection::SuppressionB2: next.suppressionB2 = target; break;
    }
    if (!finished) {
        m_videoView->setDirectionTargets(next.enhancedA, next.suppressionB1, next.suppressionB2);
        emit configureWorkerRequested(next, AudioFrameDecoder::DefaultSampleRate);
        return;
    }
    m_settings = next;
    refreshDirectionMarkers();
    configure();
}

void NoiseReductionPage::applyDeveloperSettings()
{
    auto &value = m_settings;
    value.monitorGainDb = m_monitorGainSpin->value();
    value.monitorBufferMilliseconds = m_monitorBufferSpin->value();
    value.bandPass.enabled = m_bandPassEnabledCheck->isChecked();
    value.bandPass.preset = static_cast<BandPassPreset>(
        m_bandPassPresetCombo->currentData().toInt());
    value.bandPass.lowCutoffHz = m_bandPassLowSpin->value();
    value.bandPass.highCutoffHz = m_bandPassHighSpin->value();
    value.postProcessingOrder =
        m_processingNodeList->postProcessingOrder();
    value.logMmse.enabled =
        m_logMmseEnabledCheck->isChecked();
    value.logMmse.fftSize =
        m_logMmseFftSizeCombo->currentData().toInt();
    value.logMmse.overlapRatio =
        m_logMmseOverlapSpin->value();
    value.logMmse.priorSnrSmoothing =
        m_logMmsePriorSnrSpin->value();
    value.logMmse.noisePowerSmoothing =
        m_logMmseNoiseSmoothingSpin->value();
    value.logMmse.minimumGainDb =
        m_logMmseMinimumGainSpin->value();
    value.automaticGainControl.enabled =
        m_agcEnabledCheck->isChecked();
    value.automaticGainControl.targetLevelDbfs =
        m_agcTargetSpin->value();
    value.automaticGainControl.maximumGainDb =
        m_agcMaximumGainSpin->value();
    value.automaticGainControl.maximumAttenuationDb =
        m_agcMaximumAttenuationSpin->value();
    value.automaticGainControl.attackMilliseconds =
        m_agcAttackSpin->value();
    value.automaticGainControl.releaseMilliseconds =
        m_agcReleaseSpin->value();
    value.automaticGainControl.limiterLevelDbfs =
        m_agcLimiterSpin->value();
    refreshNodeSummaries();
    configure();
}

void NoiseReductionPage::configure(bool persist)
{
    emit configureWorkerRequested(m_settings, AudioFrameDecoder::DefaultSampleRate);
    if (persist && m_settingsStore) {
        m_settingsStore->saveNoiseReduction(m_settings);
    }
}

void NoiseReductionPage::setBandPassCutoffs(double low, double high)
{
    const QSignalBlocker lowBlocker(m_bandPassLowSpin);
    const QSignalBlocker highBlocker(m_bandPassHighSpin);
    constexpr double maximum = BandPassFilter::maximumCutoffHz(AudioFrameDecoder::DefaultSampleRate);
    high = std::clamp(std::round(high), 2.0, maximum);
    low = std::clamp(std::round(low), 1.0, high - 1.0);
    m_bandPassLowSpin->setRange(1, high - 1.0);
    m_bandPassHighSpin->setRange(low + 1.0, maximum);
    m_bandPassLowSpin->setValue(low);
    m_bandPassHighSpin->setValue(high);
}

bool NoiseReductionPage::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Wheel) {
        event->ignore();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void NoiseReductionPage::refreshNodeSummaries()
{
    m_processingNodeList->setNodeSummary(
        ProcessingNodeListWidget::SuppressionNodeId,
        true, QStringLiteral("双点抑制"));
    m_processingNodeList->setNodeSummary(
        static_cast<int>(NoisePostProcessingNode::BandPass),
        m_bandPassEnabledCheck->isChecked(),
        QStringLiteral("%1–%2 Hz")
            .arg(m_bandPassLowSpin->value(), 0, 'f', 0)
            .arg(m_bandPassHighSpin->value(), 0, 'f', 0));
    m_processingNodeList->setNodeSummary(
        static_cast<int>(NoisePostProcessingNode::LogMmse),
        m_logMmseEnabledCheck->isChecked(),
        QStringLiteral("%1 点 · %2% 重叠")
            .arg(m_logMmseFftSizeCombo->currentData().toInt())
            .arg(m_logMmseOverlapSpin->value() * 100.0,
                 0, 'f', 0));
    m_processingNodeList->setNodeSummary(
        static_cast<int>(
            NoisePostProcessingNode::AutomaticGainControl),
        m_agcEnabledCheck->isChecked(),
        QStringLiteral("目标 %1 dBFS")
            .arg(m_agcTargetSpin->value(), 0, 'f', 1));
}

} // namespace MicArray
