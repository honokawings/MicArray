#include "ui/noisereductionpage.h"

#include "media/audioframedecoder.h"
#include "media/bandpassfilter.h"
#include "media/externalreferenceinput.h"
#include "ui/arraylevelwidget.h"
#include "ui/coefficientpad.h"
#include "ui/livelocalizationpage.h"
#include "ui/monitoroutputpanel.h"
#include "ui/noisereductionvideowidget.h"
#include "ui/parameterslider.h"
#include "ui/powerspectrumwidget.h"
#include "ui/processingnodelistwidget.h"
#include "ui/workspacesplitter.h"

#include <QAudioDevice>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMediaDevices>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace MicArray {
namespace {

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
    new ExternalReferenceInput(m_worker);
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
            && frame.first.source == m_settings.monitorSource
            && (frame.first.source != NoiseSignalSource::FirstElement
                || frame.rawMonitorChannel == m_settings.rawMonitorChannel)) {
            m_spectrum->setSpectrum(noiseSignalSourceName(frame.first.source, m_settings.externalReferenceEnabled),
                                    frame.first.spectrumDbfs, frame.sampleRate);
        }
    });
    connect(m_worker, &NoiseReductionWorker::elementLevelsReady, this,
            [this](quint64 generation, const QVector<float> &levelsDbfs) {
        if (m_active && generation == m_streamGeneration) {
            m_arrayLevels->setLevels(levelsDbfs);
        }
    });
    m_workerThread.start();
    configure(false);
}

NoiseReductionPage::~NoiseReductionPage()
{
    m_externalGain->setSliderDown(false);
    savePendingMonitorGain();
    saveBeamOutlineScale();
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
        m_arrayLevels->clearLevels();
        setVideoFrame({}, 0, 0);
    }
    m_localization->setActive(active);
    emit workerActiveRequested(active);
}

void NoiseReductionPage::setDeveloperMode(bool enabled)
{
    m_monitorPanel->setDeveloperMode(enabled);
    m_externalControls->setVisible(enabled);
    if (!enabled) {
        m_nodeOrderToggle->setChecked(false);
        if (m_beamOutlineScale->hasFocus()) {
            m_pad->setFocus(Qt::OtherFocusReason);
        }
    }
    m_beamOutlineRow->setVisible(enabled);
    m_nodeControls->setVisible(enabled);
    const int node = m_processingNodeList->nodeIdAtRow(m_processingNodeList->currentRow());
    m_nodeParameterStack->setCurrentIndex(enabled ? node + 1 : 0);
    m_localization->setDeveloperMode(enabled);
}

void NoiseReductionPage::resetPanelLayout()
{
    m_columns->resetSizes();
    m_rightPanes->resetSizes();
    m_monitorPanes->resetSizes();
}

void NoiseReductionPage::setSliderDefaults(const SliderDefaults &defaults)
{
    m_monitorPanel->setDefaultGainDb(defaults.monitorGainDb);
    m_localization->setDefaultGrid(defaults.localizationGrid);
    m_defaultOutlinePercent = defaults.beamOutlineScalePercent;
    m_defaultExternalGainDb = defaults.externalReferenceGainDb;
    m_externalGain->setToolTip(tr("双击恢复为 %1 dB。").arg(m_defaultExternalGainDb));
    const QString hint = tr("双击恢复为 %1%。100% 对应 2 kHz 半功率范围。").arg(m_defaultOutlinePercent);
    m_beamOutlineScale->setToolTip(hint);
    m_beamOutlineScale->setAccessibleDescription(hint);
}

