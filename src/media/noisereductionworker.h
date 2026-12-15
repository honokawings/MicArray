#pragma once

#include "media/audiomonitorbuffer.h"
#include "media/fractionaldelaybeamformer.h"
#include "media/noisereductionframedecoder.h"
#include "media/noisereductiontypes.h"
#include "media/automaticgaincontrol.h"
#include "media/bandpassfilter.h"
#include "media/logmmseprocessor.h"
#include "media/spatialspeechfilter.h"
#include "media/wienernoisereducer.h"

#include <QAudioFormat>
#include <QAudioSink>
#include <QByteArray>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <array>
#include <deque>
#include <memory>

namespace MicArray {

class NoiseReductionWorker : public QObject
{
    Q_OBJECT

public:
    explicit NoiseReductionWorker(QObject *parent = nullptr);

    static QVector<float> powerSpectrumDbfs(const QVector<float> &samples,
                                            int sampleRate);
    static QByteArray pcm16WithGain(const QVector<float> &samples,
                                    double gainDb);
    // The clarity monitor holds 2 ms for peak anticipation. Finish drains it.
    QByteArray pcm16ForMonitor(const QVector<float> &samples, bool finish = false);

public slots:
    void configure(const NoiseReductionSettings &settings, int sampleRate);
    void setActive(bool active);
    void setMonitorPaused(bool paused);
    void setMonitorGainDb(double gainDb);
    void setExternalReferenceGainDb(double gainDb);
    void appendExternalReferencePcm(const QByteArray &pcm, const QAudioFormat &format);
    void externalReferenceInputChanged();
    void setFilePlayback(bool playback);
    void processSessionFrame(const QByteArray &payload, quint32 seconds, quint32 micros, const QByteArray &reference);
    void setReferenceRecording(quint64 token) { m_recordingToken = token; }
    void finishMonitorStream();
    void setStreamGeneration(quint64 generation) { m_streamGeneration = generation; }
    void setRecordingStages(
        const QVector<NoiseReductionDataFlowStage> &stages);
    void processRawFrame(const QByteArray &payload,
                         quint32 timestampSeconds,
                         quint32 timestampMicros);
    void shutdown();

signals:
    void frameConsumed();
    void referenceBlockReady(quint64 token, const QByteArray &pcm);
    void plotFrameReady(const NoiseReductionPlotFrame &frame);
    void elementLevelsReady(quint64 streamGeneration, const QVector<float> &levelsDbfs);
    void recordingFrameReady(const NoiseReductionRecordingFrame &frame);
    void warningRaised(const QString &message);
    void statusChanged(const QString &message);
    void spatialSpeechProfileStatusChanged(const QString &path, bool loaded, const QString &error);
    void externalReferenceCaptureRequested(bool enabled, const QString &preferredName, int sampleRate,
                                           const QByteArray &preferredId, bool independent);
    void directionCoverageChanged(float b1, float b2, float b3);
    void b3MeasurementChanged(bool receiving, float inputDbfs, float marginalDb);
    void externalReferenceStatusChanged(const QString &message);

private:
    struct SampleTimestampSegment {
        qint64 originTimestampMicroseconds = 0;
        qint64 sampleOffset = 0;
        qsizetype sampleCount = 0;
    };

    static constexpr int PlotFftSize = 2048;
    static constexpr int MaximumWaveformSamples = 4096;
    static constexpr qint64 PlotIntervalMicroseconds = 50000;

