#include "ui/noisereductionpage.h"

#include "media/audioframedecoder.h"
#include "media/externalreferenceinput.h"
#include "ui/arraylevelwidget.h"
#include "ui/coefficientpad.h"
#include "ui/livelocalizationpage.h"
#include "ui/monitoroutputpanel.h"
#include "ui/noisereductionvideowidget.h"
#include "ui/parameterslider.h"
#include "ui/powerspectrumwidget.h"
#include "ui/workspacesplitter.h"

#include <QAudioDevice>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMediaDevices>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>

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
    connect(this, &NoiseReductionPage::rawAudioFrameRequested, m_worker, &NoiseReductionWorker::processSessionFrame);
    connect(m_worker, &NoiseReductionWorker::referenceBlockReady, this, &NoiseReductionPage::referenceBlockReady);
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
            m_spectrum->setSpectrum(noiseSignalSourceName(frame.first.source),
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
    // Losing focus during QWidget teardown can cancel an unfinished marker drag.
    disconnect(m_videoView, nullptr, this, nullptr);
    for (auto *slider : {m_trebleSoftening, m_vowelRecovery, m_externalGain})
        slider->setSliderDown(false);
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
    m_developerMode = enabled;
    m_monitorPanel->setDeveloperMode(enabled);
    if (!enabled && (m_beamOutlineScale->hasFocus() || m_trebleSoftening->hasFocus()
                     || m_vowelRecovery->hasFocus() || m_externalGain->hasFocus())) {
        m_pad->setFocus(Qt::OtherFocusReason);
    }
    m_noiseForm->setRowVisible(m_externalDevice, !m_filePlayback && (enabled || m_settings.externalReferenceEnabled));
    for (auto *row : {m_trebleRow, m_vowelRow, m_externalGainRow, m_beamOutlineRow})
        m_noiseForm->setRowVisible(row, enabled);
    refreshDirectionStatus();
    refreshExternalReferenceStatus();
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
    m_defaultMonitorGainDb = defaults.monitorGainDb;
    m_monitorPanel->setDefaultGainDb(usesSpatialSpeechGain() ? 0.0 : m_defaultMonitorGainDb);
    m_localization->setDefaultGrid(defaults.localizationGrid);
    m_defaultOutlinePercent = defaults.beamOutlineScalePercent;
    m_defaultExternalGainDb = defaults.externalReferenceGainDb;
    m_externalGain->setToolTip(tr("双击或按 Ctrl+Home 恢复为 %1 dB。").arg(m_defaultExternalGainDb));
    const QString hint = tr("双击或按 Ctrl+Home 恢复为 %1%。100% 对应 2 kHz 半功率范围。").arg(m_defaultOutlinePercent);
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

NoiseReductionSettings NoiseReductionPage::routedSettings(NoiseReductionSettings settings) const
{
    // File controls must never change the saved live microphone preference.
    if (m_filePlayback) {
        settings.externalReferenceEnabled = m_fileReference && m_fileReferenceEnabled;
    }
    if (m_profileFailed) settings.externalReferenceEnabled = false;
    return settings;
}

void NoiseReductionPage::setSessionPlayback(bool file, bool hasTrack, bool simulated)
{
    m_b3Measurement.clear();
    m_coverage = {};
    m_filePlayback = file;
    m_fileReference = file && hasTrack;
    m_simulatedReference = m_fileReference && simulated;
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, file] { worker->setFilePlayback(file); });
    updateExternalReferenceRoute();
    configure(false);
}

bool NoiseReductionPage::canRecordReference() const
{
    return !m_filePlayback && !m_profileFailed && m_settings.enabled
        && m_settings.externalReferenceEnabled && m_externalDevice->currentIndex() >= 0
        && m_externalCaptureError.isEmpty();
}

void NoiseReductionPage::setReferenceRecording(quint64 token)
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, token] { worker->setReferenceRecording(token); });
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

