#pragma once

#include "app/appsettings.h"
#include "media/noisereductionworker.h"

#include <QThread>
#include <QWidget>

#include <array>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QPushButton;
class QSpinBox;
class QTabWidget;

namespace MicArray {

class ArrayLevelWidget;
class CoefficientPad;
class LiveLocalizationPage;
class MonitorOutputPanel;
class NoiseReductionVideoWidget;
class ParameterSlider;
class PowerSpectrumWidget;
class ProcessingNodeListWidget;
class WorkspaceSplitter;

class NoiseReductionPage : public QWidget
{
    Q_OBJECT

public:
    explicit NoiseReductionPage(AppSettings *settings, QWidget *parent = nullptr);
    ~NoiseReductionPage() override;

    QWidget *connectionSlot() const { return m_connectionSlot; }
    QWidget *sourcePage() const { return m_sourcePage; }
    QTabWidget *functionTabs() const { return m_controlTabs; }
    void resetPanelLayout();
    void setSliderDefaults(const SliderDefaults &defaults);
    void setArrayLevelRange(ArrayLevelRange range);
    void setDeveloperMode(bool enabled);
    void setActive(bool active);
    void setMonitorPaused(bool paused);
    void finishMonitorStream();
    void setEmptyVideoText(const QString &text);
    void setVideoFrame(const QImage &image, quint32 seconds, quint32 micros);
    void submitRawAudioFrame(const QByteArray &payload, quint32 seconds, quint32 micros);
    NoiseReductionSettings currentSettings() const { return m_settings; }
    bool canAcceptAudioFrame() const;
    int pendingAudioFrames() const { return m_pendingAudioFrames; }
    quint64 submittedAudioFrames() const { return m_submittedAudioFrames; }
    quint64 droppedAudioFrames() const { return m_droppedAudioFrames; }

signals:
    void configureWorkerRequested(const NoiseReductionSettings &settings, int sampleRate);
    void workerActiveRequested(bool active);
    void rawAudioFrameRequested(const QByteArray &payload, quint32 seconds, quint32 micros);
    void externalReferenceGainChanged(double gainDb);
    void warningRaised(const QString &message);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    static constexpr int MaximumPendingFrames = 32;

    void buildUi();
    QWidget *buildNoisePanel();
    void connectUi();
    void restoreSettings();
    void setBandPassCutoffs(double low, double high);
    void applyDeveloperSettings();
    void configure(bool persist = true);
    void savePendingMonitorGain();
    void saveBeamOutlineScale();
    void advanceStreamGeneration();
    void moveDirection(NoiseDirectionSelection selection, const QPointF &point, bool finished);
    void refreshNodeSummaries();
    void refreshDirectionMarkers();
    void refreshExternalReferenceDevices();
    void refreshExternalReferenceStatus();
    void updateExternalReferenceRoute();
    void updateNodeEditor();

    AppSettings *m_settingsStore = nullptr;
    NoiseReductionSettings m_settings;
    QThread m_workerThread;
    NoiseReductionWorker *m_worker = nullptr;
    bool m_active = false;
    int m_pendingAudioFrames = 0;
    quint64 m_submittedAudioFrames = 0;
    quint64 m_droppedAudioFrames = 0;
    quint64 m_streamGeneration = 0;
    QWidget *m_connectionSlot = nullptr;
    WorkspaceSplitter *m_columns = nullptr;
    WorkspaceSplitter *m_rightPanes = nullptr;
    WorkspaceSplitter *m_monitorPanes = nullptr;
    MonitorOutputPanel *m_monitorPanel = nullptr;
    bool m_monitorGainDirty = false;
    QWidget *m_sourcePage = nullptr;
    QFormLayout *m_noiseForm = nullptr;
    QWidget *m_nodeControls = nullptr;
    QPushButton *m_nodeOrderToggle = nullptr;
    QTabWidget *m_controlTabs = nullptr;
    LiveLocalizationPage *m_localization = nullptr;
    NoiseReductionVideoWidget *m_videoView = nullptr;
    PowerSpectrumWidget *m_spectrum = nullptr;
    ArrayLevelWidget *m_arrayLevels = nullptr;
    CoefficientPad *m_pad = nullptr;
    QWidget *m_beamOutlineRow = nullptr;
    ParameterSlider *m_beamOutlineScale = nullptr;
    int m_defaultOutlinePercent = BeamOutlineDefaultPercent;
    QCheckBox *m_externalReference = nullptr;
    QWidget *m_externalGainRow = nullptr;
    QComboBox *m_externalDevice = nullptr;
    ParameterSlider *m_externalGain = nullptr;
    QLabel *m_externalGainValue = nullptr;
    QLabel *m_externalStatus = nullptr;
    QString m_externalCaptureError;
    double m_defaultExternalGainDb = 0.0;
    QComboBox *m_directionSelectionCombo = nullptr;
    QCheckBox *m_bandPassEnabledCheck = nullptr;
    QComboBox *m_bandPassPresetCombo = nullptr;
    QDoubleSpinBox *m_bandPassLowSpin = nullptr;
    QDoubleSpinBox *m_bandPassHighSpin = nullptr;
    ProcessingNodeListWidget *m_processingNodeList = nullptr;
    std::array<QWidget *, 3> m_postProcessingEditors;
    QCheckBox *m_logMmseEnabledCheck = nullptr;
    QComboBox *m_logMmseFftSizeCombo = nullptr;
    QDoubleSpinBox *m_logMmseOverlapSpin = nullptr;
    QDoubleSpinBox *m_logMmsePriorSnrSpin = nullptr;
    QDoubleSpinBox *m_logMmseNoiseSmoothingSpin = nullptr;
    QDoubleSpinBox *m_logMmseMinimumGainSpin = nullptr;
    QCheckBox *m_agcEnabledCheck = nullptr;
    QDoubleSpinBox *m_agcTargetSpin = nullptr;
    QDoubleSpinBox *m_agcMaximumGainSpin = nullptr;
    QDoubleSpinBox *m_agcMaximumAttenuationSpin = nullptr;
    QDoubleSpinBox *m_agcAttackSpin = nullptr;
    QDoubleSpinBox *m_agcReleaseSpin = nullptr;
    QDoubleSpinBox *m_agcLimiterSpin = nullptr;
};

} // namespace MicArray