    static int sourceIndex(NoiseSignalSource source);
    static const QVector<float> &sourceSamples(
        NoiseSignalSource source,
        const NoiseReductionInputFrame &input,
        const QVector<float> &denoised);
    void appendHistory(NoiseSignalSource source, const QVector<float> &samples);
    NoiseReductionPlotSeries plotSeries(NoiseSignalSource source) const;
    void writeMonitorSamples(const QVector<float> &samples, bool finish = false);
    void pumpMonitorOutput();
    void publishPlot(qint64 timestamp);
    void publishElementLevels();
    void restoreRawChannelHistory();
    void ensureAudioOutput();
    void closeAudioOutput();
    void resetProcessing();
    void updateExternalReferenceCapture();
    void clearExternalReferencePcm();
    void resetReducedAudio();
    bool spatialSpeechActive() const;
    QVector<float> completeSuppression(QVector<float> samples);
    QVector<float> applyPostProcessing(
        QVector<float> samples,
        std::array<QVector<float>, 4> *capturedStages);
    void publishRecordingFrame(
        const std::array<QVector<float>, 4> &capturedStages,
        const std::deque<SampleTimestampSegment> &capturedTimeline);
    void appendInputTimeline(
        quint32 timestampSeconds,
        quint32 timestampMicros,
        qsizetype sampleCount);
    std::deque<SampleTimestampSegment> takeInputTimeline(
        qsizetype sampleCount);
    static qsizetype timelineSampleCount(
        const std::deque<SampleTimestampSegment> &timeline);
    static void discardTimelineSamples(
        std::deque<SampleTimestampSegment> *timeline,
        qsizetype sampleCount);
    qint64 segmentTimestampMicroseconds(
        const SampleTimestampSegment &segment) const;
    void clearRecordingBuffers();

    NoiseReductionSettings m_settings;
    int m_sampleRate = 48000;
    bool m_active = false;
    bool m_shutdown = false;
    quint64 m_streamGeneration = 0;
    qint64 m_lastPlotTimestamp = -1;
    qint64 m_lastLevelTimestamp = -1;
    qint64 m_latestInputTimestamp = -1;
    int m_levelSampleCount = 0;
    AudioFrameDecoder::ElementEnergy m_elementEnergy {};
    std::deque<QByteArray> m_recentRawFrames;
    NoiseReductionFrameDecoder m_decoder;
    FractionalDelayBeamformer m_beamformer;
    SpatialSpeechFilter m_spatialSpeechFilter;
    bool m_spatialSpeechLoaded = false;
    WienerNoiseReducer m_reducer;
    BandPassFilter m_bandPassFilter;
    LogMmseProcessor m_logMmseProcessor;
    AutomaticGainControl m_automaticGainControl;
    std::array<QVector<float>, 5> m_history;
    QSet<NoiseReductionDataFlowStage> m_recordingStageSet;
    QVector<NoiseReductionDataFlowStage> m_recordingStages;
    std::array<QVector<float>, 4> m_recordingBuffers;
    std::deque<SampleTimestampSegment> m_inputTimeline;
    std::deque<SampleTimestampSegment> m_recordingTimeline;
    struct MonitorLimiter {
        static constexpr int Rate = LiveDirectionalBeamformer::SampleRate;
        static constexpr int LookAhead = Rate / 500;
        std::array<double, LookAhead> signal{}, reductions{};
        int cursor = 0;
        int pending = 0;
        int hold = 0;
        double reduction = 0.0;
    };
    MonitorLimiter m_monitorLimiter;
    AudioMonitorBuffer m_monitorBuffer;
    QAudioFormat m_audioFormat;
    std::unique_ptr<QAudioSink> m_audioSink;
    QIODevice *m_audioOutput = nullptr;
    bool m_audioOutputAttempted = false;
    bool m_filePlayback = false;
    bool m_lastFrameHadReference = false;
    quint64 m_recordingToken = 0;
    bool m_monitorPaused = false;
    bool m_monitorFinishing = false;
    QTimer *m_monitorDrainTimer = nullptr;
    bool m_monitorOverflowWarningActive = false;
    bool m_raw48InvalidWarningActive = false;
    bool m_streamFinished = false;
    qint64 m_b3StatusTime = -1;
    QAudioFormat m_referenceFormat;
    QByteArray m_partialReferenceFrame;
    std::deque<float> m_referenceSamples;
    int m_nextReferencePhase = 0;
    float m_previousReferenceSample = 0.0f;
    double m_externalGain = 1.0;
};

} // namespace MicArray