void NoiseReductionPage::submitRawAudioFrame(const QByteArray &payload, quint32 seconds, quint32 micros,
                                              const QByteArray &reference)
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
    // Queue both pieces in one event, including ordinary frames with no reference.
    emit rawAudioFrameRequested(payload, seconds, micros, m_filePlayback ? reference : QByteArray{});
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
    m_controlTabs->setMinimumHeight(128);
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
    layout->setSpacing(10);
    m_noiseForm = new QFormLayout;
    m_noiseForm->setRowWrapPolicy(QFormLayout::DontWrapRows);
    m_noiseForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_noiseForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_noiseForm->setVerticalSpacing(layout->spacing());
    layout->addLayout(m_noiseForm);

    m_spatialSpeechStatus = new QLabel(panel);
    m_spatialSpeechStatus->setObjectName(QStringLiteral("spatialSpeechStatus"));
    m_spatialSpeechStatus->setTextFormat(Qt::PlainText);
    m_spatialSpeechStatus->setWordWrap(true);
    m_spatialSpeechStatus->hide();
    m_noiseForm->addRow(m_spatialSpeechStatus);

    m_pad = new CoefficientPad(panel);
    m_beamOutlineRow = new QWidget(panel);
    auto *outlineLayout = new QHBoxLayout(m_beamOutlineRow);
    outlineLayout->setContentsMargins(0, 0, 0, 0);
    auto *outlineLabel = new QLabel(tr("虚线范围"), panel);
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
    const int readoutWidth = outlineValue->fontMetrics().horizontalAdvance(QStringLiteral("-60.00 dB"));
    outlineValue->setMinimumWidth(readoutWidth);
    outlineValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    outlineLayout->addWidget(m_beamOutlineScale, 1);
    outlineLayout->addWidget(outlineValue);
    connect(m_beamOutlineScale, &QSlider::valueChanged, this, [this, outlineValue](int percent) {
        outlineValue->setText(tr("%1%").arg(percent));
        m_videoView->setBeamOutlineScalePercent(percent);
    });
    m_beamOutlineScale->setValue(BeamOutlineDefaultPercent);
    auto *direction = new QLabel(QStringLiteral("视频标记"), panel);
    m_directionSelectionCombo = new QComboBox(panel);
    m_directionSelectionCombo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_directionSelectionCombo->setObjectName(QStringLiteral("directionTargetCombo"));
    m_directionSelectionCombo->addItem(QStringLiteral("A　目标声源"), static_cast<int>(NoiseDirectionSelection::EnhancedA));
    m_directionSelectionCombo->addItem(QStringLiteral("B1　抑制方向"), static_cast<int>(NoiseDirectionSelection::SuppressionB1));
    m_directionSelectionCombo->addItem(QStringLiteral("B2　抑制方向"), static_cast<int>(NoiseDirectionSelection::SuppressionB2));
    direction->setBuddy(m_directionSelectionCombo);
    m_noiseForm->addRow(m_pad);
    m_noiseForm->addRow(direction, m_directionSelectionCombo);
    m_directionStatus = new QLabel(panel);
    m_directionStatus->setObjectName(QStringLiteral("directionSuppressionStatus"));
    m_directionStatus->setWordWrap(true);
    m_directionStatus->setToolTip(tr("约 350–4200 Hz 内，各方向在底噪处理基础上额外请求至少 3 dB 抑制的频点占比。"
                                     "重叠部分取较强值。占比不等于实际降噪量。将某个系数调到 0 可关闭该点。"));
    m_noiseForm->addRow(m_directionStatus);
    m_noiseForm->setRowVisible(m_directionStatus, false);
    auto *referenceLabel = new QLabel(tr("参考麦克风"), panel);
    m_externalReference = new QCheckBox(tr("启用 B3"), panel);
    m_externalReference->setObjectName(QStringLiteral("externalReferenceEnabled"));
    m_externalReference->setToolTip(tr("参考麦克风靠近干扰声源，B1 和 B2 仍可独立移动。"));
    referenceLabel->setBuddy(m_externalReference);
    m_noiseForm->addRow(referenceLabel, m_externalReference);
    m_externalDevice = new QComboBox(panel);
    m_externalDevice->setObjectName(QStringLiteral("externalReferenceDevice"));
    m_externalDevice->setPlaceholderText(tr("无可用麦克风"));
    m_externalDevice->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_externalDevice->setAccessibleName(tr("参考输入"));
    m_noiseForm->addRow(m_externalDevice->accessibleName(), m_externalDevice);
    m_externalStatus = new QLabel(panel);
    m_externalStatus->setObjectName(QStringLiteral("externalReferenceStatus"));
    m_externalStatus->setTextFormat(Qt::PlainText);
    m_externalStatus->setWordWrap(true);
    m_noiseForm->addRow(m_externalStatus);

    // Only expose controls used by the live speech path. Keep the
    // coefficient pad and microphone selection available to operators.
    const auto addToneControl = [&](const QString &name, const QString &label, const QString &description,
                                    ParameterSlider *&slider) {
        auto *row = new QWidget(panel);
        auto *line = new QHBoxLayout(row);
        line->setContentsMargins(0, 0, 0, 0);
        slider = new ParameterSlider(Qt::Horizontal, row);
        slider->setObjectName(name + QStringLiteral("Slider"));
        slider->setRange(0, 100);
        slider->setPageStep(10);
        slider->setAccessibleName(label);
        slider->setToolTip(description + tr(" 双击恢复 100%。"));
        slider->installEventFilter(this);
        auto *readout = new QLabel(row);
        readout->setObjectName(name + QStringLiteral("Value"));
        readout->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        readout->setMinimumWidth(readoutWidth);
        line->addWidget(slider, 1);
        line->addWidget(readout);
        auto *title = new QLabel(label, panel);
        title->setBuddy(slider);
        m_noiseForm->addRow(title, row);
        connect(slider, &QSlider::valueChanged, readout, [readout](int value) {
            readout->setText(tr("%1%").arg(value));
        });
        connect(slider, &ParameterSlider::resetRequested, slider, [slider] { slider->setValue(100); });
        slider->setValue(100);
        return row;
    };
    m_trebleRow = addToneControl(QStringLiteral("trebleSoftening"), tr("高频柔化"),
        tr("缓和突出的中高频尖音。调低可保留更多高频细节。"), m_trebleSoftening);
    m_vowelRow = addToneControl(QStringLiteral("vowelRecovery"), tr("人声厚度"),
        tr("补偿目标人声受抑制的中低频。调低可减少低频残声。"), m_vowelRecovery);
    m_externalGainRow = new QWidget(panel);
    auto *gainRow = new QHBoxLayout(m_externalGainRow);
    gainRow->setContentsMargins(0, 0, 0, 0);
    m_externalGain = new ParameterSlider(Qt::Horizontal, m_externalGainRow);
    m_externalGain->setObjectName(QStringLiteral("externalReferenceGain"));
    m_externalGain->setAccessibleName(tr("外置参考增益"));
    m_externalGain->setRange(qRound(ExternalReferenceMinimumGainDb * 100), qRound(ExternalReferenceMaximumGainDb * 100));
    m_externalGain->setSingleStep(50);
    m_externalGain->setPageStep(300);
    m_externalGain->installEventFilter(this);
    m_externalGainValue = new QLabel(m_externalGainRow);
    m_externalGainValue->setObjectName(QStringLiteral("externalReferenceGainValue"));
    m_externalGainValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_externalGainValue->setMinimumWidth(readoutWidth);
    gainRow->addWidget(m_externalGain, 1);
    gainRow->addWidget(m_externalGainValue);
    auto *gainLabel = new QLabel(tr("参考增益"), panel);
    gainLabel->setBuddy(m_externalGain);
    m_noiseForm->addRow(gainLabel, m_externalGainRow);
    m_noiseForm->addRow(outlineLabel, m_beamOutlineRow);
    for (auto *combo : panel->findChildren<QComboBox *>()) {
        combo->installEventFilter(this);
    }
    layout->addStretch(1);
    scroll->setWidget(panel);
    panel->setBackgroundRole(QPalette::Base);
    return scroll;
}