void NoiseReductionPage::setArrayLevelRange(ArrayLevelRange range)
{
    m_arrayLevels->setColorRange(range);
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
    // Playback preserves every audio frame for monitoring and noise reduction.
    // The optional localization worker manages its own bounded input queue.
    return m_active && m_pendingAudioFrames < MaximumPendingFrames;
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
    m_columns = new WorkspaceSplitter(Qt::Horizontal, QStringLiteral("workspaceColumns"), m_settingsStore, this);
    root->addWidget(m_columns);
    auto *sidebar = new QWidget;
    sidebar->setMinimumWidth(248);
    auto *sidebarLayout = new QVBoxLayout(sidebar);
    sidebarLayout->setContentsMargins(0, 0, 0, 0);
    sidebarLayout->setSpacing(8);
    m_connectionSlot = new QWidget;
    m_connectionSlot->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *connectionLayout = new QVBoxLayout(m_connectionSlot);
    connectionLayout->setContentsMargins(0, 0, 0, 0);
    sidebarLayout->addWidget(m_connectionSlot);
    m_monitorPanel = new MonitorOutputPanel;
    sidebarLayout->addWidget(m_monitorPanel);
    m_controlTabs = new QTabWidget;
    m_controlTabs->setObjectName(QStringLiteral("functionTabs"));
    m_controlTabs->tabBar()->setObjectName(QStringLiteral("workspaceFunctionBar"));
    m_controlTabs->setUsesScrollButtons(true);
    m_controlTabs->setMinimumHeight(148);
    sidebarLayout->addWidget(m_controlTabs, 1);
    m_columns->addWidget(sidebar);

    m_rightPanes = new WorkspaceSplitter(Qt::Vertical, QStringLiteral("displayPanes"), m_settingsStore, m_columns);
    m_videoView = new NoiseReductionVideoWidget(m_rightPanes);
    m_videoView->setProjectionMode(NoiseDirectionProjectionMode::CalibratedPinhole);
    m_rightPanes->addWidget(m_videoView);
    m_monitorPanes = new WorkspaceSplitter(Qt::Horizontal, QStringLiteral("monitorPanes"), m_settingsStore, m_rightPanes);
    m_spectrum = new PowerSpectrumWidget(m_monitorPanes);
    m_spectrum->setObjectName(QStringLiteral("monitorSpectrum"));
    m_spectrum->setAccessibleName(QStringLiteral("所选监听源的频谱"));
    m_spectrum->setMinimumSize(166, 68);
    m_monitorPanes->addWidget(m_spectrum);
    m_arrayLevels = new ArrayLevelWidget(m_monitorPanes);
    m_monitorPanes->addWidget(m_arrayLevels);
    m_rightPanes->addWidget(m_monitorPanes);
    m_columns->addWidget(m_rightPanes);

    m_columns->initialize({tr("控制区与显示区的宽度")}, [this] {
        const int available = m_columns->width() - m_columns->handleWidth();
        const int sidebar = std::clamp(qRound(available * 0.30), 264, 388);
        return QList<int>{sidebar, std::max(1, available - sidebar)};
    });
    m_rightPanes->initialize({tr("视频与监听区域的高度")}, [this] {
        const int available = m_rightPanes->height() - m_rightPanes->handleWidth();
        const int spectrum = std::clamp(available / 4, 112, 200);
        return QList<int>{std::max(1, available - spectrum), spectrum};
    });
    m_monitorPanes->initialize({tr("频谱与阵元电平的宽度")}, [this] {
        const int available = m_monitorPanes->width() - m_monitorPanes->handleWidth();
        const int arrayWidth = std::clamp(qRound(available * 0.30), 128, 300);
        return QList<int>{std::max(1, available - arrayWidth), arrayWidth};
    });

    m_sourcePage = new QWidget(m_controlTabs);
    new QVBoxLayout(m_sourcePage);
    auto *sourceScroll = new QScrollArea(m_controlTabs);
    sourceScroll->setFrameShape(QFrame::NoFrame);
    sourceScroll->setWidgetResizable(true);
    sourceScroll->setWidget(m_sourcePage);
    m_controlTabs->addTab(sourceScroll, QStringLiteral("源选择"));

    auto *noiseScroll = buildNoisePanel();
    m_controlTabs->addTab(noiseScroll, QStringLiteral("降噪处理"));
    connect(m_controlTabs, &QTabWidget::currentChanged, this, [this, noiseScroll] {
        m_videoView->setMarkersVisible(m_controlTabs->currentWidget() == noiseScroll);
    });

    m_localization = new LiveLocalizationPage(m_settingsStore, m_videoView, m_controlTabs);
    m_controlTabs->addTab(m_localization, QStringLiteral("声源定位"));
    m_controlTabs->setCurrentIndex(1);
    setDeveloperMode(false);
}

