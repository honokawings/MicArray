#pragma once

#include "app/appsettings.h"
#include "media/noisereductionworker.h"

#include <QThread>
#include <QTimer>
#include <QWidget>

#include <array>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QTabWidget;

namespace MicArray {

class ArrayLevelWidget;
class CoefficientPad;
class LiveLocalizationPage;
class MonitorOutputPanel;
class NoiseReductionVideoWidget;
class ParameterSlider;
class PowerSpectrumWidget;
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
    void setSessionPlayback(bool file, bool hasTrack, bool simulated);
    void setReferenceRecording(quint64 token);
    bool canRecordReference() const;
    void setEmptyVideoText(const QString &text);
    void setVideoFrame(const QImage &image, quint32 seconds, quint32 micros);
    void submitRawAudioFrame(const QByteArray &payload, quint32 seconds, quint32 micros,
                             const QByteArray &reference = {});
    NoiseReductionSettings currentSettings() const { return m_settings; }
    bool canAcceptAudioFrame() const;
    int pendingAudioFrames() const { return m_pendingAudioFrames; }
    quint64 submittedAudioFrames() const { return m_submittedAudioFrames; }
    quint64 droppedAudioFrames() const { return m_droppedAudioFrames; }

signals:
    void configureWorkerRequested(const NoiseReductionSettings &settings, int sampleRate);
    void workerActiveRequested(bool active);
    void referenceBlockReady(quint64 token, const QByteArray &pcm);
    void rawAudioFrameRequested(const QByteArray &payload, quint32 seconds, quint32 micros,
                                const QByteArray &reference);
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
    void configure(bool persist = true);
    void saveProcessingSettings();
    bool usesSpatialSpeechGain() const;
    void updateMonitorGain();
    void savePendingMonitorGain();
    void saveBeamOutlineScale();
    void advanceStreamGeneration();
    void moveDirection(NoiseDirectionSelection selection, const QPointF &point, bool finished);
    void refreshDirectionMarkers();
    void refreshExternalReferenceDevices();
    void refreshExternalReferenceStatus();
    void refreshDirectionStatus();
    void updateExternalReferenceRoute();

    AppSettings *m_settingsStore = nullptr;
    NoiseReductionSettings m_settings;
    QTimer m_sidePreviewTimer;
    ContinuousDirectionTarget m_sidePreviewTarget;
    NoiseDirectionSelection m_sidePreviewSelection = NoiseDirectionSelection::SuppressionB1;
    QThread m_workerThread;
    NoiseReductionWorker *m_worker = nullptr;
    bool m_active = false;
    bool m_filePlayback = false;
    bool m_fileReference = false;
    bool m_simulatedReference = false;
    bool m_fileReferenceEnabled = true;
    NoiseReductionSettings routedSettings(NoiseReductionSettings settings) const;
    int m_pendingAudioFrames = 0;
    quint64 m_submittedAudioFrames = 0;
    quint64 m_droppedAudioFrames = 0;
    quint64 m_streamGeneration = 0;
    QWidget *m_connectionSlot = nullptr;
    WorkspaceSplitter *m_columns = nullptr;
    WorkspaceSplitter *m_rightPanes = nullptr;
    WorkspaceSplitter *m_monitorPanes = nullptr;
    MonitorOutputPanel *m_monitorPanel = nullptr;
    double m_defaultMonitorGainDb = 0.0;
    double m_standardMonitorGainDb = 0.0;
    double m_spatialSpeechMonitorGainDb = 0.0;
    bool m_monitorGainDirty = false;
    QWidget *m_sourcePage = nullptr;
    QFormLayout *m_noiseForm = nullptr;
    bool m_developerMode = false;
    bool m_profileFailed = false;
    QLabel *m_spatialSpeechStatus = nullptr;
    QWidget *m_trebleRow = nullptr;
    QWidget *m_vowelRow = nullptr;
    ParameterSlider *m_trebleSoftening = nullptr;
    ParameterSlider *m_vowelRecovery = nullptr;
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
    QLabel *m_directionStatus = nullptr;
    std::array<float, 3> m_coverage{};
    QString m_externalCaptureError;
    QString m_b3Measurement;
    double m_defaultExternalGainDb = 0.0;
    QComboBox *m_directionSelectionCombo = nullptr;
};

} // namespace MicArray