void NoiseReductionPage::restoreSettings()
{
    if (m_settingsStore) {
        setArrayLevelRange(m_settingsStore->arrayLevelRange());
    }
    setSliderDefaults(m_settingsStore ? m_settingsStore->sliderDefaults() : SliderDefaults{});
    m_settings = m_settingsStore ? m_settingsStore->noiseReduction() : NoiseReductionSettings {};
    m_standardMonitorGainDb = m_settings.monitorGainDb;
    m_spatialSpeechMonitorGainDb = m_settingsStore ? m_settingsStore->spatialSpeechMonitorGainDb() : 0.0;
    // The workspace has one built-in processing chain. A stored profile
    // path, including a missing scene file, must not select a legacy route.
    m_settings.spatialSpeechProfilePath = SpatialSpeechProfile::clarityKey();
    if (!m_settingsStore || !m_settingsStore->hasSavedMonitorSource())
        m_settings.monitorSource = NoiseSignalSource::Denoised;
    m_settings.bandPass.enabled = false;
    m_settings.logMmse.enabled = false;
    m_settings.automaticGainControl.enabled = false;
    m_trebleSoftening->setValue(m_settings.trebleSofteningPercent);
    m_vowelRecovery->setValue(m_settings.vowelRecoveryPercent);
    m_externalReference->setChecked(m_settings.externalReferenceEnabled);
    m_externalGain->setValue(qRound(m_settings.externalReferenceGainDb * 100.0));
    m_externalGainValue->setText(tr("%1 dB").arg(m_settings.externalReferenceGainDb));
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
    refreshDirectionMarkers();
    updateMonitorGain();
    m_arrayLevels->setSelectedChannel(m_settings.rawMonitorChannel);
}