QWidget *NoiseReductionPage::buildNoisePanel()
{
    auto *scroll = new QScrollArea(m_controlTabs);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *panel = new QWidget(scroll);
    auto *layout = new QVBoxLayout(panel);
    layout->setContentsMargins(14, 16, 14, 12);
    layout->setSpacing(10);
    m_externalReference = new QCheckBox(tr("外置参考接入 B2"), panel);
    m_externalReference->setObjectName(QStringLiteral("externalReferenceEnabled"));
    layout->addWidget(m_externalReference);
    m_externalControls = new QWidget(panel);
    auto *externalForm = new QFormLayout(m_externalControls);
    externalForm->setContentsMargins(0, 0, 0, 0);
    m_externalDevice = new QComboBox(m_externalControls);
    m_externalDevice->setObjectName(QStringLiteral("externalReferenceDevice"));
    m_externalDevice->setPlaceholderText(tr("无可用麦克风"));
    m_externalDevice->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    externalForm->addRow(tr("参考麦克风"), m_externalDevice);
    auto *gainRow = new QHBoxLayout;
    m_externalGain = new ParameterSlider(Qt::Horizontal, m_externalControls);
    m_externalGain->setObjectName(QStringLiteral("externalReferenceGain"));
    m_externalGain->setAccessibleName(tr("外置参考增益"));
    m_externalGain->setRange(qRound(ExternalReferenceMinimumGainDb * 100), qRound(ExternalReferenceMaximumGainDb * 100));
    m_externalGain->setSingleStep(50);
    m_externalGain->setPageStep(300);
    m_externalGain->installEventFilter(this);
    m_externalGainValue = new QLabel(m_externalControls);
    m_externalGainValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_externalGainValue->setMinimumWidth(m_externalGainValue->fontMetrics().horizontalAdvance(QStringLiteral("-60.00 dB")));
    gainRow->addWidget(m_externalGain, 1);
    gainRow->addWidget(m_externalGainValue);
    auto *gainLabel = new QLabel(tr("参考增益"), m_externalControls);
    gainLabel->setBuddy(m_externalGain);
    externalForm->addRow(gainLabel, gainRow);
    layout->addWidget(m_externalControls);
    m_externalStatus = new QLabel(panel);
    m_externalStatus->setObjectName(QStringLiteral("externalReferenceStatus"));
    m_externalStatus->setTextFormat(Qt::PlainText);
    m_externalStatus->setWordWrap(true);
    layout->addWidget(m_externalStatus);
    m_nodeControls = new QWidget(panel);
    auto *controlsLayout = new QVBoxLayout(m_nodeControls);
    controlsLayout->setContentsMargins(0, 0, 0, 0);
    auto *selection = new QHBoxLayout;
    auto *nodeLabel = new QLabel(QStringLiteral("处理节点"), m_nodeControls);
    auto *nodeSelector = new QComboBox(m_nodeControls);
    nodeSelector->setObjectName(QStringLiteral("processingNodeSelector"));
    nodeSelector->setAccessibleName(nodeLabel->text());
    nodeSelector->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    nodeLabel->setBuddy(nodeSelector);
    m_nodeOrderToggle = new QPushButton(QStringLiteral("排序"), m_nodeControls);
    m_nodeOrderToggle->setObjectName(QStringLiteral("editProcessingOrderButton"));
    m_nodeOrderToggle->setAccessibleName(QStringLiteral("调整处理节点顺序"));
    m_nodeOrderToggle->setCheckable(true);
    selection->addWidget(nodeLabel);
    selection->addWidget(nodeSelector, 1);
    selection->addWidget(m_nodeOrderToggle);
    controlsLayout->addLayout(selection);
    auto *orderPanel = new QWidget(m_nodeControls);
    auto *orderLayout = new QVBoxLayout(orderPanel);
    orderLayout->setContentsMargins(0, 0, 0, 0);
    m_processingNodeList = new ProcessingNodeListWidget(orderPanel);
    m_processingNodeList->setAccessibleName(QStringLiteral("降噪节点顺序"));
    orderLayout->addWidget(m_processingNodeList);
    nodeSelector->setModel(m_processingNodeList->model());
    nodeSelector->setCurrentIndex(m_processingNodeList->currentRow());
    connect(nodeSelector, &QComboBox::activated, m_processingNodeList,
            qOverload<int>(&QListWidget::setCurrentRow));
    connect(m_processingNodeList, &QListWidget::currentRowChanged, nodeSelector, &QComboBox::setCurrentIndex);
    auto *moveRow = new QHBoxLayout;
    auto *moveUp = new QPushButton(QStringLiteral("上移"), orderPanel);
    auto *moveDown = new QPushButton(QStringLiteral("下移"), orderPanel);
    moveUp->setObjectName(QStringLiteral("moveProcessingNodeUpButton"));
    moveDown->setObjectName(QStringLiteral("moveProcessingNodeDownButton"));
    moveRow->addWidget(moveUp);
    moveRow->addWidget(moveDown);
    orderLayout->addLayout(moveRow);
    controlsLayout->addWidget(orderPanel);
    orderPanel->hide();
    connect(m_nodeOrderToggle, &QPushButton::toggled, this, [this, orderPanel](bool expanded) {
        m_nodeOrderToggle->setText(expanded ? QStringLiteral("收起") : QStringLiteral("排序"));
        orderPanel->setVisible(expanded);
    });
    layout->addWidget(m_nodeControls);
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
    auto *suppression = new QWidget(m_nodeParameterStack);
    suppression->setMaximumWidth(300);
    auto *coefficients = new QVBoxLayout(suppression);
    coefficients->setContentsMargins(0, 0, 0, 0);
    coefficients->setAlignment(Qt::AlignTop);
    auto *coeffHeader = new QHBoxLayout;
    auto *coeffLabel = new QLabel(QStringLiteral("双点抑制"), suppression);
    coeffHeader->addWidget(coeffLabel);
    coeffHeader->addStretch();
    m_coefficientValues = new QLabel(suppression);
    m_coefficientValues->setObjectName(QStringLiteral("noiseReductionCoefficientValues"));
    coeffHeader->addWidget(m_coefficientValues);
    coefficients->addLayout(coeffHeader);
    m_pad = new CoefficientPad(suppression);
    coeffLabel->setBuddy(m_pad);
    coefficients->addWidget(m_pad, 0, Qt::AlignHCenter | Qt::AlignTop);
    m_beamOutlineRow = new QWidget(suppression);
    auto *outlineLayout = new QHBoxLayout(m_beamOutlineRow);
    outlineLayout->setContentsMargins(0, 0, 0, 0);
    auto *outlineLabel = new QLabel(tr("虚线范围"), m_beamOutlineRow);
    m_beamOutlineScale = new ParameterSlider(Qt::Horizontal, m_beamOutlineRow);
    m_beamOutlineScale->setObjectName(QStringLiteral("beamOutlineScaleSlider"));
    m_beamOutlineScale->setRange(BeamOutlineMinimumPercent, BeamOutlineMaximumPercent);
    m_beamOutlineScale->setSingleStep(5);
    m_beamOutlineScale->setPageStep(25);
    m_beamOutlineScale->setMinimumHeight(30);
    m_beamOutlineScale->setAccessibleName(tr("虚线范围（百分比）"));
    m_beamOutlineScale->installEventFilter(this);
    outlineLabel->setBuddy(m_beamOutlineScale);
    auto *outlineValue = new QLabel(m_beamOutlineRow);
    outlineValue->setObjectName(QStringLiteral("beamOutlineScaleValue"));
    outlineValue->setMinimumWidth(outlineValue->fontMetrics().horizontalAdvance(QStringLiteral("200%")));
    outlineValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    outlineLayout->addWidget(outlineLabel);
    outlineLayout->addWidget(m_beamOutlineScale, 1);
    outlineLayout->addWidget(outlineValue);
    coefficients->addWidget(m_beamOutlineRow);
    connect(m_beamOutlineScale, &QSlider::valueChanged, this, [this, outlineValue](int percent) {
        outlineValue->setText(tr("%1%").arg(percent));
        m_videoView->setBeamOutlineScalePercent(percent);
    });
    m_beamOutlineScale->setValue(BeamOutlineDefaultPercent);
    m_nodeParameterStack->addWidget(suppression);
    layout->addWidget(m_nodeParameterStack);
    auto *bandPassGroup = new QGroupBox(panel);
    bandPassGroup->setAccessibleName(tr("输出带通滤波"));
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

    auto *logMmseGroup = new QGroupBox(panel);
    logMmseGroup->setAccessibleName(tr("LogMMSE 降噪"));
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

    auto *agcGroup = new QGroupBox(panel);
    agcGroup->setAccessibleName(tr("自动增益控制"));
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

    // Size the stack to the selected node so the direction controls stay within reach.
    const auto fitCurrentNode = [this](int current) {
        for (int i = 0; i < m_nodeParameterStack->count(); ++i) {
            const auto policy = i == current ? QSizePolicy::Preferred : QSizePolicy::Ignored;
            m_nodeParameterStack->widget(i)->setSizePolicy(policy, policy);
        }
        m_nodeParameterStack->updateGeometry();
    };
    connect(m_nodeParameterStack, &QStackedWidget::currentChanged, this, fitCurrentNode);
    fitCurrentNode(m_nodeParameterStack->currentIndex());

    auto *direction = new QLabel(QStringLiteral("视频标记"), panel);
    m_directionSelectionCombo = new QComboBox(panel);
    m_directionSelectionCombo->setObjectName(QStringLiteral("directionTargetCombo"));
    m_directionSelectionCombo->addItem(QStringLiteral("A　目标声源"), static_cast<int>(NoiseDirectionSelection::EnhancedA));
    m_directionSelectionCombo->addItem(QStringLiteral("B1　抑制方向"), static_cast<int>(NoiseDirectionSelection::SuppressionB1));
    m_directionSelectionCombo->addItem(QStringLiteral("B2　抑制方向"), static_cast<int>(NoiseDirectionSelection::SuppressionB2));
    direction->setBuddy(m_directionSelectionCombo);
    auto *directions = new QFormLayout;
    directions->addRow(direction, m_directionSelectionCombo);
    layout->addLayout(directions);
    auto *hint = new QLabel(QStringLiteral("点击视频放置标记，拖动或用方向键微调。"), panel);
    hint->setWordWrap(true);
    layout->addWidget(hint);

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
    layout->addStretch(1);
    scroll->setWidget(panel);
    return scroll;
}

void NoiseReductionPage::restoreSettings()
{
    if (m_settingsStore) {
        setArrayLevelRange(m_settingsStore->arrayLevelRange());
    }
    setSliderDefaults(m_settingsStore ? m_settingsStore->sliderDefaults() : SliderDefaults{});
    m_settings = m_settingsStore ? m_settingsStore->noiseReduction() : NoiseReductionSettings {};
    m_externalReference->setChecked(m_settings.externalReferenceEnabled);
    m_externalGain->setValue(qRound(m_settings.externalReferenceGainDb * 100.0));
    m_externalGainValue->setText(tr("%1 dB").arg(m_settings.externalReferenceGainDb));
    refreshExternalReferenceDevices();
    updateExternalReferenceRoute();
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
    m_beamOutlineScale->setValue(m_settings.beamOutlineScalePercent);
    refreshCoefficients();
    refreshDirectionMarkers();
    m_monitorPanel->restore(m_settings);
    m_arrayLevels->setSelectedChannel(m_settings.rawMonitorChannel);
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
    auto *devices = new QMediaDevices(this);
    connect(devices, &QMediaDevices::audioInputsChanged, this, &NoiseReductionPage::refreshExternalReferenceDevices);
    connect(m_worker, &NoiseReductionWorker::externalReferenceStatusChanged, this, [this](const QString &message) {
        m_externalCaptureError = message;
        refreshExternalReferenceStatus();
    });
    const auto referenceSourceChanged = [this](bool routeChanged) {
        if (routeChanged && (m_settings.monitorSource == NoiseSignalSource::SuppressionB2
                             || m_settings.monitorSource == NoiseSignalSource::Denoised)) {
            advanceStreamGeneration();
            m_spectrum->clear();
        }
        configure();
    };
    connect(m_externalReference, &QCheckBox::toggled, this, [this, referenceSourceChanged](bool enabled) {
        m_settings.externalReferenceEnabled = enabled;
        updateExternalReferenceRoute();
        refreshExternalReferenceStatus();
        referenceSourceChanged(true);
    });
    connect(m_externalDevice, &QComboBox::textActivated, this, [this, referenceSourceChanged](const QString &name) {
        if (name == m_settings.externalReferenceDeviceName) {
            return;
        }
        m_settings.externalReferenceDeviceName = name;
        m_externalDevice->setToolTip(name);
        referenceSourceChanged(m_settings.externalReferenceEnabled);
    });
    const auto saveReferenceGain = [this] {
        if (m_settingsStore) {
            m_settingsStore->saveExternalReferenceGainDb(m_settings.externalReferenceGainDb);
        }
    };
    connect(m_externalGain, &ParameterSlider::resetRequested, this, [this] {
        m_externalGain->setValue(qRound(m_defaultExternalGainDb * 100.0));
    });
    connect(m_externalGain, &QSlider::valueChanged, this, [this, saveReferenceGain](int value) {
        m_settings.externalReferenceGainDb = value / 100.0;
        const QString text = tr("%1 dB").arg(m_settings.externalReferenceGainDb);
        m_externalGainValue->setText(text);
        m_externalGain->setAccessibleDescription(text);
        emit externalReferenceGainChanged(m_settings.externalReferenceGainDb);
        if (!m_externalGain->isSliderDown()) {
            saveReferenceGain();
        }
    });
    connect(m_externalGain, &QSlider::sliderReleased, this, saveReferenceGain);
    connect(this, &NoiseReductionPage::externalReferenceGainChanged, m_worker, &NoiseReductionWorker::setExternalReferenceGainDb);
    connect(m_beamOutlineScale, &ParameterSlider::resetRequested, this, [this] {
        m_beamOutlineScale->setValue(m_defaultOutlinePercent);
    });
    connect(m_beamOutlineScale, &QSlider::valueChanged, this, [this] {
        if (!m_beamOutlineScale->isSliderDown()) {
            saveBeamOutlineScale();
        }
    });
    connect(m_beamOutlineScale, &QSlider::sliderReleased, this, &NoiseReductionPage::saveBeamOutlineScale);
    auto settingsChanged = [this] { applyDeveloperSettings(); };
    connect(m_monitorPanel, &MonitorOutputPanel::gainChanged, this, [this](double gainDb) {
        m_settings.monitorGainDb = gainDb;
        m_monitorGainDirty = true;
    });
    connect(m_monitorPanel, &MonitorOutputPanel::gainChanged,
            m_worker, &NoiseReductionWorker::setMonitorGainDb, Qt::QueuedConnection);
    connect(m_monitorPanel, &MonitorOutputPanel::gainEditingFinished, this, &NoiseReductionPage::savePendingMonitorGain);
    connect(m_arrayLevels, &ArrayLevelWidget::channelSelected, m_monitorPanel, &MonitorOutputPanel::selectRawChannel);
    connect(m_monitorPanel, &MonitorOutputPanel::settingsChanged, this, [this] {
        const auto previous = m_settings.monitorSource;
        const int previousChannel = m_settings.rawMonitorChannel;
        m_monitorPanel->applyTo(m_settings);
        const bool channelChanged = previousChannel != m_settings.rawMonitorChannel;
        if (m_settings.monitorSource != previous || channelChanged) {
            advanceStreamGeneration();
            m_spectrum->clear();
        }
        const bool channelOnly = channelChanged && previous == m_settings.monitorSource;
        configure(!channelOnly);
        if (channelOnly && m_settingsStore) {
            m_settingsStore->saveRawMonitorChannel(m_settings.rawMonitorChannel);
        }
    });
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
        if (!m_nodeControls->isHidden()) {
            m_nodeParameterStack->setCurrentIndex(nodeId + 1);
        }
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

void NoiseReductionPage::refreshExternalReferenceDevices()
{
    QStringList names;
    const auto devices = QMediaDevices::audioInputs();
    for (const auto &device : devices) {
        names.append(device.description());
    }
    const auto &preferred = m_settings.externalReferenceDeviceName;
    m_externalDevice->clear();
    m_externalDevice->addItems(names);
    m_externalDevice->setCurrentIndex(externalReferenceDeviceIndex(names, preferred));
    m_externalDevice->setEnabled(!names.isEmpty());
    m_externalDevice->setToolTip(!preferred.isEmpty() && !names.contains(preferred) && !names.isEmpty()
        ? tr("首选麦克风“%1”未连接，当前使用“%2”。").arg(preferred, m_externalDevice->currentText())
        : m_externalDevice->currentText());
    refreshExternalReferenceStatus();
}

void NoiseReductionPage::refreshExternalReferenceStatus()
{
    const QString issue = m_externalDevice->count() == 0 ? tr("未检测到麦克风，B2 暂无输入。") : m_externalCaptureError;
    m_externalStatus->setText(issue);
    m_externalStatus->setVisible(m_externalReference->isChecked() && !issue.isEmpty());
}

void NoiseReductionPage::updateExternalReferenceRoute()
{
    const bool external = m_settings.externalReferenceEnabled;
    m_videoView->setB2MarkerVisible(!external);
    m_monitorPanel->setExternalReferenceEnabled(external);
    const int b2 = static_cast<int>(NoiseDirectionSelection::SuppressionB2);
    const int index = m_directionSelectionCombo->findData(b2);
    if (external && index >= 0) {
        if (m_directionSelectionCombo->currentIndex() == index) {
            m_directionSelectionCombo->setCurrentIndex(0);
        }
        m_directionSelectionCombo->removeItem(index);
    } else if (!external && index < 0) {
        m_directionSelectionCombo->addItem(tr("B2　抑制方向"), b2);
    }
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

void NoiseReductionPage::savePendingMonitorGain()
{
    if (m_monitorGainDirty && m_settingsStore) {
        m_settingsStore->saveMonitorGainDb(m_settings.monitorGainDb);
    }
    m_monitorGainDirty = false;
}

void NoiseReductionPage::saveBeamOutlineScale()
{
    const int percent = m_beamOutlineScale->value();
    if (m_settings.beamOutlineScalePercent == percent) {
        return;
    }
    m_settings.beamOutlineScalePercent = percent;
    if (m_settingsStore) {
        m_settingsStore->saveBeamOutlineScalePercent(percent);
    }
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
    if ((watched == m_beamOutlineScale || watched == m_externalGain) && event->type() == QEvent::Hide) {
        static_cast<ParameterSlider *>(watched)->setSliderDown(false);
    } else if (event->type() == QEvent::Wheel) {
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