void NoiseReductionPage::connectUi()
{
    connect(m_worker, &NoiseReductionWorker::spatialSpeechProfileStatusChanged, this,
            [this](const QString &path, bool loaded, const QString &error) {
        if (path != m_settings.spatialSpeechProfilePath) {
            return;
        }
        m_profileFailed = !loaded;
        m_noiseForm->setRowVisible(m_spatialSpeechStatus, !loaded);
        m_spatialSpeechStatus->setText(loaded ? QString() : tr("人声增强未启动。%1").arg(error));
        m_pad->setEnabled(loaded);
        if (!loaded) {
            updateExternalReferenceRoute();
            configure(false);
        }
    });

    auto *devices = new QMediaDevices(this);
    connect(devices, &QMediaDevices::audioInputsChanged, this, [this] {
        const QByteArray previous = m_settings.externalReferenceDeviceId;
        refreshExternalReferenceDevices();
        if (previous != m_settings.externalReferenceDeviceId) {
            configure();
        }
    });
    connect(m_worker, &NoiseReductionWorker::externalReferenceStatusChanged, this, [this](const QString &message) {
        m_externalCaptureError = message;
        refreshExternalReferenceStatus();
    });
    connect(m_worker, &NoiseReductionWorker::directionCoverageChanged, this,
            [this](float b1, float b2, float b3) {
        m_coverage = {b1, b2, b3};
        if (m_developerMode)
            refreshDirectionStatus();
    });
    connect(m_worker, &NoiseReductionWorker::b3MeasurementChanged, this,
            [this](bool receiving, float input, float) {
        if (!m_externalReference->isChecked()) return;
        m_b3Measurement = receiving ? tr("B3 输入 %1 dBFS").arg(input, 0, 'f', 1) : QString();
        refreshExternalReferenceStatus();
    });
    connect(m_externalReference, &QCheckBox::toggled, this, [this](bool enabled) {
        m_b3Measurement.clear();
        m_coverage[2] = 0.f;
        if (m_filePlayback) {
            m_fileReferenceEnabled = enabled;
            updateExternalReferenceRoute();
            configure(false);
            return;
        }
        m_settings.externalReferenceEnabled = enabled;
        updateExternalReferenceRoute();
        configure();
    });
    connect(m_externalDevice, &QComboBox::activated, this, [this](int index) {
        const auto id = m_externalDevice->itemData(index).toByteArray();
        const auto name = m_externalDevice->itemData(index, Qt::UserRole + 1).toString();
        if (index < 0 || id.isEmpty()
            || (name == m_settings.externalReferenceDeviceName && id == m_settings.externalReferenceDeviceId)) {
            return;
        }
        m_b3Measurement.clear();
        m_externalCaptureError.clear();
        m_settings.externalReferenceDeviceId = id;
        m_settings.externalReferenceDeviceName = name;
        m_externalDevice->setToolTip(m_externalDevice->itemText(index));
        refreshExternalReferenceStatus();
        configure();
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
    connect(m_monitorPanel, &MonitorOutputPanel::gainChanged, this, [this](double gainDb) {
        m_settings.monitorGainDb = gainDb;
        if (usesSpatialSpeechGain()) {
            m_spatialSpeechMonitorGainDb = gainDb;
        } else {
            m_standardMonitorGainDb = gainDb;
        }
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
        updateMonitorGain();
        refreshExternalReferenceStatus();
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
    // Coalesce drag events to roughly one audio hop, then flush the final setting on release.
    auto *coefficientPreview = new QTimer(this);
    coefficientPreview->setSingleShot(true);
    coefficientPreview->setInterval(20);
    connect(coefficientPreview, &QTimer::timeout, this, [this] { configure(false); });
    const auto bindTone = [this, coefficientPreview](ParameterSlider *slider, int NoiseReductionSettings::*field) {
        connect(slider, &QSlider::valueChanged, this, [this, slider, field, coefficientPreview](int value) {
            m_settings.*field = value;
            if (!slider->isSliderDown()) {
                configure();
            } else if (!coefficientPreview->isActive()) {
                coefficientPreview->start();
            }
        });
        connect(slider, &QSlider::sliderReleased, this, [this, coefficientPreview] {
            coefficientPreview->stop();
            configure();
        });
    };
    bindTone(m_trebleSoftening, &NoiseReductionSettings::trebleSofteningPercent);
    bindTone(m_vowelRecovery, &NoiseReductionSettings::vowelRecoveryPercent);
    connect(m_pad, &CoefficientPad::coefficientsChanged, this, [this, coefficientPreview](double b1, double b2) {
        m_settings.dualB1SuppressionCoefficient = b1;
        m_settings.dualB2SuppressionCoefficient = b2;
        if (!m_pad->isDragging()) {
            coefficientPreview->stop();
            configure(false);
        } else if (!coefficientPreview->isActive()) {
            coefficientPreview->start();
        }
    });
    connect(m_pad, &CoefficientPad::editingFinished, this, [this, coefficientPreview] {
        if (coefficientPreview->isActive()) {
            coefficientPreview->stop();
            configure(false);
        }
        saveProcessingSettings();
    });
    connect(m_directionSelectionCombo, &QComboBox::currentIndexChanged, this, [this] {
        m_videoView->setCurrentSelection(static_cast<NoiseDirectionSelection>(
            m_directionSelectionCombo->currentData().toInt()));
    });
    m_sidePreviewTimer.setSingleShot(true);
    m_sidePreviewTimer.setInterval(30);
    connect(&m_sidePreviewTimer, &QTimer::timeout, this, [this] {
        auto preview = m_settings;
        if (m_sidePreviewSelection == NoiseDirectionSelection::SuppressionB1)
            preview.suppressionB1 = m_sidePreviewTarget;
        else
            preview.suppressionB2 = m_sidePreviewTarget;
        emit configureWorkerRequested(routedSettings(preview), AudioFrameDecoder::DefaultSampleRate);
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

void NoiseReductionPage::refreshDirectionMarkers()
{
    m_videoView->setControlMapping(m_settings.mapping);
    m_videoView->setDirectionTargets(m_settings.enhancedA, m_settings.suppressionB1, m_settings.suppressionB2);
}

void NoiseReductionPage::refreshExternalReferenceDevices()
{
    QStringList names;
    QList<QByteArray> ids;
    const auto devices = QMediaDevices::audioInputs();
    for (const auto &device : devices) {
        names.append(device.description());
        ids.append(device.id());
    }
    const auto &preferred = m_settings.externalReferenceDeviceName;
    const int index = externalReferenceDeviceIndex(names, preferred, ids, m_settings.externalReferenceDeviceId, true);
    if (index >= 0 && m_settings.externalReferenceDeviceId.isEmpty()) {
        // Only a unique, previously selected device name can reach this branch.
        m_settings.externalReferenceDeviceId = ids.at(index);
        if (m_settingsStore) {
            m_settingsStore->saveExternalReferenceDeviceId(m_settings.externalReferenceDeviceId);
        }
    }
    const QSignalBlocker blocker(m_externalDevice);
    if (m_externalDevice->currentData().toByteArray() != ids.value(index)) {
        m_b3Measurement.clear();
    }
    m_externalDevice->clear();
    for (int i = 0; i < names.size(); ++i) {
        const QString label = names.count(names.at(i)) > 1
            ? tr("%1（输入 %2）").arg(names.at(i)).arg(i + 1) : names.at(i);
        m_externalDevice->addItem(label, ids.at(i));
        m_externalDevice->setItemData(i, names.at(i), Qt::UserRole + 1);
    }
    m_externalDevice->setPlaceholderText(names.isEmpty() ? tr("无可用麦克风")
        : m_settings.externalReferenceDeviceId.isEmpty() ? tr("请选择 B3 参考输入") : tr("已选 B3 未连接"));
    m_externalDevice->setCurrentIndex(index);
    m_externalDevice->setEnabled(!names.isEmpty());
    m_externalDevice->setToolTip(index < 0 ? m_externalDevice->placeholderText() : m_externalDevice->currentText());
    refreshExternalReferenceStatus();
}

void NoiseReductionPage::refreshDirectionStatus()
{
    const auto percent = [](float part, bool enabled) {
        return enabled ? tr("%1%").arg(qRound(100.f * part)) : tr("关");
    };
    const bool b1 = m_settings.dualB1SuppressionCoefficient > 0;
    const bool b2 = m_settings.dualB2SuppressionCoefficient > 0;
    const auto a = m_settings.enhancedA;
    QStringList conflict;
    if (b1 && LiveResidualReferences::overlap(a, m_settings.suppressionB1) > 0.f)
        conflict << QStringLiteral("B1");
    if (b2 && LiveResidualReferences::overlap(a, m_settings.suppressionB2) > 0.f)
        conflict << QStringLiteral("B2");
    QStringList lines;
    if (!conflict.isEmpty()) {
        lines << tr("%1 与 A 靠得太近，手动抑制优先，A 的声音也会减弱。").arg(conflict.join(QStringLiteral("、")));
    }
    if (m_settings.monitorSource != NoiseSignalSource::Denoised) {
        lines << tr("请监听“降噪输出”以听到抑制效果。");
    }
    if (m_developerMode) {
        lines << tr("抑制覆盖　B1 %1　B2 %2　B3 %3")
            .arg(percent(m_coverage[0], b1), percent(m_coverage[1], b2),
                 percent(m_coverage[2], m_externalReference->isChecked()));
    }
    m_directionStatus->setText(lines.join(QLatin1Char('\n')));
    if (m_directionStatus->isHidden() != lines.isEmpty())
        m_noiseForm->setRowVisible(m_directionStatus, !lines.isEmpty());
}

void NoiseReductionPage::refreshExternalReferenceStatus()
{
    QStringList lines;
    const bool enabled = m_externalReference->isChecked();
    if (m_filePlayback) {
        if (!m_fileReference) {
            lines << tr("文件没有 B3 录音，仅使用阵列。");
        } else {
            lines << (m_simulatedReference ? tr("模拟 B3 · 来自阵列") : tr("文件内 B3 · 参考麦克风实录"));
        }
    } else if (enabled) {
        if (m_externalDevice->currentIndex() < 0) {
            lines << (m_settings.externalReferenceDeviceId.isEmpty() ? tr("请选择 B3 参考输入")
                                                                      : tr("已选 B3 未连接"));
        } else if (!m_externalCaptureError.isEmpty()) {
            lines << m_externalCaptureError;
        }
    }
    if (enabled && (m_filePlayback || lines.isEmpty())) {
        if (m_b3Measurement.isEmpty())
            lines << tr("等待 B3 音频");
        else if (m_developerMode)
            lines << m_b3Measurement;
    }
    m_externalStatus->setText(lines.join(QLatin1Char('\n')));
    if (m_externalStatus->isHidden() != lines.isEmpty())
        m_noiseForm->setRowVisible(m_externalStatus, !lines.isEmpty());
}

void NoiseReductionPage::updateExternalReferenceRoute()
{
    const QSignalBlocker blocker(m_externalReference);
    m_externalReference->setChecked(!m_profileFailed && (m_filePlayback
        ? m_fileReference && m_fileReferenceEnabled : m_settings.externalReferenceEnabled));
    m_externalReference->setEnabled(!m_profileFailed && (!m_filePlayback || m_fileReference));
    m_externalReference->setAccessibleName(m_filePlayback ? tr("启用文件内参考麦克风 B3") : tr("启用独立参考麦克风 B3"));
    m_noiseForm->setRowVisible(m_externalDevice, !m_filePlayback
        && (m_developerMode || m_settings.externalReferenceEnabled));
    refreshExternalReferenceDevices();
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
        if (selection != NoiseDirectionSelection::EnhancedA) {
            m_sidePreviewSelection = selection;
            m_sidePreviewTarget = target;
            if (!m_sidePreviewTimer.isActive()) m_sidePreviewTimer.start();
        }
        return;
    }
    m_settings = next;
    refreshDirectionMarkers();
    configure();
}

bool NoiseReductionPage::usesSpatialSpeechGain() const
{
    return m_settings.monitorSource == NoiseSignalSource::Denoised;
}

void NoiseReductionPage::updateMonitorGain()
{
    const bool spatial = usesSpatialSpeechGain();
    m_settings.monitorGainDb = spatial ? m_spatialSpeechMonitorGainDb : m_standardMonitorGainDb;
    m_monitorPanel->setDefaultGainDb(spatial ? 0.0 : m_defaultMonitorGainDb);
    m_monitorPanel->restore(m_settings);
}

void NoiseReductionPage::savePendingMonitorGain()
{
    if (m_monitorGainDirty && m_settingsStore) {
        m_settingsStore->saveMonitorGainDb(m_standardMonitorGainDb);
        m_settingsStore->saveSpatialSpeechMonitorGainDb(m_spatialSpeechMonitorGainDb);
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
    m_sidePreviewTimer.stop();
    refreshDirectionStatus();
    emit configureWorkerRequested(routedSettings(m_settings), AudioFrameDecoder::DefaultSampleRate);
    if (persist) {
        saveProcessingSettings();
    }
}

void NoiseReductionPage::saveProcessingSettings()
{
    if (m_settingsStore) {
        auto settings = m_settings;
        settings.monitorGainDb = m_standardMonitorGainDb;
        m_settingsStore->saveNoiseReduction(settings);
    }
}

bool NoiseReductionPage::eventFilter(QObject *watched, QEvent *event)
{
    if ((watched == m_beamOutlineScale || watched == m_externalGain || watched == m_trebleSoftening
         || watched == m_vowelRecovery) && event->type() == QEvent::Hide) {
        static_cast<ParameterSlider *>(watched)->setSliderDown(false);
    } else if (event->type() == QEvent::Wheel) {
        event->ignore();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

} // namespace MicArray
