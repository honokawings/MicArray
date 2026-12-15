#include <QtTest/QtTest>

#include <QBuffer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtEndian>

#include <complex>
#include <bit>
#include <limits>
#include <memory>
#include <numbers>
#include <random>

#include "analysis/arraygeometry.h"
#include "control/directioncontrolmapper.h"
#include "media/audioframedecoder.h"
#include "media/audiomonitorbuffer.h"
#include "media/automaticgaincontrol.h"
#include "media/audioprocessor.h"
#include "media/audiorecorder.h"
#include "media/bandpassfilter.h"
#include "media/channelgainprocessor.h"
#include "media/externalreferenceinput.h"
#include "media/fractionaldelaybeamformer.h"
#include "media/gainprofilestore.h"
#include "media/logmmseprocessor.h"
#include "media/videodecoder.h"
#include "media/mediaframequeue.h"
#include "media/multichannelwavwriter.h"
#include "media/noisereductionframedecoder.h"
#include "media/noisereductiontypes.h"
#include "media/noisereductionworker.h"
#include "media/wienernoisereducer.h"

using namespace MicArray;

namespace {

void putSample(QByteArray &payload, int samplePoint, int channel, qint32 sample)
{
    const int offset = samplePoint * AudioFrameDecoder::BytesPerSamplePoint
        + channel * AudioFrameDecoder::BytesPerChannel;
    qToLittleEndian(sample, reinterpret_cast<uchar *>(payload.data() + offset));
}

qint32 readSample(const QByteArray &payload, int samplePoint, int channel)
{
    const int offset = samplePoint * AudioFrameDecoder::BytesPerSamplePoint
        + channel * AudioFrameDecoder::BytesPerChannel;
    return qFromLittleEndian<qint32>(
        reinterpret_cast<const uchar *>(payload.constData() + offset));
}

double rootMeanSquareError(const QVector<float> &actual,
                           const QVector<float> &expected,
                           int skipSamples)
{
    const int count = std::min(actual.size(), expected.size());
    double sum = 0.0;
    int used = 0;
    for (int index = skipSamples; index < count; ++index) {
        const double difference =
            static_cast<double>(actual.at(index) - expected.at(index));
        sum += difference * difference;
        ++used;
    }
    return used > 0 ? std::sqrt(sum / static_cast<double>(used)) : 0.0;
}

double toneAmplitude(const QVector<float> &samples,
                     double frequencyHz,
                     int sampleRate,
                     int skipSamples)
{
    double sine = 0.0;
    double cosine = 0.0;
    int used = 0;
    for (int index = skipSamples; index < samples.size(); ++index) {
        const double phase =
            2.0 * std::numbers::pi * frequencyHz * index / sampleRate;
        sine += samples.at(index) * std::sin(phase);
        cosine += samples.at(index) * std::cos(phase);
        ++used;
    }
    return used > 0
        ? 2.0 * std::hypot(sine, cosine) / static_cast<double>(used)
        : 0.0;
}

double rootMeanSquare(const QVector<float> &samples, int skipSamples)
{
    double power = 0.0;
    int count = 0;
    for (int index = skipSamples; index < samples.size(); ++index) {
        const double sample = samples.at(index);
        power += sample * sample;
        ++count;
    }
    return count > 0
        ? std::sqrt(power / static_cast<double>(count)) : 0.0;
}

QByteArray planeWavePayload(qint64 firstSample,
                            double azimuthDegrees,
                            double elevationDegrees,
                            double frequencyHz,
                            double amplitude = 0.35)
{
    constexpr double SoundSpeedMetresPerSecond = 343.0;
    constexpr int SampleRate = 48000;
    const double azimuth = qDegreesToRadians(azimuthDegrees);
    const double elevation = qDegreesToRadians(elevationDegrees);
    const double directionX = std::sin(azimuth) * std::cos(elevation);
    const double directionY = std::sin(elevation);
    const double directionZ = std::cos(azimuth) * std::cos(elevation);
    const QVector<MicrophonePosition> microphones = createDefaultArrayGeometry();
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    for (int sample = 0; sample < AudioFrameDecoder::SamplesPerFrame; ++sample) {
        for (int channel = 0; channel < microphones.size(); ++channel) {
            const MicrophonePosition &microphone = microphones.at(channel);
            const double propagationSamples =
                (microphone.xMeters * directionX
                 + microphone.yMeters * directionY
                 + microphone.zMeters * directionZ)
                * SampleRate / SoundSpeedMetresPerSecond;
            const double phase =
                2.0 * std::numbers::pi * frequencyHz
                * (static_cast<double>(firstSample + sample) - propagationSamples)
                / SampleRate;
            const qint32 pcm24 = static_cast<qint32>(
                std::lround(amplitude * std::sin(phase) * 32768.0));
            putSample(payload, sample, channel, pcm24 * 256);
        }
    }
    return payload;
}

QByteArray constantArrayPayload(float value)
{
    const qint32 pcm24 = static_cast<qint32>(
        std::lround(static_cast<double>(value) * 32768.0));
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    for (int sample = 0; sample < AudioFrameDecoder::SamplesPerFrame; ++sample) {
        for (int channel = 0; channel < AudioFrameDecoder::ChannelCount; ++channel) {
            putSample(payload, sample, channel, pcm24 * 256);
        }
    }
    return payload;
}

int firstNonZeroSample(const QVector<float> &samples)
{
    for (int index = 0; index < samples.size(); ++index) {
        if (std::abs(samples.at(index)) > 1.0e-6f) {
            return index;
        }
    }
    return -1;
}

void fillChannelSamples(QByteArray &payload, int channel, qint32 sample)
{
    for (int samplePoint = 0; samplePoint < AudioFrameDecoder::SamplesPerFrame; ++samplePoint) {
        putSample(payload, samplePoint, channel, sample);
    }
}

quint16 readLe16(const QByteArray &bytes, int offset)
{
    return qFromLittleEndian<quint16>(reinterpret_cast<const uchar *>(bytes.constData() + offset));
}

quint32 readLe32(const QByteArray &bytes, int offset)
{
    return qFromLittleEndian<quint32>(reinterpret_cast<const uchar *>(bytes.constData() + offset));
}

class FailingWriteFile : public QFile
{
public:
    FailingWriteFile(const QString &path, int failingWriteCall, bool shortWrite)
        : QFile(path)
        , m_failingWriteCall(failingWriteCall)
        , m_shortWrite(shortWrite)
    {
    }

protected:
    qint64 writeData(const char *data, qint64 length) override
    {
        ++m_writeCalls;
        if (m_writeCalls == m_failingWriteCall) {
            if (!m_shortWrite) {
                setErrorString(QStringLiteral("Injected write failure"));
                return -1;
            }
            const qint64 partial = length / 2;
            return QFile::writeData(data, partial);
        }
        return QFile::writeData(data, length);
    }

private:
    int m_failingWriteCall = 0;
    int m_writeCalls = 0;
    bool m_shortWrite = false;
};

class BlockingWriteFile : public QFile
{
public:
    BlockingWriteFile(const QString &path,
                      QSemaphore *writeEntered,
                      QSemaphore *allowWrite)
        : QFile(path)
        , m_writeEntered(writeEntered)
        , m_allowWrite(allowWrite)
    {
    }

protected:
    qint64 writeData(const char *data, qint64 length) override
    {
        ++m_writeCalls;
        if (m_writeCalls == 2) {
            m_writeEntered->release();
            m_allowWrite->acquire();
        }
        return QFile::writeData(data, length);
    }

private:
    QSemaphore *m_writeEntered = nullptr;
    QSemaphore *m_allowWrite = nullptr;
    int m_writeCalls = 0;
};

}

class MediaTest : public QObject
{
    Q_OBJECT

private slots:
    void decodesJpegPayload();
    void reportsInvalidJpegPayload();
    void configuresAudioFormat();
    void calculatesAudioPeakLevel();
    void decodesFortyEightChannelFrame();
    void extractsSelectedChannelForPlayback();
    void normalizesArrayAmplitudeWindow();
    void appliesChannelShiftsWithSaturation();
    void accumulatesClipCountsOnlyForClippedSamples();
    void preservesUntargetedGainChannels();
    void rejectsInvalidGainPayload();
    void rejectsSampleRateWithZeroFrameDuration();
    void rejectsInvalidGainConfigurationAtomically();
    void automaticGainAttacksStrongChannelIndependently();
    void automaticGainHonorsReleaseHoldAndStep();
    void automaticGainAccumulatesTruncatedFrameDurationAt48kHz();
    void automaticGainLongFrameDoesNotOvershootThresholds();
    void automaticGainRaisesSilenceToMaximum();
    void changingOneGainChannelPreservesOtherAgcState();
    void savesAndLoadsGainProfileWithAllChannels();
    void rejectsInvalidGainProfileDocuments();
    void rejectsGainProfileShapeAndTypeViolations();
    void keepsExistingGainProfileWhenSaveFails();
    void keepsExistingGainProfileWhenAtomicCommitFails();
    void reportsUnwritableGainProfileTarget();
    void boundedFrameQueueDropsOldestAudioFrame();
    void singleFrameQueueKeepsLatestVideoFrame();
    void boundsPcm16MonitorBufferAndPreservesUnreadSuffix();
    void mediaProcessorsSignalCompletionForInvalidFrames();
    void audioProcessorDistributesGainAdjustedFrame();
    void recordsOnlyGainAdjustedAudioFrames();
    void writesSelectedChannelsToExtensibleWav();
    void rollsWavSegmentsOnWholeFrameBoundaries();
    void rejectsInvalidRecordingPayload();
    void rejectsInvalidRecordingSettingsAndRepeatedLifecycle();
    void keepsManifestConsistentAfterShortWrite();
    void keepsManifestConsistentAfterHeaderFinalizeFailure();
    void keepsUndeletableDamagedSegmentVisibleInManifest();
    void rejectsExistingRecordingArtifacts();
    void reservesManifestBeforeCreatingWav();
    void recordsUndeletableInitialHeaderFailure();
    void recordsAudioFramesAsynchronously();
    void recorderRejectsInvalidPayloadBeforeQueueing();
    void recorderBoundsPendingFrameCount();
    void recordsGainMetadataInManifest();
    void rejectsInvalidAndRepeatedRecorderStarts();
    void stopsRecordingOnQueueOverflow();
    void preservesFormatFailureAfterQueuedFramesAndStop();
    void preservesAsynchronousStartFailureAfterImmediateStop();
    void recordsNoiseReductionStagesInCombinedWav();
    void recordsNoiseReductionStagesAsSeparateTracks();
    void stopsAllSeparateWritersWhenSecondWriterAppendFails();
    void preservesArrayTrackLabelsWhenSortingSeparateChannels();
    void rejectsMisalignedNoiseReductionFramesBeforeQueueing();
    void boundsNoiseReductionQueueByPackedTrackBytes();
    void compactsNoiseFrameBeforeQueuedCapture();
    void stopAndWaitPreservesQueuedAppendFailure();
    void rejectsNonFiniteNoiseReductionSamples();
    void mapsNoiseReductionStagesToStableRecordingTracks();
    void mapsNoiseReductionDirectionsToSixControlInterfaces();
    void quantizesContinuousNoiseDirectionsOnlyAtControlBoundary();
    void clampsAndRejectsInvalidNoiseReductionDirectionMappings();
    void referenceContourMatchesHalfPowerOfRaw48Array();
    void beamformerProcessesFrontToneAndDecodesFirstElement();
    void beamformerSaturatesRaw48SamplesLikeFrameDecoder();
    void beamformerPreservesDirectionSignAndFractionalDelaySelectivity();
    void beamformerKeepsAllDirectionsOnOneAbsoluteTimebase();
    void beamformerDoesNotQuantizeDirectionsAtControlBoundary();
    void beamformerUsesCommonReferenceAndPreservesFrameHistory();
    void beamformerClampsAndFallsBackFromInvalidDirections();
    void beamformerBoundsPublicSampleRate();
    void beamformerRejectsWrongPayloadSizeWithoutResettingHistory();
    void decodesOnlyFirstFourNoiseReductionChannels();
    void rejectsInvalidNoiseReductionPayload();
    void suppressesOneAndTwoReferenceComponentsWithWienerFilter();
    void appliesFixedWienerCoefficientsIndependently();
    void changingCoefficientsKeepsTheCurrentAudioWindow();
    void keepsWienerOutputFiniteForSilentAndDegenerateReferences();
    void flushesExactlyTheRemainingWienerSamples();
    void offlineShortClipPublishesFinalMonitorData_data();
    void offlineShortClipPublishesFinalMonitorData();
    void appliesAndResetsFourthOrderBandPassFilter();
    void logMmseProducesFiniteChunkIndependentStreamingOutput();
    void logMmseRejectsInvalidConfigurationAndKeepsSilenceStable();
    void automaticGainControlConvergesAndLimitsOutput();
    void automaticGainControlRejectsInvalidConfiguration();
    void noiseReductionWorkerCapturesRequestedBypassedStages();
    void spatialSpeechPreservesRawAmplitudeAndLastHop();
    void speechPostfilterPreservesPhaseAndProtectsTargetDirection_data();
    void speechPostfilterPreservesPhaseAndProtectsTargetDirection();
    void switchingLiveSpeechModesPreservesPendingSamples();
    void liveReferencesProtectAAndRecoverWithoutUsb_data();
    void broadbandReferenceSelectsSpatialRejectionWithoutPointMarkers();
    void liveReferencesProtectAAndRecoverWithoutUsb();
    void liveSideReferencesPreserveWeakSpeech();
    void clarityKeepsOnAxisHarmonicsWithLeakedUsb();
    void clarityLimitsCascadedSpectralTilt();
    void claritySoftensSustainedEdgeWithoutRetuning();
    void clarityTunesTrebleAndVowelsIndependently();
    void clarityKeepsNarrowTargetBesideBroadbandReference();
    void clarityDistinguishesRumbleFromVoicedBass();
    void clarityManualMarkerOverridesOnlyItsSelectedDirection();
    void liveSuppressionFollowsMovedMarker_data();
    void liveSuppressionFollowsMovedMarker();
    void unrelatedReferenceDoesNotLockAtStartup();
    void liveBackgroundProtectsHarmonicsAndLeavesUpperBandUnchanged();
    void liveSpeechPreservesOnAxisPhaseAfterRetarget_data();
    void liveSpeechPreservesOnAxisPhaseAfterRetarget();
    void liveSpeechKeepsInterferenceDownThroughBriefPauses();
    void noiseReductionWorkerCapturesConfiguredPostProcessingOrder();
    void noiseReductionWorkerStopsCapturingWhenStagesAreCleared();
    void noiseReductionWorkerKeepsFpgaLogicalChannelMapping();
    void externalReferenceSelectsTheFirstMatchingInput();
    void recordedB3IsIsolatedFromLiveCaptureAndClearsOnGap();
    void b3ArchiveTapRequiresConsentAndIgnoresListeningGain();
    void externalReferenceConvertsPartialStereoPacketsAndClearsStaleAudio();
    void externalReferenceReplacesOnlyB2InTheProcessingChain();
    void noiseReductionWorkerUsesSoftwareBeamformingDirections();
    void noiseReductionWorkerKeepsHistoryAcrossAngleChanges();
    void noiseReductionWorkerResetsBeamformerAfterDeactivate();
    void noiseReductionWorkerResetsBeamformerAfterEnableChange();
    void noiseReductionWorkerResetsAfterInputModeChange();
    void noiseReductionWorkerResetsAfterSampleRateChange();
    void noiseReductionWorkerRejectsInvalidDirectFrameAndContinues();
    void noiseReductionWorkerResetsRaw48WarningLatchAtEpochBoundaries();
    void noiseReductionWorkerConsumesRawFramesAndPublishesSelectedSources();
    void rawMonitorShowsFirstMicrophoneBeforeDenoisingIsReady();
    void rawChannelChangeRebuildsPausedSpectrumAndDropsOldAudio();
    void reportsAbsoluteArrayRmsWhileMonitoringIsOff();
    void changingMonitorGainPreservesAudioAlreadyQueuedForOutput();
    void filtersDenoisedWorkerOutputWhileMonitoringIsDisabled();
    void noiseReductionWorkerHonorsPostProcessingOrder();
    void computesNoiseReductionSpectrumAndSaturatingMonitorGain();
    void clarityMonitorLimitsPeaksAcrossBlocksAndRestoresQuietSamples_data();
    void clarityMonitorLimitsPeaksAcrossBlocksAndRestoresQuietSamples();
};

void MediaTest::decodesJpegPayload()
{
    QImage image(8, 6, QImage::Format_RGB32);
    image.fill(Qt::red);
    QByteArray payload;
    QBuffer buffer(&payload);
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(image.save(&buffer, "JPG"));

    VideoDecoder decoder;
    QSignalSpy frameSpy(&decoder, &VideoDecoder::frameReady);

    QVERIFY(decoder.decodeJpeg(payload, 1, 2));
    QCOMPARE(frameSpy.count(), 1);
    QCOMPARE(decoder.lastFrame().size(), QSize(8, 6));
}

void MediaTest::reportsInvalidJpegPayload()
{
    VideoDecoder decoder;
    QSignalSpy errorSpy(&decoder, &VideoDecoder::decodeError);

    QVERIFY(!decoder.decodeJpeg(QByteArray("not-jpeg"), 1, 2));
    QCOMPARE(errorSpy.count(), 1);
    QCOMPARE(decoder.failedFrames(), 1);
}

void MediaTest::configuresAudioFormat()
{
    AudioProcessor processor;
    processor.configure({48000, 48, 12, 100, false});

    QCOMPARE(processor.format().sampleRate(), 48000);
    QCOMPARE(processor.format().channelCount(), 1);
    QCOMPARE(processor.format().sampleFormat(), QAudioFormat::Int16);
}

void MediaTest::calculatesAudioPeakLevel()
{
    AudioProcessor processor;
    processor.configure({16000, 1, false});
    QSignalSpy levelSpy(&processor, &AudioProcessor::levelChanged);
    QByteArray payload;
    const qint16 samples[] = {0, 16384, -32768};
    payload.append(reinterpret_cast<const char *>(samples), sizeof(samples));

    processor.processPcmFrame(payload, 3, 4);

    QCOMPARE(levelSpy.count(), 1);
    QCOMPARE(processor.bytesReceived(), static_cast<qint64>(sizeof(samples)));
    QVERIFY(processor.peakLevel() > 0.99);
}

void MediaTest::decodesFortyEightChannelFrame()
{
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    for (int samplePoint = 0; samplePoint < AudioFrameDecoder::SamplesPerFrame; ++samplePoint) {
        for (int channel = 0; channel < AudioFrameDecoder::ChannelCount; ++channel) {
            putSample(payload, samplePoint, channel, channel + 1 + samplePoint);
        }
    }

    AudioFrameDecoder decoder;
    const DecodedAudioFrame frame = decoder.decode(payload, 7, 8);

    QVERIFY(frame.valid);
    QCOMPARE(frame.samples.size(), AudioFrameDecoder::ChannelCount);
    QCOMPARE(frame.samplePoints, AudioFrameDecoder::SamplesPerFrame);
    QCOMPARE(frame.samples.at(0), 200);
    QCOMPARE(frame.samples.at(47), 247);
    QCOMPARE(frame.amplitudes.at(0), 100.5);
    QCOMPARE(frame.timestampSeconds, 7u);
    QCOMPARE(frame.timestampMicros, 8u);
}

void MediaTest::appliesChannelShiftsWithSaturation()
{
    ChannelGainProcessor processor;
    GainConfiguration configuration;
    configuration.shifts[0] = 1;
    configuration.shifts[1] = -1;
    configuration.shifts[2] = -1;
    configuration.shifts[3] = 1;
    configuration.shifts[4] = 1;
    QString error;
    QVERIFY2(processor.setConfiguration(configuration, &error), qPrintable(error));

    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    putSample(payload, 0, 0, 123);
    putSample(payload, 0, 1, 9);
    putSample(payload, 0, 2, -3);
    putSample(payload, 0, 3, std::numeric_limits<qint32>::max());
    putSample(payload, 0, 4, std::numeric_limits<qint32>::min());

    const GainProcessResult result = processor.process(payload, 48000);

    QVERIFY2(result.valid, qPrintable(result.error));
    QCOMPARE(result.payload.size(), AudioFrameDecoder::FramePayloadBytes);
    QCOMPARE(readSample(result.payload, 0, 0), qint32(246));
    QCOMPARE(readSample(result.payload, 0, 1), qint32(4));
    QCOMPARE(readSample(result.payload, 0, 2), qint32(-2));
    QCOMPARE(readSample(result.payload, 0, 3), std::numeric_limits<qint32>::max());
    QCOMPARE(readSample(result.payload, 0, 4), std::numeric_limits<qint32>::min());
    QCOMPARE(result.snapshot.clipCounts.at(3), quint64(1));
    QCOMPARE(result.snapshot.clipCounts.at(4), quint64(1));
}

void MediaTest::accumulatesClipCountsOnlyForClippedSamples()
{
    ChannelGainProcessor processor;
    GainConfiguration configuration;
    configuration.shifts[0] = 1;
    QVERIFY(processor.setConfiguration(configuration));

    QByteArray first(AudioFrameDecoder::FramePayloadBytes, char(0));
    putSample(first, 0, 0, std::numeric_limits<qint32>::max());
    putSample(first, 1, 0, std::numeric_limits<qint32>::min());
    putSample(first, 2, 0, 1'073'741'823);
    putSample(first, 0, 1, std::numeric_limits<qint32>::max());
    GainProcessResult result = processor.process(first, 48000);
    QCOMPARE(result.snapshot.clipCounts.at(0), quint64(2));
    QCOMPARE(result.snapshot.clipCounts.at(1), quint64(0));

    QByteArray second(AudioFrameDecoder::FramePayloadBytes, char(0));
    putSample(second, 17, 0, std::numeric_limits<qint32>::max());
    putSample(second, 18, 0, 1000);
    result = processor.process(second, 48000);
    QCOMPARE(result.snapshot.clipCounts.at(0), quint64(3));

    const QByteArray noClipping(AudioFrameDecoder::FramePayloadBytes, char(1));
    result = processor.process(noClipping, 48000);
    QCOMPARE(result.snapshot.clipCounts.at(0), quint64(3));
    QCOMPARE(result.snapshot.clipCounts.at(1), quint64(0));
}

void MediaTest::preservesUntargetedGainChannels()
{
    ChannelGainProcessor processor;
    GainConfiguration configuration;
    configuration.shifts[17] = 1;
    QVERIFY(processor.setConfiguration(configuration));

    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    for (int samplePoint = 0; samplePoint < AudioFrameDecoder::SamplesPerFrame; ++samplePoint) {
        for (int channel = 0; channel < AudioFrameDecoder::ChannelCount; ++channel) {
            putSample(payload, samplePoint, channel, samplePoint * 1000 + channel);
        }
    }

    const GainProcessResult result = processor.process(payload, 48000);

    QVERIFY2(result.valid, qPrintable(result.error));
    for (int samplePoint = 0; samplePoint < AudioFrameDecoder::SamplesPerFrame; ++samplePoint) {
        for (int channel = 0; channel < AudioFrameDecoder::ChannelCount; ++channel) {
            const qint32 expected = channel == 17
                ? (samplePoint * 1000 + channel) * 2
                : samplePoint * 1000 + channel;
            QCOMPARE(readSample(result.payload, samplePoint, channel), expected);
        }
    }
}

void MediaTest::rejectsInvalidGainPayload()
{
    ChannelGainProcessor processor;

    const GainProcessResult result = processor.process(QByteArray(38399, char(0)), 48000);

    QVERIFY(!result.valid);
    QVERIFY(result.payload.isEmpty());
    QVERIFY(result.error.contains(QStringLiteral("38400")));
}

void MediaTest::rejectsSampleRateWithZeroFrameDuration()
{
    ChannelGainProcessor processor;
    const QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));

    const GainProcessResult result = processor.process(payload, 200'000'001);

    QVERIFY(!result.valid);
    QVERIFY(result.payload.isEmpty());
    QVERIFY(result.error.contains(QStringLiteral("duration"), Qt::CaseInsensitive));
    QVERIFY(result.error.contains(QStringLiteral("microsecond"), Qt::CaseInsensitive));
}

void MediaTest::rejectsInvalidGainConfigurationAtomically()
{
    ChannelGainProcessor processor;
    GainConfiguration initial;
    initial.shifts[0] = 2;
    initial.automatic[1] = true;
    QVERIFY(processor.setConfiguration(initial));

    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    fillChannelSamples(payload, 0, std::numeric_limits<qint32>::max());
    fillChannelSamples(payload, 1, 107'374'182);
    for (int frame = 0; frame < 4; ++frame) {
        QVERIFY(processor.process(payload, 2000).valid);
    }

    const GainConfiguration baselineConfiguration = processor.configuration();
    const GainSnapshot baselineSnapshot = processor.snapshot();
    QCOMPARE(baselineSnapshot.clipCounts.at(0), quint64(800));

    QList<QPair<GainConfiguration, QString>> invalidConfigurations;
    GainConfiguration invalid = baselineConfiguration;
    invalid.shifts.resize(GainConfiguration::ChannelCount - 1);
    invalidConfigurations.append({invalid, QStringLiteral("shifts")});
    invalid = baselineConfiguration;
    invalid.automatic.append(false);
    invalidConfigurations.append({invalid, QStringLiteral("Automatic")});
    invalid = baselineConfiguration;
    invalid.shifts[47] = 9;
    invalidConfigurations.append({invalid, QStringLiteral("shift")});
    invalid = baselineConfiguration;
    invalid.upperPeakRatio = std::numeric_limits<double>::quiet_NaN();
    invalidConfigurations.append({invalid, QStringLiteral("upper")});
    invalid = baselineConfiguration;
    invalid.lowerPeakRatio = std::numeric_limits<double>::infinity();
    invalidConfigurations.append({invalid, QStringLiteral("lower")});
    invalid = baselineConfiguration;
    invalid.upperPeakRatio = 1.01;
    invalidConfigurations.append({invalid, QStringLiteral("upper")});
    invalid = baselineConfiguration;
    invalid.lowerPeakRatio = -0.01;
    invalidConfigurations.append({invalid, QStringLiteral("lower")});
    invalid = baselineConfiguration;
    invalid.lowerPeakRatio = invalid.upperPeakRatio;
    invalidConfigurations.append({invalid, QStringLiteral("lower")});
    invalid = baselineConfiguration;
    invalid.releaseHoldMs = 0;
    invalidConfigurations.append({invalid, QStringLiteral("hold")});
    invalid = baselineConfiguration;
    invalid.releaseStepMs = -1;
    invalidConfigurations.append({invalid, QStringLiteral("step")});

    for (const auto &[candidate, errorFragment] : invalidConfigurations) {
        QString error;
        QVERIFY(!processor.setConfiguration(candidate, &error));
        QVERIFY2(error.contains(errorFragment, Qt::CaseInsensitive), qPrintable(error));
        QVERIFY(processor.configuration() == baselineConfiguration);
        QCOMPARE(processor.snapshot().shifts, baselineSnapshot.shifts);
        QCOMPARE(processor.snapshot().automatic, baselineSnapshot.automatic);
        QCOMPARE(processor.snapshot().inputPeakRatios, baselineSnapshot.inputPeakRatios);
        QCOMPARE(processor.snapshot().outputPeakRatios, baselineSnapshot.outputPeakRatios);
        QCOMPARE(processor.snapshot().clipCounts, baselineSnapshot.clipCounts);
    }

    GainProcessResult result;
    for (int frame = 0; frame < 4; ++frame) {
        result = processor.process(payload, 2000);
    }
    QCOMPARE(result.snapshot.shifts.at(1), 1);
    QCOMPARE(result.snapshot.clipCounts.at(0), quint64(1600));
}

void MediaTest::automaticGainAttacksStrongChannelIndependently()
{
    ChannelGainProcessor processor;
    GainConfiguration configuration;
    configuration.automatic[0] = true;
    configuration.automatic[1] = true;
    QVERIFY(processor.setConfiguration(configuration));

    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    fillChannelSamples(payload, 0, 1'932'735'283);
    fillChannelSamples(payload, 1, 1'073'741'824);

    const GainProcessResult result = processor.process(payload, 48000);

    QVERIFY2(result.valid, qPrintable(result.error));
    QCOMPARE(result.snapshot.shifts.at(0), -1);
    QCOMPARE(result.snapshot.shifts.at(1), 0);
    QCOMPARE(readSample(result.payload, 0, 0), qint32(966'367'641));
    QCOMPARE(readSample(result.payload, 0, 1), qint32(1'073'741'824));
    QVERIFY(result.snapshot.inputPeakRatios.at(0) > 0.89);
    QVERIFY(result.snapshot.outputPeakRatios.at(0) < 0.80);
}

void MediaTest::automaticGainHonorsReleaseHoldAndStep()
{
    ChannelGainProcessor processor;
    GainConfiguration configuration;
    configuration.automatic[0] = true;
    QVERIFY(processor.setConfiguration(configuration));
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    fillChannelSamples(payload, 0, 107'374'182);

    GainProcessResult result;
    for (int frame = 0; frame < 5; ++frame) {
        result = processor.process(payload, 2000);
    }
    QCOMPARE(result.snapshot.shifts.at(0), 0);

    for (int frame = 0; frame < 2; ++frame) {
        result = processor.process(payload, 2000);
    }
    QCOMPARE(result.snapshot.shifts.at(0), 0);

    result = processor.process(payload, 2000);
    QCOMPARE(result.snapshot.shifts.at(0), 1);

    result = processor.process(payload, 2000);
    QCOMPARE(result.snapshot.shifts.at(0), 1);
    result = processor.process(payload, 2000);
    QCOMPARE(result.snapshot.shifts.at(0), 2);
}

void MediaTest::automaticGainAccumulatesTruncatedFrameDurationAt48kHz()
{
    ChannelGainProcessor processor;
    GainConfiguration configuration;
    configuration.automatic[0] = true;
    QVERIFY(processor.setConfiguration(configuration));
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    fillChannelSamples(payload, 0, 53'687'091);

    GainProcessResult result;
    for (int frame = 0; frame < 120; ++frame) {
        result = processor.process(payload, 48000);
    }
    QCOMPARE(result.snapshot.shifts.at(0), 0);

    result = processor.process(payload, 48000);
    QCOMPARE(result.snapshot.shifts.at(0), 0);
    for (int frame = 0; frame < 59; ++frame) {
        result = processor.process(payload, 48000);
    }
    QCOMPARE(result.snapshot.shifts.at(0), 0);

    result = processor.process(payload, 48000);
    QCOMPARE(result.snapshot.shifts.at(0), 1);
    for (int frame = 0; frame < 59; ++frame) {
        result = processor.process(payload, 48000);
    }
    QCOMPARE(result.snapshot.shifts.at(0), 1);

    result = processor.process(payload, 48000);
    QCOMPARE(result.snapshot.shifts.at(0), 2);
}

void MediaTest::automaticGainLongFrameDoesNotOvershootThresholds()
{
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    fillChannelSamples(payload, 0, 429'496'729);

    ChannelGainProcessor hysteresisProcessor;
    GainConfiguration hysteresisConfiguration;
    hysteresisConfiguration.automatic[0] = true;
    QVERIFY(hysteresisProcessor.setConfiguration(hysteresisConfiguration));

    const GainProcessResult hysteresisResult = hysteresisProcessor.process(payload, 100);

    QVERIFY2(hysteresisResult.valid, qPrintable(hysteresisResult.error));
    QCOMPARE(hysteresisResult.snapshot.shifts.at(0), 1);
    QVERIFY(hysteresisResult.snapshot.outputPeakRatios.at(0) >= 0.35);
    QVERIFY(hysteresisResult.snapshot.outputPeakRatios.at(0) <= 0.80);

    ChannelGainProcessor upperLimitProcessor;
    GainConfiguration upperLimitConfiguration;
    upperLimitConfiguration.automatic[0] = true;
    upperLimitConfiguration.upperPeakRatio = 0.40;
    upperLimitConfiguration.lowerPeakRatio = 0.35;
    QVERIFY(upperLimitProcessor.setConfiguration(upperLimitConfiguration));
    fillChannelSamples(payload, 0, 644'245'094);

    const GainProcessResult upperLimitResult = upperLimitProcessor.process(payload, 100);

    QVERIFY2(upperLimitResult.valid, qPrintable(upperLimitResult.error));
    QCOMPARE(upperLimitResult.snapshot.shifts.at(0), 0);
    QVERIFY(upperLimitResult.snapshot.outputPeakRatios.at(0) <= 0.40);
}

void MediaTest::automaticGainRaisesSilenceToMaximum()
{
    ChannelGainProcessor processor;
    GainConfiguration configuration;
    configuration.automatic[0] = true;
    QVERIFY(processor.setConfiguration(configuration));
    const QByteArray silence(AudioFrameDecoder::FramePayloadBytes, char(0));

    GainProcessResult result;
    for (int frame = 0; frame < 24; ++frame) {
        result = processor.process(silence, 2000);
    }
    QCOMPARE(result.snapshot.shifts.at(0), 7);

    result = processor.process(silence, 2000);
    QCOMPARE(result.snapshot.shifts.at(0), 8);
    for (int frame = 0; frame < 10; ++frame) {
        result = processor.process(silence, 2000);
    }
    QCOMPARE(result.snapshot.shifts.at(0), 8);
}

void MediaTest::changingOneGainChannelPreservesOtherAgcState()
{
    ChannelGainProcessor processor;
    GainConfiguration configuration;
    configuration.automatic[1] = true;
    QVERIFY(processor.setConfiguration(configuration));
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    fillChannelSamples(payload, 1, 107'374'182);

    for (int frame = 0; frame < 4; ++frame) {
        QVERIFY(processor.process(payload, 2000).valid);
    }

    GainConfiguration updated = processor.configuration();
    updated.shifts[0] = 1;
    QVERIFY(processor.setConfiguration(updated));

    GainProcessResult result;
    for (int frame = 0; frame < 4; ++frame) {
        result = processor.process(payload, 2000);
    }
    QCOMPARE(result.snapshot.shifts.at(0), 1);
    QCOMPARE(result.snapshot.shifts.at(1), 1);
}

void MediaTest::savesAndLoadsGainProfileWithAllChannels()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("gain-profile.json"));
    GainConfiguration configuration;
    for (int channel = 0; channel < GainConfiguration::ChannelCount; ++channel) {
        configuration.shifts[channel] = channel % 17 - 8;
        configuration.automatic[channel] = channel % 3 == 0;
    }
    configuration.upperPeakRatio = 0.72;
    configuration.lowerPeakRatio = 0.24;
    configuration.releaseHoldMs = 600;
    configuration.releaseStepMs = 175;

    GainProfileStore store;
    QString error;
    QVERIFY2(store.save(path, configuration, &error), qPrintable(error));

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(document.value(QStringLiteral("schemaVersion")).toInt(), 1);
    QCOMPARE(document.value(QStringLiteral("channelCount")).toInt(), 48);
    QCOMPARE(document.value(QStringLiteral("shifts")).toArray().size(), 48);
    QCOMPARE(document.value(QStringLiteral("automatic")).toArray().size(), 48);
    QVERIFY(document.value(QStringLiteral("agc")).isObject());

    const std::optional<GainConfiguration> loaded = store.load(path, &error);
    QVERIFY2(loaded.has_value(), qPrintable(error));
    QCOMPARE(*loaded, configuration);
}

void MediaTest::rejectsInvalidGainProfileDocuments()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("gain-profile.json"));
    GainConfiguration valid;
    QJsonObject document;
    document.insert(QStringLiteral("schemaVersion"), 1);
    document.insert(QStringLiteral("channelCount"), GainConfiguration::ChannelCount);
    QJsonArray shifts;
    QJsonArray automatic;
    for (int channel = 0; channel < GainConfiguration::ChannelCount; ++channel) {
        shifts.append(valid.shifts.at(channel));
        automatic.append(valid.automatic.at(channel));
    }
    document.insert(QStringLiteral("shifts"), shifts);
    document.insert(QStringLiteral("automatic"), automatic);
    document.insert(QStringLiteral("agc"), QJsonObject {
        {QStringLiteral("upperPeakRatio"), valid.upperPeakRatio},
        {QStringLiteral("lowerPeakRatio"), valid.lowerPeakRatio},
        {QStringLiteral("releaseHoldMs"), valid.releaseHoldMs},
        {QStringLiteral("releaseStepMs"), valid.releaseStepMs},
    });

    struct InvalidDocument {
        QJsonObject document;
        QString errorFragment;
    };
    QList<InvalidDocument> invalidDocuments;
    QJsonObject invalid = document;
    invalid.insert(QStringLiteral("schemaVersion"), 2);
    invalidDocuments.append({invalid, QStringLiteral("schema")});
    invalid = document;
    QJsonArray shortShifts = invalid.value(QStringLiteral("shifts")).toArray();
    shortShifts.removeLast();
    invalid.insert(QStringLiteral("shifts"), shortShifts);
    invalidDocuments.append({invalid, QStringLiteral("shifts")});
    invalid = document;
    QJsonArray fractionalShifts = invalid.value(QStringLiteral("shifts")).toArray();
    fractionalShifts[7] = 1.5;
    invalid.insert(QStringLiteral("shifts"), fractionalShifts);
    invalidDocuments.append({invalid, QStringLiteral("integer")});
    invalid = document;
    QJsonArray outOfRangeShifts = invalid.value(QStringLiteral("shifts")).toArray();
    outOfRangeShifts[12] = 9;
    invalid.insert(QStringLiteral("shifts"), outOfRangeShifts);
    invalidDocuments.append({invalid, QStringLiteral("shift")});
    invalid = document;
    QJsonObject invalidAgc = invalid.value(QStringLiteral("agc")).toObject();
    invalidAgc.insert(QStringLiteral("lowerPeakRatio"), 0.8);
    invalidAgc.insert(QStringLiteral("upperPeakRatio"), 0.8);
    invalid.insert(QStringLiteral("agc"), invalidAgc);
    invalidDocuments.append({invalid, QStringLiteral("lower")});
    invalid = document;
    invalidAgc = invalid.value(QStringLiteral("agc")).toObject();
    invalidAgc.insert(QStringLiteral("releaseHoldMs"), 0);
    invalid.insert(QStringLiteral("agc"), invalidAgc);
    invalidDocuments.append({invalid, QStringLiteral("hold")});

    GainProfileStore store;
    for (const InvalidDocument &invalidDocument : invalidDocuments) {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QJsonDocument(invalidDocument.document).toJson());
        file.close();

        QString error;
        QVERIFY(!store.load(path, &error).has_value());
        QVERIFY2(error.contains(invalidDocument.errorFragment, Qt::CaseInsensitive), qPrintable(error));
    }
}

void MediaTest::rejectsGainProfileShapeAndTypeViolations()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("gain-profile.json"));
    GainConfiguration configuration;
    QJsonObject document {
        {QStringLiteral("schemaVersion"), 1},
        {QStringLiteral("channelCount"), GainConfiguration::ChannelCount},
    };
    QJsonArray shifts;
    QJsonArray automatic;
    for (int channel = 0; channel < GainConfiguration::ChannelCount; ++channel) {
        shifts.append(configuration.shifts.at(channel));
        automatic.append(configuration.automatic.at(channel));
    }
    document.insert(QStringLiteral("shifts"), shifts);
    document.insert(QStringLiteral("automatic"), automatic);
    document.insert(QStringLiteral("agc"), QJsonObject {
        {QStringLiteral("upperPeakRatio"), configuration.upperPeakRatio},
        {QStringLiteral("lowerPeakRatio"), configuration.lowerPeakRatio},
        {QStringLiteral("releaseHoldMs"), configuration.releaseHoldMs},
        {QStringLiteral("releaseStepMs"), configuration.releaseStepMs},
    });

    struct InvalidDocument {
        QByteArray contents;
        QString errorFragment;
    };
    QList<InvalidDocument> invalidDocuments;
    const auto appendObject = [&invalidDocuments](const QJsonObject &value, const QString &errorFragment) {
        invalidDocuments.append({QJsonDocument(value).toJson(), errorFragment});
    };
    invalidDocuments.append({QByteArrayLiteral("{ invalid"), QStringLiteral("parse")});
    invalidDocuments.append({QJsonDocument(QJsonArray {1}).toJson(), QStringLiteral("root")});
    QJsonObject invalid = document;
    invalid.insert(QStringLiteral("unexpected"), true);
    appendObject(invalid, QStringLiteral("unexpected"));
    invalid = document;
    invalid.remove(QStringLiteral("schemaVersion"));
    appendObject(invalid, QStringLiteral("schemaVersion"));
    invalid = document;
    invalid.insert(QStringLiteral("schemaVersion"), QStringLiteral("1"));
    appendObject(invalid, QStringLiteral("schemaVersion"));
    invalid = document;
    invalid.insert(QStringLiteral("channelCount"), true);
    appendObject(invalid, QStringLiteral("channelCount"));
    invalid = document;
    invalid.remove(QStringLiteral("shifts"));
    appendObject(invalid, QStringLiteral("shifts"));
    invalid = document;
    invalid.insert(QStringLiteral("shifts"), QStringLiteral("not-an-array"));
    appendObject(invalid, QStringLiteral("shifts"));
    invalid = document;
    QJsonArray invalidShifts = invalid.value(QStringLiteral("shifts")).toArray();
    invalidShifts[0] = true;
    invalid.insert(QStringLiteral("shifts"), invalidShifts);
    appendObject(invalid, QStringLiteral("shift"));
    invalid = document;
    invalidShifts = invalid.value(QStringLiteral("shifts")).toArray();
    invalidShifts[0] = QStringLiteral("0");
    invalid.insert(QStringLiteral("shifts"), invalidShifts);
    appendObject(invalid, QStringLiteral("shift"));
    invalid = document;
    invalid.remove(QStringLiteral("automatic"));
    appendObject(invalid, QStringLiteral("automatic"));
    invalid = document;
    invalid.insert(QStringLiteral("automatic"), QJsonObject {});
    appendObject(invalid, QStringLiteral("automatic"));
    invalid = document;
    QJsonArray invalidAutomatic = invalid.value(QStringLiteral("automatic")).toArray();
    invalidAutomatic.removeLast();
    invalid.insert(QStringLiteral("automatic"), invalidAutomatic);
    appendObject(invalid, QStringLiteral("automatic"));
    invalid = document;
    invalidAutomatic = invalid.value(QStringLiteral("automatic")).toArray();
    invalidAutomatic[0] = 0;
    invalid.insert(QStringLiteral("automatic"), invalidAutomatic);
    appendObject(invalid, QStringLiteral("automatic"));
    invalid = document;
    invalid.remove(QStringLiteral("agc"));
    appendObject(invalid, QStringLiteral("agc"));
    invalid = document;
    QJsonObject invalidAgc = invalid.value(QStringLiteral("agc")).toObject();
    invalidAgc.insert(QStringLiteral("extra"), 1);
    invalid.insert(QStringLiteral("agc"), invalidAgc);
    appendObject(invalid, QStringLiteral("extra"));
    invalid = document;
    invalidAgc = invalid.value(QStringLiteral("agc")).toObject();
    invalidAgc.remove(QStringLiteral("lowerPeakRatio"));
    invalid.insert(QStringLiteral("agc"), invalidAgc);
    appendObject(invalid, QStringLiteral("lowerPeakRatio"));
    invalid = document;
    invalidAgc = invalid.value(QStringLiteral("agc")).toObject();
    invalidAgc.insert(QStringLiteral("upperPeakRatio"), true);
    invalid.insert(QStringLiteral("agc"), invalidAgc);
    appendObject(invalid, QStringLiteral("upperPeakRatio"));
    invalid = document;
    invalidAgc = invalid.value(QStringLiteral("agc")).toObject();
    invalidAgc.insert(QStringLiteral("releaseHoldMs"), 1.5);
    invalid.insert(QStringLiteral("agc"), invalidAgc);
    appendObject(invalid, QStringLiteral("releaseHoldMs"));
    invalid = document;
    invalidAgc = invalid.value(QStringLiteral("agc")).toObject();
    invalidAgc.insert(QStringLiteral("releaseStepMs"), QStringLiteral("250"));
    invalid.insert(QStringLiteral("agc"), invalidAgc);
    appendObject(invalid, QStringLiteral("releaseStepMs"));

    GainProfileStore store;
    for (const InvalidDocument &invalidDocument : invalidDocuments) {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(invalidDocument.contents), invalidDocument.contents.size());
        file.close();

        QString error;
        QVERIFY(!store.load(path, &error).has_value());
        QVERIFY2(error.contains(invalidDocument.errorFragment, Qt::CaseInsensitive), qPrintable(error));
    }
}

void MediaTest::keepsExistingGainProfileWhenSaveFails()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("gain-profile.json"));
    GainProfileStore store;
    GainConfiguration baseline;
    baseline.shifts[17] = 4;
    QVERIFY(store.save(path, baseline));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray originalContents = file.readAll();
    file.close();

    GainConfiguration invalid = baseline;
    invalid.releaseStepMs = 0;
    QString error;
    QVERIFY(!store.save(path, invalid, &error));
    QVERIFY(error.contains(QStringLiteral("step"), Qt::CaseInsensitive));

    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), originalContents);
    const std::optional<GainConfiguration> loaded = store.load(path, &error);
    QVERIFY2(loaded.has_value(), qPrintable(error));
    QCOMPARE(*loaded, baseline);
}

void MediaTest::keepsExistingGainProfileWhenAtomicCommitFails()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("gain-profile.json"));
    GainConfiguration baseline;
    baseline.shifts[5] = 3;
    GainProfileStore normalStore;
    QVERIFY(normalStore.save(path, baseline));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray originalContents = file.readAll();
    file.close();

    GainConfiguration replacement = baseline;
    replacement.shifts[5] = -3;
    bool writeObserved = false;
    GainProfileStore failingStore([&writeObserved](QSaveFile &file) {
        writeObserved = file.size() > 0;
        return false;
    });
    QString error;
    QVERIFY(!failingStore.save(path, replacement, &error));
    QVERIFY(error.contains(QStringLiteral("commit"), Qt::CaseInsensitive));
    QVERIFY(writeObserved);

    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), originalContents);
    file.close();
    const std::optional<GainConfiguration> loaded = normalStore.load(path, &error);
    QVERIFY2(loaded.has_value(), qPrintable(error));
    QCOMPARE(*loaded, baseline);
}

void MediaTest::reportsUnwritableGainProfileTarget()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GainProfileStore store;
    QString error;

    QVERIFY(!store.save(directory.filePath(QStringLiteral("missing/profile.json")),
                        GainConfiguration(),
                        &error));
    QVERIFY(!error.isEmpty());
}

void MediaTest::extractsSelectedChannelForPlayback()
{
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    const int selectedChannel = 12;
    const qint32 sample = 0x00400000;
    for (int samplePoint = 0; samplePoint < AudioFrameDecoder::SamplesPerFrame; ++samplePoint) {
        putSample(payload, samplePoint, selectedChannel, sample);
    }

    AudioFrameDecoder decoder;
    decoder.setOutputChannel(selectedChannel);
    const DecodedAudioFrame frame = decoder.decode(payload, 1, 2);

    QVERIFY(frame.valid);
    QCOMPARE(frame.outputPcm16.size(), AudioFrameDecoder::SamplesPerFrame * 2);
    const qint16 pcm = qFromLittleEndian<qint16>(reinterpret_cast<const uchar *>(frame.outputPcm16.constData()));
    QVERIFY(pcm > 16000);
}

void MediaTest::normalizesArrayAmplitudeWindow()
{
    AudioFrameDecoder decoder;
    decoder.setAverageWindowFrames(2);

    QByteArray first(AudioFrameDecoder::FramePayloadBytes, char(0));
    QByteArray second(AudioFrameDecoder::FramePayloadBytes, char(0));
    for (int samplePoint = 0; samplePoint < AudioFrameDecoder::SamplesPerFrame; ++samplePoint) {
        for (int channel = 0; channel < AudioFrameDecoder::ChannelCount; ++channel) {
            const qint32 firstSample = static_cast<qint32>((channel + 1) * 10);
            const qint32 secondSample = static_cast<qint32>((channel + 1) * 30);
            putSample(first, samplePoint, channel, firstSample);
            putSample(second, samplePoint, channel, secondSample);
        }
    }

    decoder.decode(first, 1, 0);
    const DecodedAudioFrame frame = decoder.decode(second, 2, 0);

    QVERIFY(frame.valid);
    QCOMPARE(frame.averageAmplitudes.size(), AudioFrameDecoder::ChannelCount);
    QCOMPARE(frame.normalizedAmplitudes.size(), AudioFrameDecoder::ChannelCount);
    QCOMPARE(frame.averageAmplitudes.at(0), 20.0);
    QCOMPARE(frame.averageAmplitudes.at(47), 960.0);
    QCOMPARE(frame.normalizedAmplitudes.at(47), 1.0);
    QVERIFY(frame.normalizedAmplitudes.at(0) > 0.02);
    QVERIFY(frame.normalizedAmplitudes.at(0) < 0.03);
}

void MediaTest::boundedFrameQueueDropsOldestAudioFrame()
{
    MediaFrameQueue queue(2);
    HostFrame first;
    first.timestampMicros = 1;
    HostFrame second;
    second.timestampMicros = 2;
    HostFrame third;
    third.timestampMicros = 3;

    QVERIFY(!queue.push(first));
    QVERIFY(!queue.push(second));
    QVERIFY(queue.push(third));
    QCOMPARE(queue.size(), 2);
    QCOMPARE(queue.droppedFrames(), quint64(1));
    QCOMPARE(queue.takeNext().timestampMicros, quint32(2));
    QCOMPARE(queue.takeNext().timestampMicros, quint32(3));
}

void MediaTest::singleFrameQueueKeepsLatestVideoFrame()
{
    MediaFrameQueue queue(1);
    HostFrame first;
    first.timestampSeconds = 1;
    HostFrame latest;
    latest.timestampSeconds = 2;
    queue.push(first);
    QVERIFY(queue.push(latest));
    QCOMPARE(queue.takeNext().timestampSeconds, quint32(2));
}

void MediaTest::boundsPcm16MonitorBufferAndPreservesUnreadSuffix()
{
    AudioMonitorBuffer buffer;
    buffer.configure(48000, 250);

    // Interactive marker monitoring starts earlier with the same queue
    // capacity. The standard monitor keeps its original prefill.
    constexpr qsizetype interactive = 3840;
    QCOMPARE(buffer.append(QByteArray(2 * interactive - 2, 'x')), qsizetype(0));
    QVERIFY(!buffer.readyToStart(interactive));
    QCOMPARE(buffer.append(QByteArray(2, 'x')), qsizetype(0));
    QVERIFY(buffer.readyToStart(interactive));
    QVERIFY(!buffer.readyToStart());
    buffer.clear();
    QCOMPARE(buffer.append(QByteArray(23998, 'a')), qsizetype(0));
    QCOMPARE(buffer.availableBytes(), qsizetype(23998));
    QVERIFY(!buffer.readyToStart());
    QCOMPARE(buffer.append(QByteArray(2, 'b')), qsizetype(0));
    QVERIFY(buffer.readyToStart());

    QCOMPARE(buffer.peek(4), QByteArray("aaaa"));
    buffer.discard(23997);
    QCOMPARE(buffer.availableBytes(), qsizetype(4));
    QCOMPARE(buffer.peek(4), QByteArray("aabb"));

    QByteArray oversized(48002, char(0));
    for (qsizetype index = 0; index < oversized.size(); ++index) {
        oversized[index] = static_cast<char>(index % 127);
    }
    buffer.clear();
    QCOMPARE(buffer.append(oversized), qsizetype(2));
    QCOMPARE(buffer.availableBytes(), qsizetype(48000));
    QCOMPARE(buffer.peek(48000), oversized.mid(2));
}

void MediaTest::mediaProcessorsSignalCompletionForInvalidFrames()
{
    AudioProcessor audio;
    VideoDecoder video;
    QSignalSpy audioSpy(&audio, &AudioProcessor::frameProcessed);
    QSignalSpy videoSpy(&video, &VideoDecoder::frameProcessed);

    audio.processArrayFrame(QByteArray("bad"), 1, 2);
    video.decodeJpeg(QByteArray("bad"), 1, 2);

    QCOMPARE(audioSpy.count(), 1);
    QCOMPARE(audioSpy.first().at(0).toBool(), false);
    QCOMPARE(videoSpy.count(), 1);
    QCOMPARE(videoSpy.first().at(0).toBool(), false);
}

void MediaTest::audioProcessorDistributesGainAdjustedFrame()
{
    AudioProcessor processor;
    processor.configure({48000, 48, 0, 1, false});
    GainConfiguration configuration;
    configuration.shifts[0] = 1;
    configuration.automatic[0] = true;
    processor.setGainConfiguration(configuration);
    processor.setChannelShift(0, 1);

    QSignalSpy adjustedSpy(&processor, &AudioProcessor::adjustedFrameReady);
    QSignalSpy decodedSpy(&processor, &AudioProcessor::arrayFrameDecoded);
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    fillChannelSamples(payload, 0, 100'000);

    processor.processArrayFrame(payload, 12, 34);

    QCOMPARE(adjustedSpy.count(), 1);
    QCOMPARE(decodedSpy.count(), 1);
    const QByteArray adjusted = adjustedSpy.first().at(0).toByteArray();
    QCOMPARE(readSample(adjusted, 0, 0), qint32(200'000));
    QCOMPARE(adjustedSpy.first().at(1).toUInt(), quint32(12));
    QCOMPARE(adjustedSpy.first().at(2).toUInt(), quint32(34));
    const GainSnapshot snapshot = qvariant_cast<GainSnapshot>(adjustedSpy.first().at(3));
    QCOMPARE(snapshot.shifts.at(0), 1);
    QCOMPARE(snapshot.automatic.at(0), false);

    const DecodedAudioFrame decoded = qvariant_cast<DecodedAudioFrame>(decodedSpy.first().at(0));
    QCOMPARE(decoded.samples.at(0), qint32(200'000));
    QCOMPARE(decoded.amplitudes.at(0), 200'000.0);
}

void MediaTest::recordsOnlyGainAdjustedAudioFrames()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    AudioRecorder recorder;
    GainConfiguration configuration;
    configuration.shifts[0] = 1;
    RecordingSettings settings {directory.path(), QStringLiteral("adjusted_only"), {0}, 48000};
    settings.gainApplied = true;
    settings.initialGainConfiguration = GainConfiguration {};
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);

    AudioProcessor processor;
    processor.configure({48000, 48, 0, 1, false});
    processor.setGainConfiguration(configuration);
    connect(&processor,
            &AudioProcessor::adjustedFrameReady,
            &recorder,
            [&recorder, configuration](const QByteArray &payload,
                                       quint32,
                                       quint32,
                                       const GainSnapshot &) {
                recorder.enqueueFrame(payload, configuration);
            });
    QByteArray raw(AudioFrameDecoder::FramePayloadBytes, char(0));
    fillChannelSamples(raw, 0, 123'456);
    processor.processArrayFrame(raw, 1, 2);
    QTRY_COMPARE_WITH_TIMEOUT(recorder.statistics().inputFrames, quint64(1), 3000);
    recorder.stopRecording(QStringLiteral("user"));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Idle, 3000);

    const RecordingStatistics statistics = recorder.statistics();
    QFile manifest(statistics.outputPath);
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(manifest.readAll()).object();
    const QJsonObject gain = root.value(QStringLiteral("gain")).toObject();
    QCOMPARE(gain.value(QStringLiteral("initial"))
                 .toObject()
                 .value(QStringLiteral("shifts"))
                 .toArray()
                 .at(0)
                 .toInt(),
             0);
    QCOMPARE(gain.value(QStringLiteral("final"))
                 .toObject()
                 .value(QStringLiteral("shifts"))
                 .toArray()
                 .at(0)
                 .toInt(),
             1);
    const QString wavName = root.value(QStringLiteral("segments"))
                                .toArray()
                                .first()
                                .toObject()
                                .value(QStringLiteral("file"))
                                .toString();
    QFile wav(directory.filePath(wavName));
    QVERIFY(wav.open(QIODevice::ReadOnly));
    const QByteArray bytes = wav.readAll();
    QCOMPARE(qFromLittleEndian<qint32>(
                 reinterpret_cast<const uchar *>(bytes.constData() + 68)),
             qint32(246'912));
}

void MediaTest::writesSelectedChannelsToExtensibleWav()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    RecordingSettings settings;
    settings.outputDirectory = directory.path();
    settings.baseName = QStringLiteral("selected_channels");
    settings.channels = {1, 4};
    settings.sampleRate = 48000;

    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    putSample(payload, 0, 1, 0x01020304);
    putSample(payload, 0, 4, 0x11121314);
    putSample(payload, 1, 1, 0x21222324);
    putSample(payload, 1, 4, 0x31323334);

    MultiChannelWavWriter writer;
    QString error;
    QVERIFY2(writer.open(settings, &error), qPrintable(error));
    QVERIFY2(writer.appendFrame(payload, &error), qPrintable(error));
    QVERIFY2(writer.close(QStringLiteral("user"), &error), qPrintable(error));

    const RecordingSummary summary = writer.summary();
    QCOMPARE(summary.segmentPaths.size(), 1);
    QCOMPARE(summary.inputFrames, quint64(1));
    QCOMPARE(summary.sampleFrames, quint64(AudioFrameDecoder::SamplesPerFrame));
    QCOMPARE(summary.dataBytes, quint64(AudioFrameDecoder::SamplesPerFrame * 2 * 4));

    QFile wav(summary.segmentPaths.first());
    QVERIFY(wav.open(QIODevice::ReadOnly));
    const QByteArray bytes = wav.readAll();
    QCOMPARE(bytes.mid(0, 4), QByteArray("RIFF"));
    QCOMPARE(bytes.mid(8, 4), QByteArray("WAVE"));
    QCOMPARE(bytes.mid(12, 4), QByteArray("fmt "));
    QCOMPARE(readLe32(bytes, 16), quint32(40));
    QCOMPARE(readLe16(bytes, 20), quint16(0xfffe));
    QCOMPARE(readLe16(bytes, 22), quint16(2));
    QCOMPARE(readLe32(bytes, 24), quint32(48000));
    QCOMPARE(readLe16(bytes, 34), quint16(32));
    QCOMPARE(readLe16(bytes, 38), quint16(24));
    QCOMPARE(readLe32(bytes, 40), quint32(0));
    QCOMPARE(bytes.mid(44, 16).toHex(), QByteArray("0100000000001000800000aa00389b71"));
    QCOMPARE(bytes.mid(60, 4), QByteArray("data"));
    QCOMPARE(readLe32(bytes, 64), quint32(AudioFrameDecoder::SamplesPerFrame * 2 * 4));
    QCOMPARE(readLe32(bytes, 4), quint32(bytes.size() - 8));
    QCOMPARE(bytes.mid(68, 16).toHex(), QByteArray("04030201141312112423222134333231"));

    QFile manifest(summary.manifestPath);
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    const QJsonObject json = QJsonDocument::fromJson(manifest.readAll()).object();
    QCOMPARE(json.value(QStringLiteral("channels")).toArray().at(0).toInt(), 1);
    QCOMPARE(json.value(QStringLiteral("channels")).toArray().at(1).toInt(), 4);
    QCOMPARE(json.value(QStringLiteral("inputFrames")).toDouble(), 1.0);
    QCOMPARE(json.value(QStringLiteral("stopReason")).toString(), QStringLiteral("user"));
}

void MediaTest::rollsWavSegmentsOnWholeFrameBoundaries()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    RecordingSettings settings;
    settings.outputDirectory = directory.path();
    settings.baseName = QStringLiteral("segmented");
    settings.channels = {0, 47};
    settings.sampleRate = 48000;
    const quint64 outputFrameBytes = AudioFrameDecoder::SamplesPerFrame * 2 * 4;

    MultiChannelWavWriter writer(outputFrameBytes * 2);
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    QString error;
    QVERIFY2(writer.open(settings, &error), qPrintable(error));
    QVERIFY2(writer.appendFrame(payload, &error), qPrintable(error));
    QVERIFY2(writer.appendFrame(payload, &error), qPrintable(error));
    QVERIFY2(writer.appendFrame(payload, &error), qPrintable(error));
    QVERIFY2(writer.close(QStringLiteral("user"), &error), qPrintable(error));

    const RecordingSummary summary = writer.summary();
    QCOMPARE(summary.segmentPaths.size(), 2);
    QCOMPARE(summary.audioFileCount, quint64(2));
    QCOMPARE(summary.inputFrames, quint64(3));

    QFile first(summary.segmentPaths.at(0));
    QFile second(summary.segmentPaths.at(1));
    QVERIFY(first.open(QIODevice::ReadOnly));
    QVERIFY(second.open(QIODevice::ReadOnly));
    const QByteArray firstBytes = first.readAll();
    const QByteArray secondBytes = second.readAll();
    QCOMPARE(readLe32(firstBytes, 64), quint32(outputFrameBytes * 2));
    QCOMPARE(readLe32(secondBytes, 64), quint32(outputFrameBytes));
    QVERIFY(summary.segmentPaths.at(1).endsWith(QStringLiteral("_part002.wav")));

    QFile manifest(summary.manifestPath);
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    const QJsonArray segments = QJsonDocument::fromJson(manifest.readAll())
                                    .object()
                                    .value(QStringLiteral("segments"))
                                    .toArray();
    QCOMPARE(segments.size(), 2);
    QCOMPARE(segments.at(0).toObject().value(QStringLiteral("dataBytes")).toDouble(),
             static_cast<double>(outputFrameBytes * 2));
    QCOMPARE(segments.at(1).toObject().value(QStringLiteral("dataBytes")).toDouble(),
             static_cast<double>(outputFrameBytes));
}

void MediaTest::rejectsInvalidRecordingPayload()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    RecordingSettings settings;
    settings.outputDirectory = directory.path();
    settings.baseName = QStringLiteral("invalid_payload");
    settings.channels = {0};

    MultiChannelWavWriter writer;
    QString error;
    QVERIFY(writer.open(settings, &error));
    QVERIFY(!writer.appendFrame(QByteArray(10, char(0)), &error));
    QVERIFY(error.contains(QStringLiteral("38400")));
    QVERIFY(writer.close(QStringLiteral("format-error"), &error));
}

void MediaTest::rejectsInvalidRecordingSettingsAndRepeatedLifecycle()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    MultiChannelWavWriter writer;
    RecordingSettings settings;
    settings.outputDirectory = QString();
    settings.baseName = QStringLiteral("invalid");
    settings.channels = {0};
    QString error;
    QVERIFY(!writer.open(settings, &error));

    settings.outputDirectory = directory.path();
    settings.channels = {0, 0};
    QVERIFY(!writer.open(settings, &error));
    settings.channels = {48};
    QVERIFY(!writer.open(settings, &error));

    settings.channels = {0};
    QVERIFY(writer.open(settings, &error));
    QVERIFY(!writer.open(settings, &error));
    QVERIFY(writer.close(QStringLiteral("user"), &error));
    QVERIFY(!writer.close(QStringLiteral("user"), &error));
}

void MediaTest::keepsManifestConsistentAfterShortWrite()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    RecordingSettings settings {directory.path(), QStringLiteral("short_write"), {0}, 48000};
    MultiChannelWavWriter writer(
        MultiChannelWavWriter::DefaultSegmentDataLimit,
        [](const QString &path) {
            return std::make_unique<FailingWriteFile>(path, 2, true);
        });

    QString error;
    QVERIFY(writer.open(settings, &error));
    QVERIFY(!writer.appendFrame(QByteArray(AudioFrameDecoder::FramePayloadBytes, char(0)), &error));
    QVERIFY(error.contains(QStringLiteral("Short WAV write")));
    QVERIFY(!writer.close(QStringLiteral("io-error"), &error));

    const RecordingSummary summary = writer.summary();
    QCOMPARE(summary.inputFrames, quint64(0));
    QCOMPARE(summary.dataBytes, quint64(0));
    QCOMPARE(summary.segmentPaths.size(), 0);
    QVERIFY(QFileInfo::exists(summary.manifestPath));
    QFile manifest(summary.manifestPath);
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(manifest.readAll()).object();
    QCOMPARE(root.value(QStringLiteral("segments")).toArray().size(), 0);
    QCOMPARE(root.value(QStringLiteral("dataBytes")).toDouble(), 0.0);
    QCOMPARE(root.value(QStringLiteral("stopReason")).toString(), QStringLiteral("io-error"));
    QVERIFY(!QFileInfo::exists(directory.filePath(QStringLiteral("short_write.wav"))));
}

void MediaTest::keepsManifestConsistentAfterHeaderFinalizeFailure()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    RecordingSettings settings {directory.path(), QStringLiteral("finalize_failure"), {0}, 48000};
    MultiChannelWavWriter writer(
        MultiChannelWavWriter::DefaultSegmentDataLimit,
        [](const QString &path) {
            return std::make_unique<FailingWriteFile>(path, 3, false);
        });

    QString error;
    QVERIFY(writer.open(settings, &error));
    QVERIFY(writer.appendFrame(QByteArray(AudioFrameDecoder::FramePayloadBytes, char(0)), &error));
    QVERIFY(!writer.close(QStringLiteral("io-error"), &error));

    const RecordingSummary summary = writer.summary();
    QCOMPARE(summary.inputFrames, quint64(0));
    QCOMPARE(summary.dataBytes, quint64(0));
    QCOMPARE(summary.segmentPaths.size(), 0);
    QVERIFY(QFileInfo::exists(summary.manifestPath));
    QVERIFY(!QFileInfo::exists(directory.filePath(QStringLiteral("finalize_failure.wav"))));
}

void MediaTest::keepsUndeletableDamagedSegmentVisibleInManifest()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    RecordingSettings settings {directory.path(), QStringLiteral("undeletable"), {0}, 48000};
    MultiChannelWavWriter writer(
        MultiChannelWavWriter::DefaultSegmentDataLimit,
        [](const QString &path) {
            return std::make_unique<FailingWriteFile>(path, 2, true);
        },
        [](const QString &) {
            return false;
        });

    QString error;
    QVERIFY(writer.open(settings, &error));
    QVERIFY(!writer.appendFrame(QByteArray(AudioFrameDecoder::FramePayloadBytes, char(0)), &error));
    QVERIFY(!writer.close(QStringLiteral("io-error"), &error));
    QVERIFY(error.contains(QStringLiteral("could not be removed")));

    const RecordingSummary summary = writer.summary();
    QCOMPARE(summary.segmentPaths.size(), 1);
    QFile manifest(summary.manifestPath);
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    const QJsonArray segments = QJsonDocument::fromJson(manifest.readAll())
                                    .object()
                                    .value(QStringLiteral("segments"))
                                    .toArray();
    QCOMPARE(segments.size(), 1);
    QVERIFY(!segments.at(0).toObject().value(QStringLiteral("valid")).toBool());
}

void MediaTest::rejectsExistingRecordingArtifacts()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    const QString manifestPath = directory.filePath(QStringLiteral("collision.json"));
    QFile existingManifest(manifestPath);
    QVERIFY(existingManifest.open(QIODevice::WriteOnly));
    QCOMPARE(existingManifest.write("keep"), qint64(4));
    existingManifest.close();

    RecordingSettings settings {directory.path(), QStringLiteral("collision"), {0}, 48000};
    MultiChannelWavWriter writer;
    QString error;
    QVERIFY(!writer.open(settings, &error));
    QVERIFY(error.contains(QStringLiteral("already exists")));

    QVERIFY(existingManifest.open(QIODevice::ReadOnly));
    QCOMPARE(existingManifest.readAll(), QByteArray("keep"));
}

void MediaTest::reservesManifestBeforeCreatingWav()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString manifestPath = directory.filePath(QStringLiteral("reserved.json"));
    bool manifestObserved = false;

    MultiChannelWavWriter writer(
        MultiChannelWavWriter::DefaultSegmentDataLimit,
        [&manifestObserved, &manifestPath](const QString &path) {
            QFile manifest(manifestPath);
            manifestObserved = manifest.open(QIODevice::ReadOnly)
                && manifest.readAll().contains("recording");
            return std::make_unique<QFile>(path);
        });
    RecordingSettings settings {directory.path(), QStringLiteral("reserved"), {0}, 48000};
    QString error;
    QVERIFY2(writer.open(settings, &error), qPrintable(error));
    QVERIFY(manifestObserved);
    QVERIFY(writer.close(QStringLiteral("user"), &error));
}

void MediaTest::recordsUndeletableInitialHeaderFailure()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    MultiChannelWavWriter writer(
        MultiChannelWavWriter::DefaultSegmentDataLimit,
        [](const QString &path) {
            return std::make_unique<FailingWriteFile>(path, 1, false);
        },
        [](const QString &) {
            return false;
        });
    RecordingSettings settings {directory.path(), QStringLiteral("header_failure"), {0}, 48000};
    QString error;
    QVERIFY(!writer.open(settings, &error));
    QVERIFY(error.contains(QStringLiteral("WAV header")));

    const RecordingSummary summary = writer.summary();
    QCOMPARE(summary.segmentPaths.size(), 1);
    QVERIFY(QFileInfo::exists(summary.manifestPath));
    QFile manifest(summary.manifestPath);
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(manifest.readAll()).object();
    QCOMPARE(root.value(QStringLiteral("stopReason")).toString(), QStringLiteral("start-error"));
    const QJsonArray segments = root.value(QStringLiteral("segments")).toArray();
    QCOMPARE(segments.size(), 1);
    QVERIFY(!segments.first().toObject().value(QStringLiteral("valid")).toBool());
}

void MediaTest::recordsAudioFramesAsynchronously()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    AudioRecorder recorder;
    RecordingSettings settings {directory.path(), QStringLiteral("async_recording"), {0, 7}, 48000};
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);

    const QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    QVERIFY(recorder.enqueueFrame(payload));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.statistics().inputFrames, quint64(1), 3000);

    recorder.stopRecording(QStringLiteral("user"));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Idle, 3000);
    const RecordingStatistics statistics = recorder.statistics();
    QCOMPARE(statistics.dataBytes,
             quint64(AudioFrameDecoder::SamplesPerFrame * 2 * AudioFrameDecoder::BytesPerChannel));
    QCOMPARE(statistics.fileBytes, statistics.dataBytes + quint64(68));
    QVERIFY(QFileInfo::exists(statistics.outputPath));
}

void MediaTest::recorderRejectsInvalidPayloadBeforeQueueing()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    AudioRecorder recorder;
    RecordingSettings settings {directory.path(), QStringLiteral("invalid_queue_payload"), {0}, 48000};
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);

    QVERIFY(!recorder.enqueueFrame(QByteArray()));
    QVERIFY(!recorder.enqueueFrame(QByteArray(10, char(0))));
    QCOMPARE(recorder.statistics().pendingBytes, quint64(0));
    QCOMPARE(recorder.statistics().pendingFrames, quint64(0));
    QCOMPARE(recorder.statistics().discardedFrames, quint64(2));
    QCOMPARE(recorder.state(), RecordingState::Recording);

    QVERIFY(recorder.stopAndWait());
}

void MediaTest::recorderBoundsPendingFrameCount()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    AudioRecorder recorder(AudioRecorder::MaxPendingBytes, 1);
    RecordingSettings settings {directory.path(), QStringLiteral("frame_queue_limit"), {0}, 48000};
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);

    const QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    QVERIFY(recorder.enqueueFrame(payload));
    QCOMPARE(recorder.statistics().pendingFrames, quint64(1));
    QVERIFY(!recorder.enqueueFrame(payload));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Error, 3000);
    QCOMPARE(recorder.statistics().pendingFrames, quint64(0));
    QCOMPARE(recorder.statistics().pendingBytes, quint64(0));
}

void MediaTest::recordsGainMetadataInManifest()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GainConfiguration initialGain;
    initialGain.shifts[0] = 1;
    initialGain.automatic[1] = true;
    RecordingSettings settings {directory.path(), QStringLiteral("gain_metadata"), {0, 1}, 48000};
    settings.gainApplied = true;
    settings.initialGainConfiguration = initialGain;

    MultiChannelWavWriter writer;
    QString error;
    QVERIFY2(writer.open(settings, &error), qPrintable(error));
    QVERIFY2(writer.appendFrame(QByteArray(AudioFrameDecoder::FramePayloadBytes, char(0)), &error), qPrintable(error));
    GainConfiguration finalGain = initialGain;
    finalGain.shifts[0] = 3;
    finalGain.automatic[1] = false;
    QVERIFY2(writer.updateFinalGainConfiguration(finalGain, &error), qPrintable(error));
    QVERIFY2(writer.close(QStringLiteral("user"), &error), qPrintable(error));

    QFile manifest(writer.summary().manifestPath);
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(manifest.readAll()).object();
    QCOMPARE(root.value(QStringLiteral("gainApplied")).toBool(), true);
    const QJsonObject gain = root.value(QStringLiteral("gain")).toObject();
    const QJsonObject initial = gain.value(QStringLiteral("initial")).toObject();
    const QJsonObject final = gain.value(QStringLiteral("final")).toObject();
    QCOMPARE(initial.value(QStringLiteral("shifts")).toArray().size(), GainConfiguration::ChannelCount);
    QCOMPARE(initial.value(QStringLiteral("shifts")).toArray().at(0).toInt(), 1);
    QCOMPARE(initial.value(QStringLiteral("automatic")).toArray().at(1).toBool(), true);
    QCOMPARE(final.value(QStringLiteral("shifts")).toArray().at(0).toInt(), 3);
    QCOMPARE(final.value(QStringLiteral("automatic")).toArray().at(1).toBool(), false);
    QCOMPARE(final.value(QStringLiteral("upperPeakRatio")).toDouble(), finalGain.upperPeakRatio);
    QCOMPARE(final.value(QStringLiteral("releaseHoldMs")).toInt(), finalGain.releaseHoldMs);
}

void MediaTest::rejectsInvalidAndRepeatedRecorderStarts()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    AudioRecorder recorder;
    RecordingSettings invalid {directory.path(), QStringLiteral("invalid_recorder"), {}, 48000};
    QVERIFY(!recorder.startRecording(invalid));
    QCOMPARE(recorder.state(), RecordingState::Error);

    RecordingSettings valid {directory.path(), QStringLiteral("recovered_recorder"), {3}, 48000};
    QVERIFY(recorder.startRecording(valid));
    QVERIFY(!recorder.startRecording(valid));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);
    QVERIFY(recorder.stopAndWait());
    QCOMPARE(recorder.state(), RecordingState::Idle);
}

void MediaTest::stopsRecordingOnQueueOverflow()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    AudioRecorder recorder(AudioFrameDecoder::FramePayloadBytes - 1);
    RecordingSettings settings {directory.path(), QStringLiteral("queue_overflow"), {0}, 48000};
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);

    QVERIFY(!recorder.enqueueFrame(QByteArray(AudioFrameDecoder::FramePayloadBytes, char(0))));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Error, 3000);
    QVERIFY(recorder.statistics().error.contains(QStringLiteral("queue"), Qt::CaseInsensitive));
}

void MediaTest::preservesFormatFailureAfterQueuedFramesAndStop()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    AudioRecorder recorder;
    RecordingSettings settings {directory.path(), QStringLiteral("format_failure"), {0}, 48000};
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);

    QVERIFY(!recorder.enqueueFrame(QByteArray(10, char(0))));
    QVERIFY(recorder.enqueueFrame(QByteArray(AudioFrameDecoder::FramePayloadBytes, char(0))));
    recorder.stopRecording(QStringLiteral("user"));

    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Idle, 3000);
    const RecordingStatistics statistics = recorder.statistics();
    QCOMPARE(statistics.inputFrames, quint64(1));
    QCOMPARE(statistics.discardedFrames, quint64(1));
    QVERIFY(statistics.error.contains(QStringLiteral("38400")));
    QVERIFY(QFileInfo::exists(statistics.outputPath));

    QFile manifest(statistics.outputPath);
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(manifest.readAll()).object();
    QCOMPARE(root.value(QStringLiteral("stopReason")).toString(), QStringLiteral("user"));
}

void MediaTest::preservesAsynchronousStartFailureAfterImmediateStop()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    AudioRecorder recorder;
    RecordingSettings settings {
        directory.filePath(QStringLiteral("missing")),
        QStringLiteral("start_failure"),
        {0},
        48000,
    };
    QVERIFY(recorder.startRecording(settings));
    recorder.stopRecording(QStringLiteral("user"));

    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Error, 3000);
    QVERIFY(recorder.statistics().error.contains(QStringLiteral("does not exist")));
}

void MediaTest::recordsNoiseReductionStagesInCombinedWav()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    RecordingSettings settings;
    settings.outputDirectory = directory.path();
    settings.baseName = QStringLiteral("noise_combined");
    settings.sampleRate = 48000;
    settings.inputSource = RecordingInputSource::NoiseReductionStages;
    settings.fileLayout = RecordingFileLayout::SingleMultichannel;
    settings.noiseReductionStages = {
        NoiseReductionDataFlowStage::Suppression,
        NoiseReductionDataFlowStage::AutomaticGainControl,
    };

    AudioRecorder recorder;
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);

    NoiseReductionRecordingFrame frame;
    frame.sampleRate = 48000;
    frame.stages = {
        {NoiseReductionDataFlowStage::Suppression,
         QVector<float>(AudioFrameDecoder::SamplesPerFrame, 0.25F)},
        {NoiseReductionDataFlowStage::AutomaticGainControl,
         QVector<float>(AudioFrameDecoder::SamplesPerFrame, -0.5F)},
    };
    frame.stages[0].samples[1] = 2.0F;
    frame.stages[1].samples[1] = -2.0F;
    QVERIFY(recorder.enqueueNoiseReductionFrame(frame));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.statistics().inputFrames, quint64(1), 3000);
    recorder.stopRecording(QStringLiteral("user"));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Idle, 3000);

    const RecordingStatistics statistics = recorder.statistics();
    QCOMPARE(statistics.audioFileCount, quint64(1));
    QFile manifest(statistics.outputPath);
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(manifest.readAll()).object();
    QCOMPARE(root.value(QStringLiteral("inputSource")).toString(),
             QStringLiteral("noiseReductionStages"));
    QCOMPARE(root.value(QStringLiteral("fileLayout")).toString(),
             QStringLiteral("singleMultichannel"));
    const QJsonArray tracks = root.value(QStringLiteral("tracks")).toArray();
    QCOMPARE(tracks.size(), 2);
    QCOMPARE(tracks.at(0).toObject().value(QStringLiteral("trackKey")).toString(),
             QStringLiteral("suppression"));
    QCOMPARE(tracks.at(1).toObject().value(QStringLiteral("trackKey")).toString(),
             QStringLiteral("agc"));

    const QString wavName = root.value(QStringLiteral("segments"))
                                .toArray()
                                .first()
                                .toObject()
                                .value(QStringLiteral("file"))
                                .toString();
    QFile wav(directory.filePath(wavName));
    QVERIFY(wav.open(QIODevice::ReadOnly));
    const QByteArray bytes = wav.readAll();
    QCOMPARE(readLe16(bytes, 22), quint16(2));
    QCOMPARE(qFromLittleEndian<quint32>(
                 reinterpret_cast<const uchar *>(bytes.constData() + 68)),
             quint32(0x00200000));
    QCOMPARE(qFromLittleEndian<quint32>(
                 reinterpret_cast<const uchar *>(bytes.constData() + 72)),
             quint32(0xffc00000));
    QCOMPARE(qFromLittleEndian<quint32>(
                 reinterpret_cast<const uchar *>(bytes.constData() + 76)),
             quint32(0x007fff00));
    QCOMPARE(qFromLittleEndian<quint32>(
                 reinterpret_cast<const uchar *>(bytes.constData() + 80)),
             quint32(0xff800000));
}

void MediaTest::recordsNoiseReductionStagesAsSeparateTracks()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    RecordingSettings settings;
    settings.outputDirectory = directory.path();
    settings.baseName = QStringLiteral("noise_separate");
    settings.sampleRate = 32000;
    settings.inputSource = RecordingInputSource::NoiseReductionStages;
    settings.fileLayout = RecordingFileLayout::SeparateTracks;
    settings.noiseReductionStages = {
        NoiseReductionDataFlowStage::Suppression,
        NoiseReductionDataFlowStage::AutomaticGainControl,
    };
    settings.trackNames = {QStringLiteral("Suppression"), QStringLiteral("AGC")};

    AudioRecorder recorder;
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);
    NoiseReductionRecordingFrame frame;
    frame.sampleRate = 32000;
    frame.stages = {
        {NoiseReductionDataFlowStage::Suppression,
         QVector<float>(AudioFrameDecoder::SamplesPerFrame, 0.25F)},
        {NoiseReductionDataFlowStage::AutomaticGainControl,
         QVector<float>(AudioFrameDecoder::SamplesPerFrame, -0.5F)},
    };
    QVERIFY(recorder.enqueueNoiseReductionFrame(frame));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.statistics().inputFrames, quint64(1), 3000);
    recorder.stopRecording(QStringLiteral("user"));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Idle, 3000);
    QCOMPARE(recorder.statistics().audioFileCount, quint64(2));

    struct TrackExpectation {
        QString key;
        QString name;
        quint32 sample;
    };
    const QVector<TrackExpectation> expectations {
        {QStringLiteral("suppression"), QStringLiteral("Suppression"), quint32(0x00200000)},
        {QStringLiteral("agc"), QStringLiteral("AGC"), quint32(0xffc00000)},
    };
    for (const TrackExpectation &expectation : expectations) {
        const QString baseName = QStringLiteral("noise_separate_%1").arg(expectation.key);
        QFile wav(directory.filePath(baseName + QStringLiteral(".wav")));
        QVERIFY2(wav.open(QIODevice::ReadOnly), qPrintable(wav.fileName()));
        const QByteArray bytes = wav.readAll();
        QCOMPARE(readLe16(bytes, 22), quint16(1));
        QCOMPARE(qFromLittleEndian<quint32>(
                     reinterpret_cast<const uchar *>(bytes.constData() + 68)),
                 expectation.sample);

        QFile manifest(directory.filePath(baseName + QStringLiteral(".json")));
        QVERIFY(manifest.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(manifest.readAll()).object();
        QCOMPARE(root.value(QStringLiteral("inputSource")).toString(),
                 QStringLiteral("noiseReductionStages"));
        QCOMPARE(root.value(QStringLiteral("fileLayout")).toString(),
                 QStringLiteral("separateTracks"));
        QCOMPARE(root.value(QStringLiteral("trackKey")).toString(), expectation.key);
        QCOMPARE(root.value(QStringLiteral("trackName")).toString(), expectation.name);
    }
}

void MediaTest::stopsAllSeparateWritersWhenSecondWriterAppendFails()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    AudioRecorder recorder(
        AudioRecorder::MaxPendingBytes,
        AudioRecorder::MaxPendingFrames,
        [](const QString &path) -> std::unique_ptr<QFile> {
            if (path.endsWith(QStringLiteral("_agc.wav"))) {
                return std::make_unique<FailingWriteFile>(path, 2, true);
            }
            return std::make_unique<QFile>(path);
        });
    RecordingSettings settings;
    settings.outputDirectory = directory.path();
    settings.baseName = QStringLiteral("second_writer_append_failure");
    settings.sampleRate = 48000;
    settings.inputSource = RecordingInputSource::NoiseReductionStages;
    settings.fileLayout = RecordingFileLayout::SeparateTracks;
    settings.noiseReductionStages = {
        NoiseReductionDataFlowStage::Suppression,
        NoiseReductionDataFlowStage::AutomaticGainControl,
    };

    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);
    NoiseReductionRecordingFrame frame;
    frame.sampleRate = 48000;
    frame.stages = {
        {NoiseReductionDataFlowStage::Suppression,
         QVector<float>(AudioFrameDecoder::SamplesPerFrame, 0.25F)},
        {NoiseReductionDataFlowStage::AutomaticGainControl,
         QVector<float>(AudioFrameDecoder::SamplesPerFrame, -0.5F)},
    };

    QVERIFY(recorder.enqueueNoiseReductionFrame(frame));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Error, 3000);
    QVERIFY(recorder.statistics().error.contains(QStringLiteral("Short WAV write")));
    QCOMPARE(recorder.statistics().inputFrames, quint64(1));
    QVERIFY(!recorder.enqueueNoiseReductionFrame(frame));
    recorder.stopRecording(QStringLiteral("user"));
    QCOMPARE(recorder.state(), RecordingState::Error);

    const QString suppressionBase =
        QStringLiteral("second_writer_append_failure_suppression");
    QFile suppressionWav(
        directory.filePath(suppressionBase + QStringLiteral(".wav")));
    QVERIFY(suppressionWav.open(QIODevice::ReadOnly));
    const QByteArray suppressionBytes = suppressionWav.readAll();
    QCOMPARE(readLe32(suppressionBytes, 64), quint32(800));

    for (const QString &trackKey : {QStringLiteral("suppression"),
                                    QStringLiteral("agc")}) {
        QFile manifest(directory.filePath(
            QStringLiteral("second_writer_append_failure_%1.json")
                .arg(trackKey)));
        QVERIFY2(manifest.open(QIODevice::ReadOnly),
                 qPrintable(manifest.fileName()));
        const QJsonObject root =
            QJsonDocument::fromJson(manifest.readAll()).object();
        QCOMPARE(root.value(QStringLiteral("stopReason")).toString(),
                 QStringLiteral("io-error"));
        QVERIFY(!root.value(QStringLiteral("endedAt")).toString().isEmpty());
    }
}

void MediaTest::preservesArrayTrackLabelsWhenSortingSeparateChannels()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    RecordingSettings settings;
    settings.outputDirectory = directory.path();
    settings.baseName = QStringLiteral("array_separate");
    settings.channels = {7, 2};
    settings.sampleRate = 48000;
    settings.fileLayout = RecordingFileLayout::SeparateTracks;
    settings.trackKeys = {QStringLiteral("rear"), QStringLiteral("front")};
    settings.trackNames = {QStringLiteral("Rear"), QStringLiteral("Front")};
    settings.gainApplied = true;

    AudioRecorder recorder;
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    fillChannelSamples(payload, 7, 0x07000000);
    fillChannelSamples(payload, 2, 0x02000000);
    GainConfiguration finalGain;
    finalGain.shifts[2] = 1;
    finalGain.shifts[7] = 2;
    QVERIFY(recorder.enqueueFrame(payload, finalGain));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.statistics().inputFrames, quint64(1), 3000);
    recorder.stopRecording(QStringLiteral("user"));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Idle, 3000);
    QCOMPARE(recorder.statistics().audioFileCount, quint64(2));
    QVERIFY(recorder.statistics().outputPath.endsWith(
        QStringLiteral("array_separate_front.json")));

    struct TrackExpectation {
        QString key;
        QString name;
        int channel;
        qint32 sample;
    };
    const QVector<TrackExpectation> expectations {
        {QStringLiteral("front"), QStringLiteral("Front"), 2, qint32(0x02000000)},
        {QStringLiteral("rear"), QStringLiteral("Rear"), 7, qint32(0x07000000)},
    };
    for (const TrackExpectation &expectation : expectations) {
        const QString baseName = QStringLiteral("array_separate_%1").arg(expectation.key);
        QFile wav(directory.filePath(baseName + QStringLiteral(".wav")));
        QVERIFY(wav.open(QIODevice::ReadOnly));
        const QByteArray bytes = wav.readAll();
        QCOMPARE(readLe16(bytes, 22), quint16(1));
        QCOMPARE(qFromLittleEndian<qint32>(
                     reinterpret_cast<const uchar *>(bytes.constData() + 68)),
                 expectation.sample);

        QFile manifest(directory.filePath(baseName + QStringLiteral(".json")));
        QVERIFY(manifest.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(manifest.readAll()).object();
        QCOMPARE(root.value(QStringLiteral("inputSource")).toString(), QStringLiteral("array"));
        QCOMPARE(root.value(QStringLiteral("fileLayout")).toString(),
                 QStringLiteral("separateTracks"));
        QCOMPARE(root.value(QStringLiteral("trackKey")).toString(), expectation.key);
        QCOMPARE(root.value(QStringLiteral("trackName")).toString(), expectation.name);
        QCOMPARE(root.value(QStringLiteral("channels")).toArray().first().toInt(),
                 expectation.channel);
        QCOMPARE(root.value(QStringLiteral("gain"))
                     .toObject()
                     .value(QStringLiteral("final"))
                     .toObject()
                     .value(QStringLiteral("shifts"))
                     .toArray()
                     .at(expectation.channel)
                     .toInt(),
                 finalGain.shifts.at(expectation.channel));
    }
}

void MediaTest::rejectsMisalignedNoiseReductionFramesBeforeQueueing()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    RecordingSettings settings;
    settings.outputDirectory = directory.path();
    settings.baseName = QStringLiteral("invalid_noise_frames");
    settings.inputSource = RecordingInputSource::NoiseReductionStages;
    settings.noiseReductionStages = {
        NoiseReductionDataFlowStage::Suppression,
        NoiseReductionDataFlowStage::AutomaticGainControl,
    };

    AudioRecorder recorder;
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);
    const QVector<float> samples(AudioFrameDecoder::SamplesPerFrame, 0.25F);
    NoiseReductionRecordingFrame wrongRate {
        {{NoiseReductionDataFlowStage::Suppression, samples},
         {NoiseReductionDataFlowStage::AutomaticGainControl, samples}},
        32000, 0, 0,
    };
    QVERIFY(!recorder.enqueueNoiseReductionFrame(wrongRate));

    NoiseReductionRecordingFrame missingStage {
        {{NoiseReductionDataFlowStage::Suppression, samples}}, 48000, 0, 0,
    };
    QVERIFY(!recorder.enqueueNoiseReductionFrame(missingStage));

    NoiseReductionRecordingFrame wrongSampleCount {
        {{NoiseReductionDataFlowStage::Suppression, QVector<float>(199, 0.25F)},
         {NoiseReductionDataFlowStage::AutomaticGainControl, samples}},
        48000, 0, 0,
    };
    QVERIFY(!recorder.enqueueNoiseReductionFrame(wrongSampleCount));

    NoiseReductionRecordingFrame duplicateStage {
        {{NoiseReductionDataFlowStage::Suppression, samples},
         {NoiseReductionDataFlowStage::Suppression, samples},
         {NoiseReductionDataFlowStage::AutomaticGainControl, samples}},
        48000, 0, 0,
    };
    QVERIFY(!recorder.enqueueNoiseReductionFrame(duplicateStage));
    QCOMPARE(recorder.statistics().pendingBytes, quint64(0));
    QCOMPARE(recorder.statistics().pendingFrames, quint64(0));
    QCOMPARE(recorder.statistics().discardedFrames, quint64(4));
    QCOMPARE(recorder.state(), RecordingState::Recording);

    recorder.stopRecording(QStringLiteral("user"));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Idle, 3000);
    QCOMPARE(recorder.statistics().inputFrames, quint64(0));
    QCOMPARE(recorder.statistics().dataBytes, quint64(0));
}

void MediaTest::boundsNoiseReductionQueueByPackedTrackBytes()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    RecordingSettings settings;
    settings.outputDirectory = directory.path();
    settings.baseName = QStringLiteral("noise_queue_limit");
    settings.inputSource = RecordingInputSource::NoiseReductionStages;
    settings.noiseReductionStages = {
        NoiseReductionDataFlowStage::Suppression,
        NoiseReductionDataFlowStage::AutomaticGainControl,
    };

    AudioRecorder recorder(1599);
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);
    const QVector<float> samples(AudioFrameDecoder::SamplesPerFrame, 0.0F);
    const NoiseReductionRecordingFrame frame {
        {{NoiseReductionDataFlowStage::Suppression, samples},
         {NoiseReductionDataFlowStage::AutomaticGainControl, samples}},
        48000, 0, 0,
    };
    QVERIFY(!recorder.enqueueNoiseReductionFrame(frame));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Error, 3000);
    QCOMPARE(recorder.statistics().inputFrames, quint64(0));
    QVERIFY(recorder.statistics().error.contains(QStringLiteral("queue"), Qt::CaseInsensitive));
}

void MediaTest::compactsNoiseFrameBeforeQueuedCapture()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QSemaphore writeEntered;
    QSemaphore allowWrite;
    AudioRecorder recorder(
        AudioRecorder::MaxPendingBytes,
        AudioRecorder::MaxPendingFrames,
        [&writeEntered, &allowWrite](const QString &path) {
            return std::make_unique<BlockingWriteFile>(
                path, &writeEntered, &allowWrite);
        });
    RecordingSettings settings;
    settings.outputDirectory = directory.path();
    settings.baseName = QStringLiteral("compact_noise_capture");
    settings.inputSource = RecordingInputSource::NoiseReductionStages;
    settings.noiseReductionStages = {
        NoiseReductionDataFlowStage::Suppression,
    };
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);

    NoiseReductionRecordingFrame frame;
    frame.sampleRate = 48000;
    frame.timestampSeconds = 12;
    frame.timestampMicros = 345;
    frame.stages = {
        {NoiseReductionDataFlowStage::Suppression,
         QVector<float>(AudioFrameDecoder::SamplesPerFrame, 0.25F)},
        {NoiseReductionDataFlowStage::BandPass,
         QVector<float>(static_cast<qsizetype>(AudioRecorder::MaxPendingBytes / sizeof(float)) + 1,
                        0.5F)},
    };
    QVERIFY(frame.stages.isDetached());
    const bool queued = recorder.enqueueNoiseReductionFrame(frame);
    const bool workerBlocked = writeEntered.tryAcquire(1, 3000);
    const quint64 pendingBytes = recorder.statistics().pendingBytes;
    const bool sourceStagesRemainDetached = frame.stages.isDetached();
    allowWrite.release();
    const bool stopped = recorder.stopAndWait();

    QVERIFY(queued);
    QVERIFY(workerBlocked);
    QCOMPARE(pendingBytes,
             quint64(AudioFrameDecoder::SamplesPerFrame * sizeof(float)));
    QVERIFY(sourceStagesRemainDetached);
    QVERIFY(stopped);
    QCOMPARE(recorder.statistics().inputFrames, quint64(1));
}

void MediaTest::stopAndWaitPreservesQueuedAppendFailure()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    AudioRecorder recorder(
        AudioRecorder::MaxPendingBytes,
        AudioRecorder::MaxPendingFrames,
        [](const QString &path) {
            return std::make_unique<FailingWriteFile>(path, 2, true);
        });
    RecordingSettings settings {
        directory.path(), QStringLiteral("synchronous_append_failure"), {0}, 48000,
    };
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);

    QVERIFY(recorder.enqueueFrame(
        QByteArray(AudioFrameDecoder::FramePayloadBytes, char(0))));
    const bool stopped = recorder.stopAndWait();

    QVERIFY(!stopped);
    QCOMPARE(recorder.state(), RecordingState::Error);
    QVERIFY(recorder.statistics().error.contains(QStringLiteral("Short WAV write")));
}

void MediaTest::rejectsNonFiniteNoiseReductionSamples()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    RecordingSettings settings;
    settings.outputDirectory = directory.path();
    settings.baseName = QStringLiteral("non_finite_noise");
    settings.inputSource = RecordingInputSource::NoiseReductionStages;
    settings.noiseReductionStages = {
        NoiseReductionDataFlowStage::Suppression,
        NoiseReductionDataFlowStage::AutomaticGainControl,
    };
    AudioRecorder recorder;
    QVERIFY(recorder.startRecording(settings));
    QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), RecordingState::Recording, 3000);

    const QVector<float> finite(AudioFrameDecoder::SamplesPerFrame, 0.0F);
    NoiseReductionRecordingFrame nanFrame {
        {{NoiseReductionDataFlowStage::Suppression, finite},
         {NoiseReductionDataFlowStage::AutomaticGainControl, finite}},
        48000, 0, 0,
    };
    nanFrame.stages[0].samples[7] = std::numeric_limits<float>::quiet_NaN();
    NoiseReductionRecordingFrame infinityFrame = nanFrame;
    infinityFrame.stages[0].samples[7] = 0.0F;
    infinityFrame.stages[1].samples[19] = std::numeric_limits<float>::infinity();

    const bool acceptedNan = recorder.enqueueNoiseReductionFrame(nanFrame);
    const bool acceptedInfinity = recorder.enqueueNoiseReductionFrame(infinityFrame);
    const bool stopped = recorder.stopAndWait();

    QVERIFY(!acceptedNan);
    QVERIFY(!acceptedInfinity);
    QVERIFY(stopped);
    QCOMPARE(recorder.state(), RecordingState::Idle);
    QCOMPARE(recorder.statistics().discardedFrames, quint64(2));
    QCOMPARE(recorder.statistics().pendingBytes, quint64(0));
    QCOMPARE(recorder.statistics().inputFrames, quint64(0));
    QCOMPARE(recorder.statistics().dataBytes, quint64(0));
    QVERIFY(recorder.statistics().error.contains(QStringLiteral("finite"), Qt::CaseInsensitive));
}

void MediaTest::mapsNoiseReductionDirectionsToSixControlInterfaces()
{
    const DirectionControlMapping mapping;
    QCOMPARE(DirectionControlMapper::azimuthCode(-90.0, mapping), qint16(-4));
    QCOMPARE(DirectionControlMapper::azimuthCode(0.0, mapping), qint16(0));
    QCOMPARE(DirectionControlMapper::azimuthCode(90.0, mapping), qint16(4));
    QCOMPARE(DirectionControlMapper::elevationCode(-90.0, mapping), qint16(-3));
    QCOMPARE(DirectionControlMapper::elevationCode(0.0, mapping), qint16(0));
    QCOMPARE(DirectionControlMapper::elevationCode(90.0, mapping), qint16(3));
    QCOMPARE(DirectionControlMapper::azimuthDegrees(1, mapping), 22.5);
    QCOMPARE(DirectionControlMapper::elevationDegrees(-1, mapping), -30.0);

    const ContinuousDirectionTarget enhancedA {22.5, -30.0};
    const ContinuousDirectionTarget suppressionB1 {-45.0, 60.0};
    const ContinuousDirectionTarget suppressionB2 {90.0, -90.0};
    const ControlValues values = DirectionControlMapper::controlValues(
        enhancedA, suppressionB1, suppressionB2, mapping);
    QCOMPARE(values.channelValue(0), qint16(1));
    QCOMPARE(values.channelValue(1), qint16(-1));
    QCOMPARE(values.channelValue(2), qint16(-2));
    QCOMPARE(values.channelValue(3), qint16(2));
    QCOMPARE(values.channelValue(4), qint16(4));
    QCOMPARE(values.channelValue(5), qint16(-3));
}

void MediaTest::quantizesContinuousNoiseDirectionsOnlyAtControlBoundary()
{
    const DirectionControlMapping mapping;
    const ContinuousDirectionTarget enhancedA {11.2, -7.4};
    const ContinuousDirectionTarget suppressionB1 {-38.8, 12.6};
    const ContinuousDirectionTarget suppressionB2 {74.9, -33.3};

    const ControlValues values = DirectionControlMapper::controlValues(
        enhancedA, suppressionB1, suppressionB2, mapping);
    QCOMPARE(values.channelValue(0), qint16(0));
    QCOMPARE(values.channelValue(1), qint16(0));
    QCOMPARE(values.channelValue(2), qint16(-2));
    QCOMPARE(values.channelValue(3), qint16(0));
    QCOMPARE(values.channelValue(4), qint16(3));
    QCOMPARE(values.channelValue(5), qint16(-1));
    QCOMPARE(enhancedA.azimuthDegrees, 11.2);
    QCOMPARE(enhancedA.elevationDegrees, -7.4);

    const ContinuousDirectionTarget outside {120.5, -120.25};
    const ContinuousDirectionTarget clamped =
        DirectionControlMapper::clampDirection(outside, mapping);
    QCOMPARE(clamped.azimuthDegrees, 90.0);
    QCOMPARE(clamped.elevationDegrees, -90.0);
}

void MediaTest::clampsAndRejectsInvalidNoiseReductionDirectionMappings()
{
    DirectionControlMapping mapping;
    QCOMPARE(DirectionControlMapper::azimuthCode(-1000.0, mapping), qint16(-4));
    QCOMPARE(DirectionControlMapper::azimuthCode(1000.0, mapping), qint16(4));
    QCOMPARE(DirectionControlMapper::elevationCode(-1000.0, mapping), qint16(-3));
    QCOMPARE(DirectionControlMapper::elevationCode(1000.0, mapping), qint16(3));

    mapping.azimuthMinimumDegrees = -80.0;
    mapping.azimuthMaximumDegrees = 80.0;
    QCOMPARE(DirectionControlMapper::azimuthCode(10.1, mapping), qint16(1));
    QCOMPARE(DirectionControlMapper::azimuthCode(-10.1, mapping), qint16(-1));

    mapping.azimuthMaximumDegrees = mapping.azimuthMinimumDegrees;
    QVERIFY(!mapping.isValid());
    QCOMPARE(DirectionControlMapper::azimuthCode(30.0, mapping), qint16(0));
    QCOMPARE(DirectionControlMapper::azimuthDegrees(3, mapping), 0.0);
}

void MediaTest::referenceContourMatchesHalfPowerOfRaw48Array()
{
    const auto &contour = referenceBeamHalfPowerOffsets();
    QVERIFY(contour.size() > 4);
    QCOMPARE(contour.first(), contour.last());
    const auto microphones = createDefaultArrayGeometry();
    constexpr double waveNumber = 2.0 * std::numbers::pi * 2000.0 / 343.0;
    double horizontalRadius = 0.0;
    double verticalRadius = 0.0;
    for (const auto &offset : contour) {
        std::complex<double> sum;
        for (const auto &mic : microphones) {
            const double phase = waveNumber * (mic.xMeters * offset.x() + mic.yMeters * offset.y());
            sum += std::polar(1.0, phase);
        }
        const double power = std::norm(sum / static_cast<double>(microphones.size()));
        QVERIFY(std::abs(power - 0.5) < 1.0e-7);
        horizontalRadius = std::max(horizontalRadius, offset.x());
        verticalRadius = std::max(verticalRadius, offset.y());
    }
    const double degreesPerRadian = 180.0 / std::numbers::pi;
    const double horizontalDegrees = std::asin(horizontalRadius) * degreesPerRadian;
    const double verticalDegrees = std::asin(verticalRadius) * degreesPerRadian;
    QVERIFY(std::abs(horizontalDegrees - 11.02) < 0.01);
    QVERIFY(std::abs(verticalDegrees - 14.85) < 0.01);

    FractionalDelayBeamformer beamformer;
    beamformer.configure(48000, {0, 0}, {horizontalDegrees, 0}, {0, verticalDegrees});
    const auto beams = beamformer.process(planeWavePayload(0, 0, 0, 2000.0));
    QVERIFY(beams.valid);
    // Samples 80..199 contain five complete cycles after the startup delay.
    const double centre = toneAmplitude(beams.enhancedA, 2000.0, 48000, 80);
    for (const auto *edge : {&beams.suppressionB1, &beams.suppressionB2}) {
        const double ratio = toneAmplitude(*edge, 2000.0, 48000, 80) / centre;
        QVERIFY(std::abs(ratio * ratio - 0.5) < 0.002);
    }
}

void MediaTest::beamformerProcessesFrontToneAndDecodesFirstElement()
{
    FractionalDelayBeamformer beamformer;
    const ContinuousDirectionTarget front {0.0, 0.0};
    beamformer.configure(48000, front, front, front);

    const QByteArray payload = planeWavePayload(0, 0.0, 0.0, 1000.0, 0.40);
    const BeamformedDirectionFrame frame = beamformer.process(payload);

    QVERIFY2(frame.valid, qPrintable(frame.error));
    QCOMPARE(frame.firstElement.size(), AudioFrameDecoder::SamplesPerFrame);
    QCOMPARE(frame.enhancedA.size(), AudioFrameDecoder::SamplesPerFrame);
    QCOMPARE(frame.suppressionB1.size(), AudioFrameDecoder::SamplesPerFrame);
    QCOMPARE(frame.suppressionB2.size(), AudioFrameDecoder::SamplesPerFrame);
    QCOMPARE(frame.firstElement.at(1),
             static_cast<float>((readSample(payload, 1, 0) >> 8) / 32768.0));
    QVERIFY(toneAmplitude(frame.enhancedA, 1000.0, 48000, 100) > 0.35);
}

void MediaTest::beamformerSaturatesRaw48SamplesLikeFrameDecoder()
{
    const auto verifyExtreme = [](qint32 containerValue) {
        QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
        for (int sample = 0;
             sample < AudioFrameDecoder::SamplesPerFrame;
             ++sample) {
            for (int channel = 0;
                 channel < AudioFrameDecoder::ChannelCount;
                 ++channel) {
                putSample(payload, sample, channel, containerValue);
            }
        }

        const NoiseReductionInputFrame decoded =
            NoiseReductionFrameDecoder().decode(payload);
        QVERIFY(decoded.valid);

        FractionalDelayBeamformer beamformer;
        beamformer.configure(48000,
                             {-73.5, 42.25},
                             {17.75, -31.5},
                             {68.25, 26.75});
        const BeamformedDirectionFrame frame = beamformer.process(payload);
        QVERIFY2(frame.valid, qPrintable(frame.error));
        QCOMPARE(frame.firstElement, decoded.channels.at(0));

        const std::array<const QVector<float> *, 3> outputs {{
            &frame.enhancedA,
            &frame.suppressionB1,
            &frame.suppressionB2,
        }};
        for (const QVector<float> *output : outputs) {
            const int startupEnd = firstNonZeroSample(*output);
            QVERIFY(startupEnd > 0);
            for (int sample = startupEnd; sample < output->size(); ++sample) {
                QVERIFY(std::isfinite(output->at(sample)));
                QVERIFY(output->at(sample) >= -1.0f);
                QVERIFY(output->at(sample) <= 1.0f);
            }
        }
    };

    verifyExtreme(std::numeric_limits<qint32>::max());
    verifyExtreme(std::numeric_limits<qint32>::min());
}

void MediaTest::beamformerPreservesDirectionSignAndFractionalDelaySelectivity()
{
    constexpr double SourceAzimuth = 17.3;
    constexpr double SourceElevation = 20.7;
    constexpr double FrequencyHz = 3500.0;
    FractionalDelayBeamformer beamformer;
    beamformer.configure(48000,
                         {SourceAzimuth, SourceElevation},
                         {-37.0, -31.0},
                         {55.0, -45.0});

    QVector<float> matched;
    QVector<float> offset;
    for (int frameIndex = 0; frameIndex < 6; ++frameIndex) {
        const BeamformedDirectionFrame frame = beamformer.process(
            planeWavePayload(frameIndex * AudioFrameDecoder::SamplesPerFrame,
                             SourceAzimuth,
                             SourceElevation,
                             FrequencyHz));
        QVERIFY2(frame.valid, qPrintable(frame.error));
        matched += frame.enhancedA;
        offset += frame.suppressionB1;
    }

    const double matchedRms = rootMeanSquare(matched, 200);
    const double offsetRms = rootMeanSquare(offset, 200);
    QVERIFY2(matchedRms >= offsetRms * 1.5,
             qPrintable(QStringLiteral("matched RMS %1, offset RMS %2")
                            .arg(matchedRms)
                            .arg(offsetRms)));

    double maximumRadiusMetres = 0.0;
    for (const MicrophonePosition &microphone : createDefaultArrayGeometry()) {
        maximumRadiusMetres = std::max(
            maximumRadiusMetres,
            std::hypot(microphone.xMeters, microphone.yMeters));
    }
    const double commonReferenceSamples =
        std::ceil(maximumRadiusMetres * 48000.0 / 343.0) + 2.0;
    QVector<float> expected(matched.size());
    for (int sample = 0; sample < expected.size(); ++sample) {
        expected[sample] = static_cast<float>(
            0.35 * std::sin(2.0 * std::numbers::pi * FrequencyHz
                            * (sample - commonReferenceSamples) / 48000.0));
    }
    const double fractionalDelayError = rootMeanSquareError(matched, expected, 200);
    QVERIFY2(fractionalDelayError < 1.0e-3,
             qPrintable(QStringLiteral("fractional-delay RMS error %1")
                            .arg(fractionalDelayError)));
}

void MediaTest::beamformerKeepsAllDirectionsOnOneAbsoluteTimebase()
{
    constexpr double FrequencyHz = 3200.0;
    constexpr double Amplitude = 0.30;
    const std::array<ContinuousDirectionTarget, 3> targets {{
        {-72.5, 46.25},
        {17.3, -20.7},
        {68.75, 31.5},
    }};

    QString processingError;
    const auto matchedOutput = [&](int selectedDirection) -> QVector<float> {
        FractionalDelayBeamformer beamformer;
        beamformer.configure(48000, targets[0], targets[1], targets[2]);
        QVector<float> output;
        for (int frameIndex = 0; frameIndex < 6; ++frameIndex) {
            const BeamformedDirectionFrame frame = beamformer.process(
                planeWavePayload(frameIndex * AudioFrameDecoder::SamplesPerFrame,
                                 targets[static_cast<size_t>(selectedDirection)]
                                     .azimuthDegrees,
                                 targets[static_cast<size_t>(selectedDirection)]
                                     .elevationDegrees,
                                 FrequencyHz,
                                 Amplitude));
            if (!frame.valid) {
                processingError = frame.error;
                return {};
            }
            if (selectedDirection == 0) {
                output += frame.enhancedA;
            } else if (selectedDirection == 1) {
                output += frame.suppressionB1;
            } else {
                output += frame.suppressionB2;
            }
        }
        return output;
    };

    const QVector<float> enhancedA = matchedOutput(0);
    const QVector<float> suppressionB1 = matchedOutput(1);
    const QVector<float> suppressionB2 = matchedOutput(2);
    QVERIFY2(processingError.isEmpty(), qPrintable(processingError));
    QCOMPARE(enhancedA.size(), suppressionB1.size());
    QCOMPARE(enhancedA.size(), suppressionB2.size());

    double maximumRadiusMetres = 0.0;
    for (const MicrophonePosition &microphone : createDefaultArrayGeometry()) {
        maximumRadiusMetres = std::max(
            maximumRadiusMetres,
            std::hypot(microphone.xMeters, microphone.yMeters));
    }
    const double commonReferenceSamples =
        std::ceil(maximumRadiusMetres * 48000.0 / 343.0) + 2.0;
    QVector<float> expected(enhancedA.size());
    for (int sample = 0; sample < expected.size(); ++sample) {
        expected[sample] = static_cast<float>(
            Amplitude * std::sin(2.0 * std::numbers::pi * FrequencyHz
                                 * (sample - commonReferenceSamples) / 48000.0));
    }

    const double enhancedError = rootMeanSquareError(enhancedA, expected, 200);
    const double b1Error = rootMeanSquareError(suppressionB1, expected, 200);
    const double b2Error = rootMeanSquareError(suppressionB2, expected, 200);
    QVERIFY2(enhancedError < 1.0e-3,
             qPrintable(QStringLiteral("enhancedA absolute-time RMS error %1")
                            .arg(enhancedError)));
    QVERIFY2(b1Error < 1.0e-3,
             qPrintable(QStringLiteral("suppressionB1 absolute-time RMS error %1")
                            .arg(b1Error)));
    QVERIFY2(b2Error < 1.0e-3,
             qPrintable(QStringLiteral("suppressionB2 absolute-time RMS error %1")
                            .arg(b2Error)));
}

void MediaTest::beamformerDoesNotQuantizeDirectionsAtControlBoundary()
{
    const ContinuousDirectionTarget first {-10.0, -14.0};
    const ContinuousDirectionTarget second {10.0, 14.0};
    const DirectionControlMapping mapping;
    QCOMPARE(DirectionControlMapper::azimuthCode(first.azimuthDegrees, mapping),
             DirectionControlMapper::azimuthCode(second.azimuthDegrees, mapping));
    QCOMPARE(DirectionControlMapper::elevationCode(first.elevationDegrees, mapping),
             DirectionControlMapper::elevationCode(second.elevationDegrees, mapping));

    FractionalDelayBeamformer beamformer;
    beamformer.configure(48000, first, second, {75.0, -60.0});
    QVector<float> firstOutput;
    QVector<float> secondOutput;
    for (int frameIndex = 0; frameIndex < 5; ++frameIndex) {
        const BeamformedDirectionFrame frame = beamformer.process(
            planeWavePayload(frameIndex * AudioFrameDecoder::SamplesPerFrame,
                             first.azimuthDegrees,
                             first.elevationDegrees,
                             5000.0));
        QVERIFY2(frame.valid, qPrintable(frame.error));
        firstOutput += frame.enhancedA;
        secondOutput += frame.suppressionB1;
    }

    QVERIFY(rootMeanSquare(firstOutput, 200)
            > rootMeanSquare(secondOutput, 200) * 1.05);
    QVERIFY(rootMeanSquareError(firstOutput, secondOutput, 200) > 1.0e-3);
}

void MediaTest::beamformerUsesCommonReferenceAndPreservesFrameHistory()
{
    FractionalDelayBeamformer beamformer;
    beamformer.configure(48000, {-80.0, 70.0}, {0.0, 0.0}, {80.0, -70.0});
    const QByteArray dcPayload = constantArrayPayload(0.25f);
    const BeamformedDirectionFrame first = beamformer.process(dcPayload);
    QVERIFY2(first.valid, qPrintable(first.error));

    const int enhancedStart = firstNonZeroSample(first.enhancedA);
    QCOMPARE(enhancedStart, firstNonZeroSample(first.suppressionB1));
    QCOMPARE(enhancedStart, firstNonZeroSample(first.suppressionB2));
    QVERIFY(enhancedStart > 0);
    for (int sample = enhancedStart; sample < AudioFrameDecoder::SamplesPerFrame; ++sample) {
        QVERIFY(std::abs(first.enhancedA.at(sample) - 0.25f) < 1.0e-5f);
        QVERIFY(std::abs(first.suppressionB1.at(sample) - 0.25f) < 1.0e-5f);
        QVERIFY(std::abs(first.suppressionB2.at(sample) - 0.25f) < 1.0e-5f);
    }

    beamformer.configure(48000, {-45.5, 11.25}, {16.75, -22.5}, {71.0, 33.0});
    const BeamformedDirectionFrame continued = beamformer.process(dcPayload);
    QVERIFY2(continued.valid, qPrintable(continued.error));
    QVERIFY(std::abs(continued.enhancedA.first() - 0.25f) < 1.0e-5f);
    QVERIFY(std::abs(continued.suppressionB1.first() - 0.25f) < 1.0e-5f);
    QVERIFY(std::abs(continued.suppressionB2.first() - 0.25f) < 1.0e-5f);

    beamformer.reset();
    const BeamformedDirectionFrame reset = beamformer.process(dcPayload);
    QCOMPARE(firstNonZeroSample(reset.enhancedA), enhancedStart);
}

void MediaTest::beamformerClampsAndFallsBackFromInvalidDirections()
{
    FractionalDelayBeamformer sanitized;
    sanitized.configure(48000, {0.0, 0.0}, {180.0, -90.0}, {-180.0, 90.0});
    FractionalDelayBeamformer invalid;
    invalid.configure(48000,
                      {std::numeric_limits<double>::quiet_NaN(),
                       std::numeric_limits<double>::infinity()},
                      {240.0, -120.0},
                      {-240.0, 120.0});
    // The planar array has the same delays for directions mirrored across its plane.
    FractionalDelayBeamformer front;
    front.configure(48000, {60, 0}, {-55, 10}, {30, -18});
    FractionalDelayBeamformer back;
    back.configure(48000, {120, 0}, {-125, 10}, {150, -18});

    for (int frameIndex = 0; frameIndex < 3; ++frameIndex) {
        const QByteArray payload = planeWavePayload(
            frameIndex * AudioFrameDecoder::SamplesPerFrame,
            23.0,
            -17.0,
            4200.0);
        const BeamformedDirectionFrame expected = sanitized.process(payload);
        const BeamformedDirectionFrame actual = invalid.process(payload);
        const auto frontFrame = front.process(payload);
        const auto backFrame = back.process(payload);
        QCOMPARE(frontFrame.enhancedA, backFrame.enhancedA);
        QCOMPARE(frontFrame.suppressionB1, backFrame.suppressionB1);
        QCOMPARE(frontFrame.suppressionB2, backFrame.suppressionB2);
        QVERIFY2(actual.valid, qPrintable(actual.error));
        QCOMPARE(actual.enhancedA, expected.enhancedA);
        QCOMPARE(actual.suppressionB1, expected.suppressionB1);
        QCOMPARE(actual.suppressionB2, expected.suppressionB2);
    }
}

void MediaTest::beamformerBoundsPublicSampleRate()
{
    const auto verifyEquivalent = [](int suppliedSampleRate,
                                     int expectedSampleRate) {
        const ContinuousDirectionTarget enhancedA {-41.25, 28.5};
        const ContinuousDirectionTarget suppressionB1 {16.75, -33.25};
        const ContinuousDirectionTarget suppressionB2 {72.5, 44.75};
        FractionalDelayBeamformer supplied;
        supplied.configure(suppliedSampleRate,
                           enhancedA,
                           suppressionB1,
                           suppressionB2);
        FractionalDelayBeamformer expected;
        expected.configure(expectedSampleRate,
                           enhancedA,
                           suppressionB1,
                           suppressionB2);

        const QByteArray payload = constantArrayPayload(0.25f);
        for (int frameIndex = 0; frameIndex < 2; ++frameIndex) {
            const BeamformedDirectionFrame actual = supplied.process(payload);
            const BeamformedDirectionFrame reference = expected.process(payload);
            QVERIFY2(actual.valid, qPrintable(actual.error));
            QVERIFY2(reference.valid, qPrintable(reference.error));
            QCOMPARE(actual.firstElement, reference.firstElement);
            QCOMPARE(actual.enhancedA, reference.enhancedA);
            QCOMPARE(actual.suppressionB1, reference.suppressionB1);
            QCOMPARE(actual.suppressionB2, reference.suppressionB2);
        }
    };

    verifyEquivalent(10'000'000, 192000);
    verifyEquivalent(0, AudioFrameDecoder::DefaultSampleRate);
    verifyEquivalent(std::numeric_limits<int>::min(),
                     AudioFrameDecoder::DefaultSampleRate);
}

void MediaTest::beamformerRejectsWrongPayloadSizeWithoutResettingHistory()
{
    FractionalDelayBeamformer beamformer;
    beamformer.configure(48000, {0.0, 0.0}, {20.0, 10.0}, {-20.0, -10.0});
    const QByteArray dcPayload = constantArrayPayload(0.25f);
    QVERIFY(beamformer.process(dcPayload).valid);

    const BeamformedDirectionFrame invalid = beamformer.process(
        QByteArray(AudioFrameDecoder::FramePayloadBytes - 1, char(0)));
    QVERIFY(!invalid.valid);
    QVERIFY(!invalid.error.isEmpty());

    const BeamformedDirectionFrame continued = beamformer.process(dcPayload);
    QVERIFY2(continued.valid, qPrintable(continued.error));
    QCOMPARE(continued.enhancedA.size(), AudioFrameDecoder::SamplesPerFrame);
    QVERIFY(std::abs(continued.enhancedA.first() - 0.25f) < 1.0e-5f);
}

void MediaTest::decodesOnlyFirstFourNoiseReductionChannels()
{
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    for (int channel = 0; channel < AudioFrameDecoder::ChannelCount; ++channel) {
        fillChannelSamples(payload, channel, (channel + 1) * 100 * 256);
    }

    const NoiseReductionInputFrame decoded =
        NoiseReductionFrameDecoder().decode(payload);
    QVERIFY(decoded.valid);
    for (int channel = 0; channel < 4; ++channel) {
        QCOMPARE(decoded.channels.at(channel).size(),
                 AudioFrameDecoder::SamplesPerFrame);
        QVERIFY(qAbs(decoded.channels.at(channel).first()
                     - static_cast<float>((channel + 1) * 100) / 32768.0f)
                < 1.0e-6f);
    }

    QByteArray changed = payload;
    for (int channel = 4; channel < AudioFrameDecoder::ChannelCount; ++channel) {
        fillChannelSamples(changed, channel, -(channel + 1) * 1000 * 256);
    }
    const NoiseReductionInputFrame changedDecoded =
        NoiseReductionFrameDecoder().decode(changed);
    QVERIFY(changedDecoded.valid);
    QCOMPARE(changedDecoded.channels, decoded.channels);
}

void MediaTest::rejectsInvalidNoiseReductionPayload()
{
    const NoiseReductionInputFrame decoded =
        NoiseReductionFrameDecoder().decode(QByteArray(128, char(0)));
    QVERIFY(!decoded.valid);
    QVERIFY(decoded.error.contains(QStringLiteral("38400")));
}

void MediaTest::suppressesOneAndTwoReferenceComponentsWithWienerFilter()
{
    constexpr int SampleRate = 48000;
    constexpr int SampleCount = SampleRate * 2;
    QVector<float> target(SampleCount);
    QVector<float> b1(SampleCount);
    QVector<float> b2(SampleCount);
    QVector<float> enhanced(SampleCount);
    std::mt19937 generator(7319);
    std::normal_distribution<float> noise(0.0f, 0.16f);
    for (int index = 0; index < SampleCount; ++index) {
        target[index] = 0.20f * std::sin(
            2.0 * std::numbers::pi * 1000.0 * index / SampleRate);
        b1[index] = noise(generator);
        b2[index] = noise(generator);
        enhanced[index] =
            target.at(index) + 0.85f * b1.at(index) + 0.65f * b2.at(index);
    }

    WienerNoiseReducer single;
    single.setAlgorithm(NoiseReductionAlgorithm::AdaptiveWiener);
    single.setMode(NoiseReductionMode::SinglePoint);
    const QVector<float> singleOutput = single.process(enhanced, b1, b2);

    WienerNoiseReducer dual;
    dual.setAlgorithm(NoiseReductionAlgorithm::AdaptiveWiener);
    dual.setMode(NoiseReductionMode::TwoPoint);
    const QVector<float> dualOutput = dual.process(enhanced, b1, b2);

    constexpr int SettlingSamples = 12000;
    const double inputError =
        rootMeanSquareError(enhanced, target, SettlingSamples);
    const double singleError =
        rootMeanSquareError(singleOutput, target, SettlingSamples);
    const double dualError =
        rootMeanSquareError(dualOutput, target, SettlingSamples);
    QVERIFY2(singleError < inputError * 0.82,
             qPrintable(QStringLiteral("single=%1 input=%2")
                            .arg(singleError)
                            .arg(inputError)));
    QVERIFY2(dualError < singleError * 0.78,
             qPrintable(QStringLiteral("dual=%1 single=%2")
                            .arg(dualError)
                            .arg(singleError)));
}

void MediaTest::appliesFixedWienerCoefficientsIndependently()
{
    constexpr int SampleRate = 48000;
    constexpr int SampleCount = SampleRate;
    constexpr int SettlingSamples = 4096;
    QVector<float> b1(SampleCount);
    QVector<float> b2(SampleCount);
    QVector<float> enhancedSingle(SampleCount);
    QVector<float> enhancedDual(SampleCount);
    for (int index = 0; index < SampleCount; ++index) {
        b1[index] = 0.3f * std::sin(
            2.0 * std::numbers::pi * 750.0 * index / SampleRate);
        b2[index] = 0.3f * std::sin(
            2.0 * std::numbers::pi * 3000.0 * index / SampleRate);
        enhancedSingle[index] = b1.at(index);
        enhancedDual[index] = b1.at(index) + b2.at(index);
    }

    WienerNoiseReducer bypass;
    bypass.setAlgorithm(NoiseReductionAlgorithm::FixedParameterWiener);
    bypass.setMode(NoiseReductionMode::SinglePoint);
    bypass.setSuppressionCoefficients(0.0, 5.0, 5.0);
    const QVector<float> bypassOutput =
        bypass.process(enhancedSingle, b1, b2);

    WienerNoiseReducer single;
    single.setAlgorithm(NoiseReductionAlgorithm::FixedParameterWiener);
    single.setMode(NoiseReductionMode::SinglePoint);
    single.setSuppressionCoefficients(3.0, 5.0, 5.0);
    const QVector<float> singleOutput =
        single.process(enhancedSingle, b1, b2);
    const double bypassAmplitude =
        toneAmplitude(bypassOutput, 750.0, SampleRate, SettlingSamples);
    const double singleAmplitude =
        toneAmplitude(singleOutput, 750.0, SampleRate, SettlingSamples);
    QVERIFY(bypassAmplitude > 0.28);
    QVERIFY(singleAmplitude > bypassAmplitude * 0.22);
    QVERIFY(singleAmplitude < bypassAmplitude * 0.28);

    WienerNoiseReducer suppressB1;
    suppressB1.setAlgorithm(NoiseReductionAlgorithm::FixedParameterWiener);
    suppressB1.setMode(NoiseReductionMode::TwoPoint);
    suppressB1.setSuppressionCoefficients(3.0, 10.0, 0.0);
    const QVector<float> b1Output =
        suppressB1.process(enhancedDual, b1, b2);
    QVERIFY(toneAmplitude(b1Output, 750.0, SampleRate, SettlingSamples)
            < toneAmplitude(b1Output, 3000.0, SampleRate, SettlingSamples)
                * 0.2);

    WienerNoiseReducer suppressB2;
    suppressB2.setAlgorithm(NoiseReductionAlgorithm::FixedParameterWiener);
    suppressB2.setMode(NoiseReductionMode::TwoPoint);
    suppressB2.setSuppressionCoefficients(3.0, 0.0, 10.0);
    const QVector<float> b2Output =
        suppressB2.process(enhancedDual, b1, b2);
    QVERIFY(toneAmplitude(b2Output, 3000.0, SampleRate, SettlingSamples)
            < toneAmplitude(b2Output, 750.0, SampleRate, SettlingSamples)
                * 0.2);

    suppressB1.reset();
    suppressB1.setSuppressionCoefficients(3.0, 15.25, -1.0);
    QCOMPARE(suppressB1.process(enhancedDual, b1, b2), b1Output);
    suppressB2.reset();
    suppressB2.setSuppressionCoefficients(3.0, -1.0, 100.0);
    QCOMPARE(suppressB2.process(enhancedDual, b1, b2), b2Output);
}

void MediaTest::changingCoefficientsKeepsTheCurrentAudioWindow()
{
    WienerNoiseReducer reducer;
    reducer.setMode(NoiseReductionMode::TwoPoint);
    const QVector<float> prefix(WienerNoiseReducer::FftSize - 1, 0.2f);
    QVERIFY(reducer.process(prefix, prefix, prefix).isEmpty());
    reducer.setSuppressionCoefficients(3.0, 2.0, 6.0);
    const QVector<float> sample{0.2f};
    QCOMPARE(reducer.process(sample, sample, sample).size(), WienerNoiseReducer::HopSize);
}

void MediaTest::flushesExactlyTheRemainingWienerSamples()
{
    for (const int samples : {200, 512, 1023, 1024, 1300, 2048}) {
        WienerNoiseReducer reducer;
        QVector<float> input(samples, 0.4f), reference(samples, 0.0f);
        const auto prefix = reducer.process(input, reference, reference);
        const auto suffix = reducer.finish();
        QCOMPARE(prefix.size() + suffix.size(), samples);
        QVERIFY(rootMeanSquare(suffix, 0) > 0);
        QVERIFY(reducer.finish().isEmpty());
    }
}

void MediaTest::offlineShortClipPublishesFinalMonitorData_data()
{
    QTest::addColumn<bool>("logMmseEnabled");
    QTest::newRow("suppression") << false;
    QTest::newRow("suppression-and-logmmse") << true;
}

void MediaTest::offlineShortClipPublishesFinalMonitorData()
{
    QFETCH(bool, logMmseEnabled);
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.monitorEnabled = false;
    settings.logMmse.enabled = logMmseEnabled;
    settings.firstPlotSource = NoiseSignalSource::Denoised;
    worker.configure(settings, 48000);
    worker.setActive(true);
    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    const auto sample = constantArrayPayload(0.3f);
    worker.processRawFrame(sample, 3, 0);
    QCOMPARE(plots.size(), 0);
    worker.finishMonitorStream();
    QCOMPARE(plots.size(), 1);
    const auto plot = qvariant_cast<NoiseReductionPlotFrame>(plots.first().first());
    const int filterDelay = logMmseEnabled ? settings.logMmse.fftSize : 0;
    QCOMPARE(plot.first.waveform.size(), AudioFrameDecoder::SamplesPerFrame + filterDelay);
    QCOMPARE(plot.timestampMicroseconds, 3004167);
    QVERIFY(rootMeanSquare(plot.first.waveform, filterDelay) > 0);
    worker.finishMonitorStream();
    QCOMPARE(plots.size(), 1);
    worker.setActive(false);
    worker.setActive(true);
    worker.finishMonitorStream();
    QCOMPARE(plots.size(), 1);
}

void MediaTest::keepsWienerOutputFiniteForSilentAndDegenerateReferences()
{
    QVector<float> silence(8192, 0.0f);
    WienerNoiseReducer reducer;
    reducer.setAlgorithm(NoiseReductionAlgorithm::AdaptiveWiener);
    reducer.setMode(NoiseReductionMode::TwoPoint);
    const QVector<float> silentOutput =
        reducer.process(silence, silence, silence);
    QVERIFY(!silentOutput.isEmpty());
    for (float sample : silentOutput) {
        QVERIFY(std::isfinite(sample));
        QCOMPARE(sample, 0.0f);
    }

    reducer.reset();
    QVector<float> enhanced(8192);
    QVector<float> reference(8192);
    for (int index = 0; index < enhanced.size(); ++index) {
        reference[index] = 0.2f * std::sin(
            2.0 * std::numbers::pi * 700.0 * index / 48000.0);
        enhanced[index] = 0.5f * reference.at(index);
    }
    const QVector<float> output =
        reducer.process(enhanced, reference, reference);
    QVERIFY(!output.isEmpty());
    for (float sample : output) {
        QVERIFY(std::isfinite(sample));
        QVERIFY(sample >= -1.0f && sample <= 1.0f);
    }
}

void MediaTest::appliesAndResetsFourthOrderBandPassFilter()
{
    constexpr int SampleRate = 48000;
    constexpr int SampleCount = SampleRate * 2;
    constexpr int SettlingSamples = SampleRate / 2;
    QVector<float> input(SampleCount);
    for (int index = 0; index < input.size(); ++index) {
        input[index] =
            0.15f * std::sin(
                2.0 * std::numbers::pi * 40.0 * index / SampleRate)
            + 0.15f * std::sin(
                2.0 * std::numbers::pi * 1000.0 * index / SampleRate)
            + 0.15f * std::sin(
                2.0 * std::numbers::pi * 12000.0 * index / SampleRate);
    }

    BandPassFilter filter;
    QVERIFY(filter.configure(SampleRate, 100.0, 8000.0));
    const QVector<float> output = filter.process(input);
    QCOMPARE(output.size(), input.size());
    const double inputMid =
        toneAmplitude(input, 1000.0, SampleRate, SettlingSamples);
    const double outputLow =
        toneAmplitude(output, 40.0, SampleRate, SettlingSamples);
    const double outputMid =
        toneAmplitude(output, 1000.0, SampleRate, SettlingSamples);
    const double outputHigh =
        toneAmplitude(output, 12000.0, SampleRate, SettlingSamples);
    QVERIFY(outputMid > inputMid * 0.9);
    QVERIFY(outputLow < outputMid * 0.2);
    QVERIFY(outputHigh < outputMid * 0.5);

    filter.reset();
    const QVector<float> repeated = filter.process(input);
    QCOMPARE(repeated, output);
    QVERIFY(filter.process({}).isEmpty());
    QVERIFY(!filter.configure(SampleRate, 0.0, 8000.0));
    QVERIFY(!filter.configure(SampleRate, 8000.0, 100.0));
    QVERIFY(!filter.configure(SampleRate, 100.0, SampleRate / 2.0));
}

void MediaTest::logMmseProducesFiniteChunkIndependentStreamingOutput()
{
    constexpr int SampleRate = 48000;
    QVector<float> input(8192);
    std::mt19937 generator(20260729);
    std::normal_distribution<float> noise(0.0f, 0.035f);
    for (int index = 0; index < input.size(); ++index) {
        input[index] =
            0.12f * std::sin(
                2.0 * std::numbers::pi * 900.0 * index / SampleRate)
            + noise(generator);
    }

    LogMmseSettings settings;
    settings.enabled = true;
    LogMmseProcessor wholeProcessor;
    QVERIFY(wholeProcessor.configure(SampleRate, settings));
    const QVector<float> whole = wholeProcessor.process(input);
    QCOMPARE(whole.size(), input.size());

    LogMmseProcessor chunkedProcessor;
    QVERIFY(chunkedProcessor.configure(SampleRate, settings));
    QVector<float> chunked;
    const QVector<int> chunkSizes {73, 511, 19, 1024, 257, 333};
    int inputOffset = 0;
    int chunkIndex = 0;
    while (inputOffset < input.size()) {
        const int count = std::min(
            chunkSizes.at(chunkIndex % chunkSizes.size()),
            static_cast<int>(input.size()) - inputOffset);
        chunked += chunkedProcessor.process(input.mid(inputOffset, count));
        inputOffset += count;
        ++chunkIndex;
    }

    QCOMPARE(chunked.size(), input.size());
    for (int index = 0; index < whole.size(); ++index) {
        QVERIFY(std::isfinite(whole.at(index)));
        QVERIFY(std::isfinite(chunked.at(index)));
        QVERIFY(qAbs(whole.at(index) - chunked.at(index)) < 1.0e-6f);
    }
}

void MediaTest::logMmseRejectsInvalidConfigurationAndKeepsSilenceStable()
{
    LogMmseSettings settings;
    LogMmseProcessor processor;
    settings.fftSize = 300;
    QVERIFY(!processor.configure(48000, settings));
    settings.fftSize = 512;
    settings.overlapRatio = 1.0;
    QVERIFY(!processor.configure(48000, settings));
    settings.overlapRatio = 0.5;
    QVERIFY(processor.configure(48000, settings));

    const QVector<float> output =
        processor.process(QVector<float>(4096, 0.0f));
    QCOMPARE(output.size(), 4096);
    for (float sample : output) {
        QVERIFY(std::isfinite(sample));
        QVERIFY(qAbs(sample) < 1.0e-7f);
    }
}

void MediaTest::automaticGainControlConvergesAndLimitsOutput()
{
    AutomaticGainControlSettings settings;
    settings.enabled = true;
    AutomaticGainControl control;
    constexpr int SampleRate = 48000;
    QVERIFY(control.configure(SampleRate, settings));
    QVector<float> quiet(SampleRate * 4);
    for (int index = 0; index < quiet.size(); ++index) {
        quiet[index] = 0.01f * std::sin(
            2.0 * std::numbers::pi * 1000.0 * index / SampleRate);
    }
    const QVector<float> raised = control.process(quiet);
    QCOMPARE(raised.size(), quiet.size());
    const double tailRms = rootMeanSquare(raised, SampleRate * 3);
    QVERIFY(tailRms > 0.1059);
    QVERIFY(tailRms < 0.1496);

    control.reset();
    const QVector<float> limited =
        control.process(QVector<float>(SampleRate, 1.0f));
    constexpr double LimiterAmplitude = 0.8912509381337456;
    for (float sample : limited) {
        QVERIFY(std::isfinite(sample));
        QVERIFY(qAbs(sample) <= LimiterAmplitude + 1.0e-6);
    }
}

void MediaTest::automaticGainControlRejectsInvalidConfiguration()
{
    AutomaticGainControl control;
    AutomaticGainControlSettings settings;
    settings.attackMilliseconds = 0.0;
    QVERIFY(!control.configure(48000, settings));
    settings.attackMilliseconds = 20.0;
    settings.releaseMilliseconds = -1.0;
    QVERIFY(!control.configure(48000, settings));
    settings.releaseMilliseconds = 300.0;
    settings.maximumAttenuationDb = 1.0;
    QVERIFY(!control.configure(48000, settings));
    settings.maximumAttenuationDb = -20.0;
    settings.limiterLevelDbfs = 1.0;
    QVERIFY(!control.configure(48000, settings));
}

void MediaTest::liveSpeechPreservesOnAxisPhaseAfterRetarget_data()
{
    QTest::addColumn<bool>("clarity");
    QTest::newRow("original") << false;
    QTest::newRow("clarity") << true;
}

void MediaTest::liveSpeechPreservesOnAxisPhaseAfterRetarget()
{
    QFETCH(bool, clarity);
    LiveDirectionalBeamformer filter;
    constexpr int bin = 139;
    filter.configure(bin, bin);
    filter.setClarity(clarity);
    filter.focusSide(0, -33, -12, 1.f);
    filter.focusSide(1, 20, 15, 1.f);
    const auto geometry = createDefaultArrayGeometry();
    const double omega = 2 * std::numbers::pi * bin * 48000.0 / 4096.0;
    for (const auto azimuth : {-23.0, 36.0}) {
        filter.setDirection(azimuth, 19.0);
        const auto direction = directionFromAngles(azimuth, 19.0);
        std::array<std::complex<float>, 48> input;
        for (int h = 0; h < 90; ++h) {
            const auto speech = std::polar(0.55f, float(h * 1.24));
            const auto interferer = std::polar(2.0f, float(h * 0.78));
            for (int i = 0; i < 48; ++i) {
                const auto &mic = geometry[i];
                const double delay = (direction.x() * mic.xMeters + direction.y() * mic.yMeters)
                    / BeamSoundSpeedMetresPerSecond;
                input[i] = speech * std::polar(1.0f, float(-omega * delay));
                if (h < 70) input[i] += interferer * std::polar(1.0f, float(i * 1.17));
            }
            if (h == 75) filter.focusSide(1, azimuth, 19., 1.f);
            if (h == 82) filter.focusSide(0, azimuth, 19., 0.f);
            const auto result = filter.process(bin, input.data(), h % 6);
            QVERIFY(std::isfinite(std::abs(result)));
            if (h > 80) QVERIFY(std::abs(result - speech) < 2.e-4f);
        }
    }
}

void MediaTest::liveSpeechKeepsInterferenceDownThroughBriefPauses()
{
    // Broadcast bass continues through brief pauses in the higher speech bands.
    // Reopening unfiltered A across all bins would make the bass leap back up.
    using C = std::complex<float>;
    constexpr int first = 10, last = 223, bass = 29;
    LiveDirectionalBeamformer filter;
    filter.configure(first, last);
    const auto geometry = createDefaultArrayGeometry();
    const auto other = directionFromAngles(-42.0, -18.0);
    std::array<std::array<C, 48>, last + 1> phase;
    std::vector<C> spectra((last + 1) * 48);
    for (int bin = first; bin <= last; ++bin) {
        for (int ch = 0; ch < 48; ++ch) {
            const auto &mic = geometry[ch];
            const double dt = (mic.xMeters * other.x() + mic.yMeters * other.y())
                / BeamSoundSpeedMetresPerSecond;
            phase[bin][ch] = std::polar(1.f, float(-2 * std::numbers::pi * bin * 48000 / 4096 * dt));
        }
    }
    float worst = 0.f;
    for (int hop = 0; hop < 160; ++hop) {
        const bool pause = hop >= 100 && hop % 17 < 3;
        const C broadcast = std::polar(1.f, 0.51f * hop);
        for (int bin = first; bin <= last; ++bin) {
            for (int ch = 0; ch < 48; ++ch) {
                spectra[48 * bin + ch] = pause && bin != bass ? C(1.f, 0.f)
                    : broadcast * phase[bin][ch];
            }
        }
        filter.updateTargetPresence(spectra.data());
        const C output = filter.process(bass, spectra.data() + bass * 48, hop % 6);
        if (hop >= 100) worst = std::max(worst, std::abs(output));
    }
    QVERIFY2(worst < 0.12f, qPrintable(QString::number(worst)));
}

void MediaTest::liveSuppressionFollowsMovedMarker_data()
{
    QTest::addColumn<bool>("enhanced");
    QTest::newRow("original") << false;
    QTest::newRow("dual-marker") << true;
}

void MediaTest::liveSuppressionFollowsMovedMarker()
{
    QFETCH(bool, enhanced);
    using C = std::complex<float>;
    const auto geometry = createDefaultArrayGeometry();
    const ContinuousDirectionTarget noise{-36,-26}, away{49,28}, other{58,39}, target{8,-24};
    const auto direction = directionFromAngles(noise.azimuthDegrees,noise.elevationDegrees);
    constexpr int first = 76, last = 105;
    std::array<std::array<C,48>,last-first+1> manifold{};
    for (int k=first; k<=last; ++k) {
        for (int ch=0; ch<48; ++ch) {
            const auto &mic=geometry[ch];
            const double seconds=(direction.x()*mic.xMeters+direction.y()*mic.yMeters)/BeamSoundSpeedMetresPerSecond;
            manifold[k-first][ch]=std::polar(1.f,float(-2*std::numbers::pi*k*(48000./4096)*seconds));
        }
    }
    for (bool moveB2 : {false,true}) {
        LiveResidualReferences filter;
        filter.setEnhancedUsb(enhanced);
        std::array<C,LiveResidualReferences::Bins> out{};
        std::array<C,48> channels{};
        auto point = [&](ContinuousDirectionTarget d) {
            const double coefficient = enhanced ? 10.0 : 5.0;
            filter.configure(target, moveB2 ? other : d, moveB2 ? d : other, coefficient, coefficient);
        };
        point(away);
        std::array<double,3> outputEnergy{};
        std::array<double,3> coverage{};
        std::mt19937 rng(116);
        std::uniform_real_distribution<float> uniform(-1,1);
        for (int frame=0; frame<180; ++frame) {
            if (frame==60) point(noise);
            if (frame==120) point(away);
            filter.beginFrame();
            for (int k=first; k<=last; ++k) {
                const C n=std::polar(1.f, uniform(rng)*3.f);
                for (int ch=0; ch<48; ++ch) channels[ch]=manifold[k-first][ch]*n;
                out[k]=.18f*n;
                filter.observe(k,channels.data(),out[k]);
            }
            filter.apply(out);
            if (enhanced && frame == 62)
                QVERIFY(filter.selectedFraction(90, true) > .94f);
            if (enhanced && frame == 130)
                QVERIFY(filter.selectedFraction(90, true) < .35f);
            if (frame%60>=35) coverage[frame/60] += filter.selectedFraction((first+last)/2);
            if (frame%60>=35)
                for (int k=first; k<=last; ++k) outputEnergy[frame/60]+=std::norm(out[k]);
        }
        QVERIFY(coverage[1] > coverage[0] + 3.0);
        QVERIFY(coverage[1] > coverage[2] + 3.0);
        QVERIFY(outputEnergy[1] < .4*outputEnergy[0]);
        QVERIFY(outputEnergy[1] < .4*outputEnergy[2]);
    }
}

void MediaTest::clarityKeepsOnAxisHarmonicsWithLeakedUsb()
{
    using C = std::complex<float>;
    LiveResidualReferences filter;
    filter.setEnhancedUsb(true);
    filter.configure({}, {40, 5}, {-35, -7}, 5, 5);
    std::array<C, LiveResidualReferences::Bins> reference{}, output{};
    std::array<C, 48> input{};
    // A sustained voiced chord leaking into the USB microphone has no blocked component.
    constexpr std::array<int, 8> tones{26, 39, 52, 65, 78, 91, 104, 117};
    for (int frame = 0; frame < 180; ++frame) {
        for (int k : tones) reference[k] = std::polar(.12f, float(k * frame * .013));
        filter.externalFrame(reference, .12f);
        filter.beginFrame();
        for (int k : tones) {
            output[k] = .04f * reference[k];
            input.fill(output[k]);
            filter.observe(k, input.data(), output[k]);
        }
        filter.apply(output);
        for (int k : tones) QVERIFY(std::abs(output[k] - .04f * reference[k]) < 1.e-5f);
    }
}

void MediaTest::liveSideReferencesPreserveWeakSpeech()
{
    using C = std::complex<float>;
    constexpr int bin = 144;
    const auto geometry = createDefaultArrayGeometry();
    const std::array<ContinuousDirectionTarget, 2> sides{{{-35, 6}, {42, -12}}};
    for (int side = 0; side < 2; ++side) {
        LiveResidualReferences filter;
        filter.configure({}, sides[0], sides[1], side == 0 ? 5 : 0, side == 1 ? 5 : 0);
        const auto u = directionFromAngles(sides[side].azimuthDegrees, sides[side].elevationDegrees);
        std::array<C, 48> phase{}, snapshot{};
        std::array<C, LiveResidualReferences::Bins> output{};
        for (int ch = 0; ch < 48; ++ch) {
            const auto &mic = geometry[ch];
            const double delay = (u.x()*mic.xMeters + u.y()*mic.yMeters) / BeamSoundSpeedMetresPerSecond;
            phase[ch] = std::polar(1.f, float(-2*std::numbers::pi*bin*(48000./4096)*delay));
        }
        float residualPower = 0, originalPower = 0;
        std::mt19937 rng(4181);
        std::uniform_real_distribution<float> random(-1, 1);
        for (int hop = 0; hop < 200; ++hop) {
            const C speech = .035f * C(random(rng), random(rng));
            const C noise = hop < 140 ? C(random(rng), random(rng)) : C{};
            for (int ch = 0; ch < 48; ++ch) snapshot[ch] = speech + phase[ch]*noise;
            output[bin] = speech + .35f*noise;
            filter.beginFrame();
            filter.observe(bin, snapshot.data(), output[bin]);
            filter.apply(output);
            if (hop >= 70 && hop < 140) {
                residualPower += std::norm(output[bin] - speech);
                originalPower += std::norm(.35f*noise);
            }
            if (hop >= 185) QVERIFY(std::abs(output[bin] - speech) < 2.e-5f);
        }
        QVERIFY(residualPower < .23f*originalPower);
    }
}

void MediaTest::broadbandReferenceSelectsSpatialRejectionWithoutPointMarkers()
{
    using C = LiveResidualReferences::Complex;
    LiveResidualReferences ref;
    ref.setEnhancedUsb(true);
    ref.configure({}, {50, 20}, {-40, -20}, 0, 0);
    std::array<C, 48> microphones;
    std::array<C, LiveResidualReferences::Bins> usb{}, output{};
    std::mt19937 engine(1207);
    std::normal_distribution<float> sample(0, .1f);
    for (int frame = 0; frame < 120; ++frame) {
        for (int k = 80; k <= 210; ++k) usb[k] = C{sample(engine), sample(engine)};
        ref.externalFrame(usb, .1f);
        ref.beginFrame();
        for (int k = 80; k <= 210; ++k) {
            // Alternating signs yield an off-axis component with zero average.
            for (int j = 0; j < 48; ++j) microphones[j] = j % 2 ? -usb[k] : usb[k];
            output[k] = .18f * usb[k];
            ref.observe(k, microphones.data(), output[k]);
        }
        ref.apply(output);
    }
    QVERIFY(ref.selectedFraction(120) > .96f);
    QVERIFY(ref.coverage()[2] > .70f);
    QCOMPARE(ref.coverage()[0], 0.f);
    QCOMPARE(ref.coverage()[1], 0.f);
    ref.clearExternal();
    QCOMPARE(ref.coverage()[2], 0.f);
    QVERIFY(!ref.receiving());
    // Both modes disengage the reference. Manual keeps more of the original
    // steered signal when the operator has not selected any interference.
    QVERIFY(ref.selectedFraction(120, true) < .2f);
    QVERIFY(ref.selectedFraction(120) > .6f && ref.selectedFraction(120) < .8f);
}

void MediaTest::unrelatedReferenceDoesNotLockAtStartup()
{
    using C = LiveResidualReferences::Complex;
    LiveResidualReferences ref;
    ref.setEnhancedUsb(true);
    ref.configure({}, {55, 15}, {-40, 20}, 0, 0);
    std::array<C,48> channels;
    std::array<C,LiveResidualReferences::Bins> usb{}, out{};
    std::mt19937 rng(109);
    std::normal_distribution<float> random(0.f, .1f);
    // At startup there used to be just one valid pair at extreme lags.
    // Normalizing a single pair gives perfect but meaningless coherence.
    for (int frame = 0; frame < 72; ++frame) {
        for (int k = 21; k < 390; ++k) usb[k] = {random(rng), random(rng)};
        ref.externalFrame(usb, .1f);
        ref.beginFrame();
        for (int k = 21; k < 390; ++k) {
            const C noise{random(rng), random(rng)};
            for (int ch = 0; ch < 48; ++ch) channels[ch] = ch % 2 ? noise : -noise;
            out[k] = .2f * noise;
            ref.observe(k, channels.data(), out[k]);
        }
        ref.apply(out);
        QVERIFY(ref.selectedFraction(120, true) < .25f);
        QVERIFY(ref.coverage()[2] < .01f);
    }
}

void MediaTest::liveReferencesProtectAAndRecoverWithoutUsb_data()
{
    QTest::addColumn<bool>("clarity");
    QTest::newRow("original") << false;
    QTest::newRow("clarity") << true;
}

void MediaTest::liveReferencesProtectAAndRecoverWithoutUsb()
{
    QFETCH(bool, clarity);
    using C = std::complex<float>;
    constexpr int noiseBin = 126, speechBin = 175;
    LiveResidualReferences filter;
    filter.setEnhancedUsb(clarity);
    // Isolate USB target leakage. In clarity an enabled marker placed on A
    // is now an explicit suppression request, covered separately below.
    filter.configure({}, {}, {}, clarity ? 0 : 5, clarity ? 0 : 5);
    const auto geometry = createDefaultArrayGeometry();
    const auto u = directionFromAngles(48, 7);
    std::array<C,48> noisePhase{}, snapshot{};
    std::array<C,LiveResidualReferences::Bins> usb{}, output{};
    for (int i = 0; i < 48; ++i) {
        const auto &m = geometry[i];
        const double tau = (m.xMeters*u.x() + m.yMeters*u.y()) / BeamSoundSpeedMetresPerSecond;
        noisePhase[i] = std::polar(1.f, float(-2*std::numbers::pi*noiseBin*(48000.0/4096)*tau));
    }
    std::mt19937 rng(784);
    std::uniform_real_distribution<float> random(-1,1);
    for (int frame = 0; frame < 240; ++frame) {
        const C n{random(rng),random(rng)}, s{random(rng),random(rng)};
        usb[noiseBin] = n;
        usb[speechBin] = s*.1f; // leakage of on-axis speech into USB
        if (frame < 170) filter.externalFrame(usb, .06f);
        filter.beginFrame();
        for (int ch = 0; ch < 48; ++ch) snapshot[ch] = noisePhase[ch]*n;
        filter.observe(noiseBin, snapshot.data(), n*.2f);
        snapshot.fill(s);
        filter.observe(speechBin, snapshot.data(), s);
        output[noiseBin] = n*.2f;
        output[speechBin] = s;
        filter.apply(output);
        QVERIFY(std::abs(output[speechBin]-s) < 1.e-5f);
        if (frame == 160) {
            QVERIFY(filter.receiving());
            QVERIFY(filter.marginalDb() > 0);
            QVERIFY(std::abs(output[noiseBin]) < .65f*std::abs(n*.2f));
        }
        if (frame == 239) {
            QVERIFY(!filter.receiving());
            QVERIFY(std::abs(output[noiseBin]-n*.2f) < 1.e-4f);
        }
    }
}

void MediaTest::clarityLimitsCascadedSpectralTilt()
{
    using C = LiveResidualReferences::Complex;
    LiveResidualReferences filter;
    filter.setEnhancedUsb(true);
    filter.configure({}, {40, 5}, {-35, -7}, 0, 0);
    std::array<C, 48> input{};
    std::array<C, LiveResidualReferences::Bins> output{};
    // A plus a stronger, spatially distinct signal. Impose a 22 dB tilt
    // and a moving narrow notch downstream of a partially cleaned beam.
    for (int pass = 0; pass < 2; ++pass) {
        filter.reset();
        QCOMPARE(filter.deepRejection(), 0.f);
        for (int frame = 0; frame < 140; ++frame) {
            const C phase = std::polar(1.f, .3f * frame);
            for (int ch = 0; ch < 48; ++ch)
                input[ch] = phase * (ch % 2 ? 1.f : -.2f);
            filter.beginFrame();
            for (int k = 9; k < 300; ++k) {
                const C beam = .105f * phase;
                filter.observe(k, input.data(), beam);
                output[k] = beam * (k < 80 ? .21f : 2.7f);
            }
            const int notch = 150 + (frame % 2);
            output[notch] *= .12f;
            filter.apply(output);
            if (frame < 100) continue;
            const float lower = std::abs(output[40]);
            const float higher = std::abs(output[200]);
            QVERIFY(lower > 0.f && higher > 0.f);
            QVERIFY(higher < 5.f * lower);
            QVERIFY(std::abs(output[notch]) > .4f * std::abs(output[155]));
            QVERIFY(std::abs(std::arg(output[40] * std::conj(phase))) < 1.e-4f);
        }
    }
}

void MediaTest::claritySoftensSustainedEdgeWithoutRetuning()
{
    using C = LiveResidualReferences::Complex;
    LiveResidualReferences filter;
    filter.setEnhancedUsb(true);
    filter.configure({}, {40, 5}, {-35, -7}, 0, 0);
    std::array<C, 48> input{};
    std::array<C, LiveResidualReferences::Bins> output{};
    const C phase = std::polar(1.f, .63f);
    for (int ch = 0; ch < 48; ++ch)
        input[ch] = phase * (ch % 2 ? 1.f : -.2f);

    // Leave identical probes near 1.8 and 3.7 kHz in every scene. Change
    // only their surroundings, well outside the local timbre smoother.
    const auto run = [&](bool bright, int hops) {
        for (int frame = 0; frame < hops; ++frame) {
            filter.beginFrame();
            output.fill({});
            for (int k = 9; k < 600; ++k) {
                const bool resonance = std::abs(k - 158) <= 1;
                const C beam = (resonance ? .84f : .105f) * phase;
                filter.observe(k, input.data(), beam);
                const bool upper = bright && k >= 270 && k < 380 && std::abs(k - 315) > 14;
                output[k] = beam * (resonance ? .75f : (k < 146 || upper ? 1.f : .015f));
            }
            output[315] = .04f * phase;
            filter.apply(output);
        }
        return output;
    };
    const auto balanced = run(false, 130);
    const auto sharp = run(true, 130);
    for (int k : {158, 315}) {
        QVERIFY(std::abs(sharp[k]) > .1f * std::abs(balanced[k]));
        QVERIFY(std::abs(sharp[k]) < .80f * std::abs(balanced[k]));
        QVERIFY(std::abs(std::arg(sharp[k] * std::conj(phase))) < 1.e-4f);
    }
    const auto released = run(false, 240);
    QVERIFY(std::abs(released[315] - balanced[315]) < .02f * std::abs(balanced[315]));
    filter.reset();
    const auto first = run(false, 1);
    run(true, 130);
    filter.reset();
    const auto restarted = run(false, 1);
    QCOMPARE(restarted[315], first[315]);
}

void MediaTest::clarityTunesTrebleAndVowelsIndependently()
{
    using C = LiveResidualReferences::Complex;
    LiveResidualReferences filter;
    filter.setEnhancedUsb(true);
    filter.configure({}, {40, 5}, {-35, -7}, 0, 0);
    const C phase = std::polar(1.f, .63f);
    const auto process = [&](LiveResidualReferences &state, int frame) {
        // The alternating side component is independent of the coherent voice.
        std::array<C, 48> input{};
        for (int ch = 0; ch < 48; ++ch)
            input[ch] = phase * ((ch + frame) % 2 ? 1.f : -.2f);
        state.beginFrame();
        std::array<C, LiveResidualReferences::Bins> output{};
        for (int k = 9; k < 600; ++k) {
            const C beam = .105f * phase;
            state.observe(k, input.data(), beam);
            output[k] = (k < 146 || (k >= 270 && k < 380)) ? beam : .015f * beam;
        }
        state.apply(output);
        return output;
    };
    for (int frame = 0; frame < 130; ++frame)
        process(filter, frame);

    // Start all comparisons at exactly the same hop with identical history.
    const auto adjusted = [&](int treble, int vowels) {
        auto copy = filter;
        copy.setVoiceBalance(treble, vowels);
        return process(copy, 130);
    };
    const auto both = adjusted(100, 100);
    const auto bypass = adjusted(0, 0);
    const auto trebleOnly = adjusted(100, 0);
    const auto vowelsOnly = adjusted(0, 100);
    const auto half = adjusted(50, 50);
    const auto defaults = process(filter, 130);
    QCOMPARE(trebleOnly[60], bypass[60]);
    QCOMPARE(vowelsOnly[315], bypass[315]);
    QCOMPARE(vowelsOnly[60], both[60]);
    QCOMPARE(trebleOnly[315], both[315]);
    QVERIFY(std::abs(both[60]) > 1.05f * std::abs(bypass[60]));
    QVERIFY(std::abs(both[315]) < .85f * std::abs(bypass[315]));
    for (int k : {60, 315}) {
        QCOMPARE(defaults[k], both[k]);
        QVERIFY(std::abs(std::arg(half[k] * std::conj(phase))) < 1.e-4f);
        const float midpoint = std::abs(both[k]) * std::abs(bypass[k]);
        QVERIFY(std::abs(std::norm(half[k]) - midpoint) < 1.e-5f * midpoint);
    }
}

void MediaTest::clarityKeepsNarrowTargetBesideBroadbandReference()
{
    using C = LiveResidualReferences::Complex;
    LiveResidualReferences filter;
    filter.setEnhancedUsb(true);
    filter.configure({}, {52, 15}, {-45, 31}, 0, 0);
    std::array<C, 48> x;
    std::array<C, LiveResidualReferences::Bins> ref{}, out{};
    std::mt19937 engine(15217);
    std::normal_distribution<float> noise(0, .09f);
    constexpr int center = 155;
    float targetEnergy = 0.f, recovered = 0.f, leakage = 0.f, nuisance = 0.f;
    for (int hop = 0; hop < 180; ++hop) {
        for (int k = 75; k < 252; ++k)
            ref[k] = {noise(engine), noise(engine)};
        filter.externalFrame(ref, .1f);
        filter.beginFrame();
        const bool syllable = hop >= 100 && hop % 12 < 4;
        const C voice = std::polar(.065f, .37f * hop);
        for (int k = 75; k < 252; ++k) {
            for (int ch = 0; ch < 48; ++ch)
                x[ch] = ch % 2 ? ref[k] : -ref[k];
            out[k] = .15f * ref[k];
            // A short voiced component occupies one bin while its neighbours
            // continue to report a strong interferer on the independent mic.
            if (k == center && syllable) {
                x.fill(voice);
                out[k] = voice;
            }
            filter.observe(k, x.data(), out[k]);
        }
        filter.apply(out);
        if (hop >= 100 && syllable) {
            targetEnergy += std::norm(voice);
            recovered += std::norm(out[center]);
            leakage += std::norm(out[center + 4]);
            nuisance += std::norm(.15f * ref[center + 4]);
        }
    }
    QVERIFY(targetEnergy > 0.f && nuisance > 0.f);
    QVERIFY2(recovered > .65f * targetEnergy, qPrintable(QString::number(recovered / targetEnergy)));
    QVERIFY(leakage < .15f * nuisance);
}

void MediaTest::clarityDistinguishesRumbleFromVoicedBass()
{
    using C = LiveResidualReferences::Complex;
    const auto measure = [](bool voiced) {
        LiveResidualReferences filter;
        filter.setEnhancedUsb(true);
        filter.configure({}, {}, {}, 0., 0.);
        std::array<C, 48> x{};
        std::array<C, LiveResidualReferences::Bins> out{};
        for (int hop = 0; hop < 105; ++hop) {
            filter.beginFrame();
            out.fill({});
            for (int k = 9; k < 210; ++k) {
                // Both have the same fundamental. Only the voiced input has
                // a harmonic series and mid-band support at A.
                if (k == 10 || (voiced && k % 10 == 0)) {
                    out[k] = std::polar(1.f / (k/10), .2f * hop);
                    x.fill(out[k]);
                } else {
                    for (int ch = 0; ch < 48; ++ch)
                        x[ch] = C(ch % 2 ? .04f : -.04f, 0.f);
                    out[k] = C(.004f, 0.f);
                }
                filter.observe(k, x.data(), out[k]);
            }
            filter.apply(out);
        }
        return std::abs(out[10]);
    };
    const float rumble = measure(false);
    const float voice = measure(true);
    QVERIFY(rumble < .5f);
    QVERIFY2(voice > .75f, qPrintable(QString::number(voice)));
    QVERIFY(voice > rumble * 1.6f);
}


void MediaTest::clarityManualMarkerOverridesOnlyItsSelectedDirection()
{
    using C = std::complex<float>;
    LiveResidualReferences filter;
    filter.setEnhancedUsb(true);
    std::array<C,48> input;
    std::array<C,LiveResidualReferences::Bins> output;
    const C signal(.2f, -.15f);
    input.fill(signal);
    const auto measure = [&](double b1, double b2) {
        filter.configure({}, {.4, -.2}, {-.6, .3}, b1, b2);
        for (int hop = 0; hop < 45; ++hop) {
            filter.beginFrame();
            output.fill({});
            for (int bin = 60; bin < 300; ++bin) {
                output[bin] = signal;
                filter.observe(bin, input.data(), signal);
            }
            filter.apply(output);
        }
        return std::abs(output[153]);
    };
    // Let the clarity mode's syllable recovery settle before comparing levels.
    measure(0, 0);
    const float normal = measure(0, 0);
    QVERIFY(std::abs(normal - std::abs(signal)) < .001f);
    const float first = measure(10, 0);
    QVERIFY(first < .15f * normal);
    QVERIFY(filter.coverage()[0] > .8f && filter.coverage()[1] < .01f);
    const float second = measure(0, 10);
    QVERIFY(std::abs(first - second) < .001f);
    QVERIFY(filter.coverage()[1] > .8f && filter.coverage()[0] < .01f);
    const float both = measure(10, 10);
    QVERIFY(std::abs(first - both) < .001f);
    QVERIFY(std::abs(normal - measure(0, 0)) < .001f);
    QCOMPARE(LiveResidualReferences::overlap({179, 10}, {-179, 10}), 1.f);
    QCOMPARE(LiveResidualReferences::overlap({0, 10}, {0, 20}), 0.f);
}

void MediaTest::liveBackgroundProtectsHarmonicsAndLeavesUpperBandUnchanged()
{
    using Spectrum = std::array<std::complex<float>, 400>;
    auto run = [](Spectrum input, float presence = 0) {
        LiveBackgroundSuppressor filter;
        Spectrum output;
        for (int hop = 0; hop < 120; ++hop) {
            output = input;
            filter.process(output, presence);
            if (hop < 23 && output != input) return Spectrum{};
        }
        filter.reset();
        auto restart = input;
        filter.process(restart);
        return restart == input ? output : Spectrum{};
    };
    Spectrum flat;
    flat.fill({1, 0});
    auto noise = run(flat);
    QVERIFY(std::abs(noise[30]) < 0.5f);
    QCOMPARE(noise[65], flat[65]);
    QCOMPARE(noise[150], flat[150]);
    auto onAxis = run(flat, 1);
    QVERIFY(std::abs(onAxis[30]) > std::abs(noise[30]) + 0.22f);
    Spectrum voiced{};
    for (int k = 1; k <= 10; ++k) voiced[14 * k] = {0, 1.0f / k};
    auto protectedVoice = run(voiced);
    for (int k = 1; k <= 6; ++k)
        QVERIFY(std::abs(protectedVoice[14 * k]) > 0.85f * std::abs(voiced[14 * k]));
}

void MediaTest::switchingLiveSpeechModesPreservesPendingSamples()
{
    SpatialSpeechFilter filter;
    filter.setProfile(SpatialSpeechProfile::live());
    const QByteArray audio(200 * AudioFrameDecoder::BytesPerSamplePoint, 0);
    qsizetype emitted = 0;
    for (int packet = 0; packet < 80; ++packet) {
        if (packet == 27 || packet == 53 || packet == 67)
            filter.setProfile(SpatialSpeechProfile::live(packet != 67, packet == 53));
        if (packet == 31 || packet == 57) {
            filter.setProfile(SpatialSpeechProfile::live(true, true, true));
            filter.setDirection(8, -24);
            filter.setReferences({8, -24}, {-36, -26}, {8, -24}, 5., 5.);
        }
        if (packet == 40) filter.setReferences({8, -24}, {8, -24}, {36, 10}, 5., 5.);
        if (packet == 43) filter.clearExternalReference();
        const auto out = filter.process(audio);
        for (float sample : out) QCOMPARE(sample, 0.f);
        emitted += out.size();
    }
    emitted += filter.flush().size();
    QCOMPARE(emitted, qsizetype(80 * 200));
}

void MediaTest::speechPostfilterPreservesPhaseAndProtectsTargetDirection_data()
{
    QTest::addColumn<bool>("clarity");
    QTest::newRow("original") << false;
    QTest::newRow("clarity") << true;
}

void MediaTest::speechPostfilterPreservesPhaseAndProtectsTargetDirection()
{
    QFETCH(bool, clarity);
    LiveSpeechPostfilter filter;
    filter.setEnhanced(clarity);
    auto render = [&](bool onAxis) {
        std::array<std::complex<float>, 701> spectrum{};
        for (int hop = 0; hop < 150; ++hop) {
            spectrum.fill({0, 1});
            for (int b = 0; b < 701; ++b)
                filter.observe(b, onAxis ? 1.f : .003f, onAxis ? .01f : 15.f, onAxis ? 1.f : 100.f);
            filter.apply(spectrum);
        }
        return spectrum;
    };
    const auto off = render(false);
    filter.reset();
    const auto on = render(true);
    QVERIFY(std::abs(on[100]) > std::abs(off[100]) + .12f);
    QVERIFY(std::abs(off[100]) >= (clarity ? .29f : .59f));
    QVERIFY(std::abs(off[500]) < .5f);
    for (auto value : on) {
        QVERIFY(std::isfinite(value.imag()) && value.imag() > 0);
        QCOMPARE(value.real(), 0.f);
    }
    filter.reset();
    const auto repeated = render(false);
    QCOMPARE(repeated[100], off[100]);
}

void MediaTest::spatialSpeechPreservesRawAmplitudeAndLastHop()
{
    QTemporaryDir folder;
    QVERIFY(folder.isValid());
    const QString path = folder.filePath(QStringLiteral("identity.mspf"));
    constexpr int fftSize = 512;
    constexpr int channelCount = AudioFrameDecoder::ChannelCount;
    constexpr int samplesPerFrame = AudioFrameDecoder::SamplesPerFrame;
    QByteArray profile("MSPF0001");
    for (quint32 value : {48000, channelCount, fftSize, fftSize / 4, 1, 0}) {
        char bytes[4];
        qToLittleEndian(value, bytes);
        profile.append(bytes, 4);
    }
    const qsizetype weightsOffset = profile.size();
    profile.append(QByteArray((fftSize / 2 + 1) * channelCount * 8, char(0)));
    constexpr int chosenChannel = 35;
    for (int bin = 0; bin <= fftSize / 2; ++bin) {
        qToLittleEndian(std::bit_cast<quint32>(1.0f),
                        profile.data() + weightsOffset + (bin * channelCount + chosenChannel) * 8);
    }
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(profile), profile.size());
    file.close();

    NoiseReductionWorker worker;
    QSignalSpy status(&worker, &NoiseReductionWorker::spatialSpeechProfileStatusChanged);
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.monitorEnabled = false;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.spatialSpeechProfilePath = path;
    settings.bandPass.enabled = true;
    settings.bandPass.lowCutoffHz = 1700;
    worker.configure(settings, 48000);
    QCOMPARE(status.size(), 1);
    QVERIFY(status.first().at(1).toBool());
    worker.setRecordingStages({NoiseReductionDataFlowStage::Suppression,
                               NoiseReductionDataFlowStage::BandPass});
    worker.setActive(true);

    QVector<float> actual;
    connect(&worker, &NoiseReductionWorker::recordingFrameReady, this,
        [&](const NoiseReductionRecordingFrame &frame) {
            QCOMPARE(frame.stages.at(1).samples, frame.stages.at(0).samples);
            actual += frame.stages.at(0).samples;
        });
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    QVector<float> expected;
    for (int frame = 0; frame < 7; ++frame) {
        for (int sample = 0; sample < samplesPerFrame; ++sample) {
            const int index = frame * samplesPerFrame + sample;
            const auto value = static_cast<qint32>(1025 * std::sin(2 * std::numbers::pi * index / 96));
            putSample(payload, sample, chosenChannel, value);
            putSample(payload, sample, chosenChannel - 1, 0x765432);
            expected.append(static_cast<float>(value) / 8388608.0f);
        }
        worker.processRawFrame(payload, 2, frame * samplesPerFrame * 1000000LL / 48000);
    }
    QVERIFY(actual.size() < expected.size());
    worker.finishMonitorStream();
    QCOMPARE(actual.size(), expected.size());
    for (qsizetype sample = 0; sample < actual.size(); ++sample) {
        // Two real inputs share one float FFT. Allow round-off from the
        // more than 70 dB louder adjacent channel in that FFT.
        QVERIFY(std::abs(actual.at(sample) - expected.at(sample)) < 3e-7f);
    }
    worker.setActive(false);
    settings.spatialSpeechProfilePath = folder.filePath(QStringLiteral("missing.mspf"));
    worker.configure(settings, 48000);
    QCOMPARE(status.size(), 2);
    QVERIFY(!status.last().at(1).toBool());
    QVERIFY(!status.last().at(2).toString().isEmpty());
}

void MediaTest::noiseReductionWorkerCapturesRequestedBypassedStages()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.monitorEnabled = false;
    settings.algorithm = NoiseReductionAlgorithm::FixedParameterWiener;
    settings.singleSuppressionCoefficient = 0.0;
    settings.bandPass.enabled = false;
    settings.logMmse.enabled = false;
    settings.automaticGainControl.enabled = false;
    worker.configure(settings, 32000);
    worker.setRecordingStages({
        NoiseReductionDataFlowStage::Suppression,
        NoiseReductionDataFlowStage::BandPass,
        NoiseReductionDataFlowStage::LogMmse,
        NoiseReductionDataFlowStage::AutomaticGainControl,
    });
    worker.setActive(true);

    QSignalSpy recordings(
        &worker, &NoiseReductionWorker::recordingFrameReady);
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    for (int sample = 0; sample < AudioFrameDecoder::SamplesPerFrame;
         ++sample) {
        putSample(payload, sample, 1, (1000 + sample * 3) << 8);
        putSample(payload, sample, 2, (300 - sample) << 8);
        putSample(payload, sample, 3, (-200 + sample) * 256);
    }

    NoiseReductionFrameDecoder decoder;
    const NoiseReductionInputFrame decoded = decoder.decode(payload);
    QVERIFY(decoded.valid);
    WienerNoiseReducer expectedReducer;
    expectedReducer.setSuppressionCoefficients(0.0, 5.0, 5.0);
    QVector<float> expectedSuppression;
    for (int frame = 0; frame < 8; ++frame) {
        expectedSuppression += expectedReducer.process(
            decoded.channels.at(1),
            decoded.channels.at(2),
            decoded.channels.at(3));
    }

    const QVector<quint32> timestampMicros {
        999000, 1005251, 1011501, 2000000,
        2006251, 2012501, 2018751, 2025001,
    };
    for (int frame = 0; frame < 6; ++frame) {
        worker.processRawFrame(payload, 7, timestampMicros.at(frame));
    }
    QCOMPARE(recordings.count(), 2);
    for (int frame = 6; frame < 8; ++frame) {
        worker.processRawFrame(payload, 7, timestampMicros.at(frame));
    }
    QCOMPARE(recordings.count(), 5);

    struct TimestampExpectation {
        quint32 seconds;
        quint32 micros;
    };
    const QVector<TimestampExpectation> expectedTimestamps {
        {7, 999000},
        {8, 5250},
        {8, 11500},
        {9, 0},
        {9, 6250},
    };
    const QVector<NoiseReductionDataFlowStage> expectedStages {
        NoiseReductionDataFlowStage::Suppression,
        NoiseReductionDataFlowStage::BandPass,
        NoiseReductionDataFlowStage::LogMmse,
        NoiseReductionDataFlowStage::AutomaticGainControl,
    };
    QVector<float> recordedSuppression;
    for (int frameIndex = 0; frameIndex < recordings.size();
         ++frameIndex) {
        const NoiseReductionRecordingFrame recording =
            qvariant_cast<NoiseReductionRecordingFrame>(
                recordings.at(frameIndex).at(0));
        QCOMPARE(recording.sampleRate, 32000);
        QCOMPARE(recording.timestampSeconds,
                 expectedTimestamps.at(frameIndex).seconds);
        QCOMPARE(recording.timestampMicros,
                 expectedTimestamps.at(frameIndex).micros);
        QCOMPARE(recording.stages.size(), 4);
        for (int stageIndex = 0;
             stageIndex < expectedStages.size(); ++stageIndex) {
            QCOMPARE(recording.stages.at(stageIndex).stage,
                     expectedStages.at(stageIndex));
            QCOMPARE(recording.stages.at(stageIndex).samples.size(),
                     AudioFrameDecoder::SamplesPerFrame);
            QCOMPARE(recording.stages.at(stageIndex).samples,
                     recording.stages.first().samples);
        }
        recordedSuppression += recording.stages.first().samples;
    }
    QCOMPARE(recordedSuppression,
             expectedSuppression.first(recordedSuppression.size()));

    worker.setRecordingStages({});
    QCOMPARE(recordings.count(), 5);
}

void MediaTest::noiseReductionWorkerCapturesConfiguredPostProcessingOrder()
{
    auto capture = [](const QVector<NoiseReductionDataFlowStage> &stages) {
        NoiseReductionWorker worker;
        NoiseReductionSettings settings;
        settings.enabled = true;
        settings.monitorEnabled = false;
        settings.algorithm = NoiseReductionAlgorithm::FixedParameterWiener;
        settings.singleSuppressionCoefficient = 0.0;
        settings.bandPass.enabled = true;
        settings.bandPass.preset = BandPassPreset::Voice;
        settings.bandPass.lowCutoffHz = 100.0;
        settings.bandPass.highCutoffHz = 8000.0;
        settings.logMmse.enabled = false;
        settings.automaticGainControl.enabled = true;
        settings.postProcessingOrder = {
            NoisePostProcessingNode::AutomaticGainControl,
            NoisePostProcessingNode::BandPass,
            NoisePostProcessingNode::LogMmse,
        };
        worker.configure(settings, 48000);
        worker.setRecordingStages(stages);
        worker.setActive(true);

        QSignalSpy recordings(
            &worker, &NoiseReductionWorker::recordingFrameReady);
        QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
        for (int sample = 0; sample < AudioFrameDecoder::SamplesPerFrame;
             ++sample) {
            putSample(payload, sample, 1, 4096 << 8);
            putSample(payload, sample, 2, 1024 << 8);
            putSample(payload, sample, 3, -512 * 256);
        }
        for (int frame = 0; frame < 6; ++frame) {
            worker.processRawFrame(payload, 31, frame * 4167);
        }
        if (recordings.isEmpty()) {
            return NoiseReductionRecordingFrame {};
        }
        return qvariant_cast<NoiseReductionRecordingFrame>(
            recordings.first().at(0));
    };

    const NoiseReductionRecordingFrame suppression = capture({
        NoiseReductionDataFlowStage::Suppression,
    });
    const NoiseReductionRecordingFrame processed = capture({
        NoiseReductionDataFlowStage::AutomaticGainControl,
        NoiseReductionDataFlowStage::BandPass,
        NoiseReductionDataFlowStage::AutomaticGainControl,
        static_cast<NoiseReductionDataFlowStage>(99),
    });

    QCOMPARE(suppression.stages.size(), 1);
    QCOMPARE(processed.stages.size(), 2);
    QCOMPARE(processed.stages.at(0).stage,
             NoiseReductionDataFlowStage::AutomaticGainControl);
    QCOMPARE(processed.stages.at(1).stage,
             NoiseReductionDataFlowStage::BandPass);
    QCOMPARE(processed.stages.at(0).samples.size(),
             AudioFrameDecoder::SamplesPerFrame);
    QCOMPARE(processed.stages.at(1).samples.size(),
             AudioFrameDecoder::SamplesPerFrame);
    QVERIFY(processed.stages.at(0).samples
            != suppression.stages.first().samples);
    QVERIFY(processed.stages.at(1).samples
            != processed.stages.at(0).samples);
}

void MediaTest::noiseReductionWorkerStopsCapturingWhenStagesAreCleared()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.monitorEnabled = false;
    settings.algorithm = NoiseReductionAlgorithm::FixedParameterWiener;
    settings.singleSuppressionCoefficient = 0.0;
    worker.configure(settings, 48000);
    worker.setRecordingStages({
        NoiseReductionDataFlowStage::Suppression,
        NoiseReductionDataFlowStage::BandPass,
    });
    worker.setRecordingStages({});
    worker.setActive(true);

    QSignalSpy recordings(
        &worker, &NoiseReductionWorker::recordingFrameReady);
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    for (int sample = 0; sample < AudioFrameDecoder::SamplesPerFrame;
         ++sample) {
        putSample(payload, sample, 1, 2048 << 8);
    }
    for (int frame = 0; frame < 6; ++frame) {
        worker.processRawFrame(payload, 45, frame * 4167);
    }

    QCOMPARE(recordings.count(), 0);
}

void MediaTest::mapsNoiseReductionStagesToStableRecordingTracks()
{
    struct StageExpectation {
        NoiseReductionDataFlowStage stage;
        QString key;
        QString name;
    };
    const QVector<StageExpectation> expectations {
        {NoiseReductionDataFlowStage::Suppression,
         QStringLiteral("suppression"), QStringLiteral("降噪抑制")},
        {NoiseReductionDataFlowStage::BandPass,
         QStringLiteral("bandpass"), QStringLiteral("带通滤波")},
        {NoiseReductionDataFlowStage::LogMmse,
         QStringLiteral("logmmse"), QStringLiteral("LogMMSE")},
        {NoiseReductionDataFlowStage::AutomaticGainControl,
         QStringLiteral("agc"), QStringLiteral("自动增益控制")},
    };

    for (const StageExpectation &expectation : expectations) {
        QCOMPARE(noiseReductionDataFlowStageKey(expectation.stage),
                 expectation.key);
        QCOMPARE(noiseReductionDataFlowStageName(expectation.stage),
                 expectation.name);
    }

    const RecordingSettings settings;
    QCOMPARE(settings.inputSource, RecordingInputSource::Array);
    QCOMPARE(settings.fileLayout, RecordingFileLayout::SingleMultichannel);
}

void MediaTest::noiseReductionWorkerKeepsFpgaLogicalChannelMapping()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.inputMode = NoiseReductionInputMode::FpgaBeamformedChannels;
    settings.monitorEnabled = false;
    settings.algorithm = NoiseReductionAlgorithm::FixedParameterWiener;
    settings.singleSuppressionCoefficient = 0.0;
    settings.firstPlotSource = NoiseSignalSource::EnhancedA;
    settings.secondPlotSource = NoiseSignalSource::SuppressionB1;
    settings.enhancedA = {41.0, -17.0};
    settings.suppressionB1 = {-52.0, 33.0};
    settings.suppressionB2 = {68.0, -29.0};
    worker.configure(settings, 48000);
    worker.setActive(true);

    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    fillChannelSamples(payload, 0, 1000 << 8);
    fillChannelSamples(payload, 1, 2000 << 8);
    fillChannelSamples(payload, 2, -3000 * 256);
    fillChannelSamples(payload, 3, 4000 << 8);
    for (int channel = 4; channel < AudioFrameDecoder::ChannelCount;
         ++channel) {
        fillChannelSamples(payload, channel, (10000 + channel * 100) << 8);
    }

    for (int frame = 0; frame < 7; ++frame) {
        worker.processRawFrame(payload, 1, frame * 50000);
    }
    QVERIFY(!plots.isEmpty());
    const NoiseReductionPlotFrame firstPlot =
        qvariant_cast<NoiseReductionPlotFrame>(plots.last().at(0));
    QCOMPARE(firstPlot.first.source, NoiseSignalSource::EnhancedA);
    QCOMPARE(firstPlot.second.source, NoiseSignalSource::SuppressionB1);
    for (float sample : firstPlot.first.waveform) {
        QCOMPARE(sample, 2000.0f / 32768.0f);
    }
    for (float sample : firstPlot.second.waveform) {
        QCOMPARE(sample, -3000.0f / 32768.0f);
    }

    settings.firstPlotSource = NoiseSignalSource::SuppressionB2;
    settings.secondPlotSource = NoiseSignalSource::FirstElement;
    worker.configure(settings, 48000);
    plots.clear();
    worker.processRawFrame(payload, 1, 350000);
    QCOMPARE(plots.count(), 1);
    const NoiseReductionPlotFrame secondPlot =
        qvariant_cast<NoiseReductionPlotFrame>(plots.last().at(0));
    for (float sample : secondPlot.first.waveform) {
        QCOMPARE(sample, 4000.0f / 32768.0f);
    }
    for (float sample : secondPlot.second.waveform) {
        QCOMPARE(sample, 1000.0f / 32768.0f);
    }
}

void MediaTest::recordedB3IsIsolatedFromLiveCaptureAndClearsOnGap()
{
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.monitorEnabled = false;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.spatialSpeechProfilePath = SpatialSpeechProfile::clarityKey();
    settings.externalReferenceEnabled = true;
    NoiseReductionWorker worker;
    QSignalSpy capture(&worker, &NoiseReductionWorker::externalReferenceCaptureRequested);
    QSignalSpy meter(&worker, &NoiseReductionWorker::b3MeasurementChanged);
    worker.setFilePlayback(true);
    worker.configure(settings, 48000);
    worker.setActive(true);
    const QByteArray payload = constantArrayPayload(.01f);
    QAudioFormat format;
    format.setSampleRate(48000);
    format.setSampleFormat(QAudioFormat::Int16);
    format.setChannelCount(1);
    QByteArray pcm(400, 0);
    for (int i = 0; i < 200; ++i) qToLittleEndian<qint16>(4096, pcm.data() + 2*i);
    for (int i = 0; i < 80; ++i) {
        worker.appendExternalReferencePcm(pcm, format);
        worker.processSessionFrame(payload, 1, i * 4167, {});
    }
    QVERIFY(!meter.isEmpty());
    for (const auto &event : meter) QVERIFY(!event.at(0).toBool());
    for (int i = 80; i < 160; ++i) worker.processSessionFrame(payload, 1, i * 4167, pcm);
    QVERIFY(meter.last().at(0).toBool());
    QVERIFY(std::abs(meter.last().at(1).toFloat() + 18.06f) < .1f);
    worker.processSessionFrame(payload, 1, 700000, {});
    QVERIFY(!meter.last().at(0).toBool());
    worker.setMonitorPaused(true);
    worker.setMonitorPaused(false);
    settings.externalReferenceEnabled = false;
    worker.configure(settings, 48000);
    settings.externalReferenceEnabled = true;
    worker.configure(settings, 48000);
    for (const auto &event : capture) QVERIFY(!event.at(0).toBool());
    worker.setFilePlayback(false);
    QVERIFY(capture.last().at(0).toBool());
}

void MediaTest::b3ArchiveTapRequiresConsentAndIgnoresListeningGain()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.monitorEnabled = false;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.spatialSpeechProfilePath = SpatialSpeechProfile::clarityKey();
    settings.externalReferenceEnabled = true;
    settings.externalReferenceGainDb = -20;
    worker.configure(settings, 48000);
    worker.setActive(true);
    QSignalSpy blocks(&worker, &NoiseReductionWorker::referenceBlockReady);
    QAudioFormat format;
    format.setSampleRate(48000);
    format.setSampleFormat(QAudioFormat::Int16);
    format.setChannelCount(1);
    QByteArray pcm(400, 0);
    for (int i = 0; i < 200; ++i) qToLittleEndian<qint16>(i * 97 - 8000, pcm.data() + 2*i);
    worker.appendExternalReferencePcm(pcm, format);
    QVERIFY(blocks.isEmpty());
    worker.setReferenceRecording(19);
    worker.appendExternalReferencePcm(pcm, format);
    QCOMPARE(blocks.size(), 1);
    QCOMPARE(blocks.last().at(0).toULongLong(), 19u);
    QCOMPARE(blocks.last().at(1).toByteArray(), pcm);
    worker.setReferenceRecording(0);
    worker.appendExternalReferencePcm(pcm, format);
    QCOMPARE(blocks.size(), 1);
}

void MediaTest::externalReferenceSelectsTheFirstMatchingInput()
{
    const QStringList devices{"USB", "Mic", "Mic"};
    QCOMPARE(externalReferenceDeviceIndex({}, "Mic"), -1);
    QCOMPARE(externalReferenceDeviceIndex(devices, {}), 0);
    QCOMPARE(externalReferenceDeviceIndex(devices, "disconnected"), 0);
    QCOMPARE(externalReferenceDeviceIndex(devices, "Mic"), 1);
    QCOMPARE(externalReferenceDeviceIndex({"Mic", "USB"}, "USB"), 1);
}

void MediaTest::externalReferenceConvertsPartialStereoPacketsAndClearsStaleAudio()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.monitorEnabled = false;
    settings.externalReferenceEnabled = true;
    settings.externalReferenceDeviceName = "USB";
    settings.firstPlotSource = settings.secondPlotSource = NoiseSignalSource::SuppressionB2;
    QSignalSpy capture(&worker, &NoiseReductionWorker::externalReferenceCaptureRequested);
    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    worker.configure(settings, 48000);
    QVERIFY(!capture.last().at(0).toBool());
    // A loaded, stopped recording can present a frame before the user starts playback.
    worker.setMonitorPaused(true);
    worker.setActive(true);
    QVERIFY(!capture.last().at(0).toBool());
    worker.setMonitorPaused(false);
    QVERIFY(capture.last().at(0).toBool());
    QCOMPARE(capture.last().at(1).toString(), settings.externalReferenceDeviceName);
    capture.clear();

    QAudioFormat stereo;
    stereo.setSampleRate(44100);
    stereo.setChannelCount(2);
    stereo.setSampleFormat(QAudioFormat::Float);
    QVector<float> source;
    for (int frame = 0; frame < 184; ++frame) {
        const float value = frame * 50.0f / 44100.0f;
        source.append(value + 0.1f);
        source.append(value - 0.1f);
    }
    const QByteArray pcm(reinterpret_cast<const char *>(source.constData()), source.size() * sizeof(float));
    for (qsizetype i = 0; i < pcm.size(); i += 37) {
        worker.appendExternalReferencePcm(pcm.mid(i, 37), stereo);
    }
    worker.setExternalReferenceGainDb(20.0 * std::log10(2.0));
    QVERIFY(capture.isEmpty());
    const auto array = constantArrayPayload(0.25f);
    worker.processRawFrame(array, 1, 0);
    QCOMPARE(plots.size(), 1);
    const auto signal = plots.last().at(0).value<NoiseReductionPlotFrame>().first.waveform;
    QCOMPARE(signal.size(), AudioFrameDecoder::SamplesPerFrame);
    for (int sample = 0; sample < signal.size(); ++sample) {
        QVERIFY(std::abs(signal[sample] - sample * 100.0f / 48000) < 1.0e-6f);
    }

    // Only the latest 50 ms of the microphone survive a backlog of array frames.
    QAudioFormat mono = stereo;
    mono.setSampleRate(48000);
    mono.setChannelCount(1);
    QVector<float> overflow(2600, 1.0f);
    std::fill_n(overflow.begin(), 200, -1.0f);
    worker.appendExternalReferencePcm(
        QByteArray(reinterpret_cast<const char *>(overflow.constData()), overflow.size() * sizeof(float)), mono);
    worker.processRawFrame(array, 1, 50000);
    QCOMPARE(plots.last().at(0).value<NoiseReductionPlotFrame>().first.waveform.last(200),
             QVector<float>(200, 1.0f));
    worker.setMonitorPaused(true);
    QVERIFY(!capture.last().at(0).toBool());
    worker.setMonitorPaused(false);
    QVERIFY(capture.last().at(0).toBool());
    worker.processRawFrame(array, 1, 100000);
    QCOMPARE(plots.last().at(0).value<NoiseReductionPlotFrame>().first.waveform.last(200),
             QVector<float>(200, 0.0f));
    worker.finishMonitorStream();
    QVERIFY(!capture.last().at(0).toBool());
    settings.externalReferenceDeviceName = "other";
    worker.configure(settings, 48000);
    QVERIFY(!capture.last().at(0).toBool());
    settings.externalReferenceEnabled = false;
    worker.configure(settings, 48000);
    worker.processRawFrame(array, 2, 0);
    QCOMPARE(plots.last().at(0).value<NoiseReductionPlotFrame>().first.waveform,
             QVector<float>(200, 0.25f));
}

void MediaTest::externalReferenceReplacesOnlyB2InTheProcessingChain()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.monitorEnabled = false;
    settings.mode = NoiseReductionMode::TwoPoint;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.externalReferenceEnabled = true;
    settings.firstPlotSource = NoiseSignalSource::SuppressionB2;
    settings.secondPlotSource = NoiseSignalSource::Denoised;
    worker.configure(settings, 48000);
    worker.setActive(true);
    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    QAudioFormat mono;
    mono.setSampleRate(48000);
    mono.setChannelCount(1);
    mono.setSampleFormat(QAudioFormat::Int16);
    const qint16 value = 16000;
    const float reference = mono.normalizedSampleValue(&value);
    const QVector<qint16> microphone(200, value);
    const QByteArray pcm(reinterpret_cast<const char *>(microphone.constData()), microphone.size() * sizeof(value));
    FractionalDelayBeamformer beamformer;
    beamformer.configure(48000, settings.enhancedA, settings.suppressionB1, settings.suppressionB2);
    WienerNoiseReducer reducer;
    reducer.setMode(settings.mode);
    reducer.setSuppressionCoefficients(settings.singleSuppressionCoefficient,
                                       settings.dualB1SuppressionCoefficient, settings.dualB2SuppressionCoefficient);
    QVector<float> expectedA, expectedB1, expectedOutput;
    for (int frame = 0; frame < 10; ++frame) {
        const auto array = planeWavePayload(frame * 200, 3.0, -8.0, 1200.0);
        const auto native = beamformer.process(array);
        expectedA += native.enhancedA;
        expectedB1 += native.suppressionB1;
        expectedOutput += reducer.process(native.enhancedA, native.suppressionB1, QVector<float>(200, reference));
        worker.appendExternalReferencePcm(pcm, mono);
        worker.processRawFrame(array, 1, frame * 50000);
    }
    QVERIFY(!plots.isEmpty());
    const auto actual = plots.last().at(0).value<NoiseReductionPlotFrame>();
    QCOMPARE(actual.first.waveform, QVector<float>(actual.first.waveform.size(), reference));
    QVERIFY(actual.second.waveform.size() >= WienerNoiseReducer::HopSize);
    QCOMPARE(actual.second.waveform, expectedOutput.first(actual.second.waveform.size()));
    settings.firstPlotSource = NoiseSignalSource::EnhancedA;
    settings.secondPlotSource = NoiseSignalSource::SuppressionB1;
    settings.monitorSource = NoiseSignalSource::EnhancedA;
    worker.configure(settings, 48000);
    const auto arraySources = plots.last().at(0).value<NoiseReductionPlotFrame>();
    QCOMPARE(arraySources.first.source, NoiseSignalSource::EnhancedA);
    QCOMPARE(arraySources.second.source, NoiseSignalSource::SuppressionB1);
    QCOMPARE(arraySources.first.waveform, expectedA);
    QCOMPARE(arraySources.second.waveform, expectedB1);
}

void MediaTest::noiseReductionWorkerUsesSoftwareBeamformingDirections()
{
    constexpr double SourceAzimuth = 23.5;
    constexpr double SourceElevation = -18.25;
    constexpr double FrequencyHz = 4200.0;
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.monitorEnabled = false;
    settings.algorithm = NoiseReductionAlgorithm::FixedParameterWiener;
    settings.singleSuppressionCoefficient = 0.0;
    settings.firstPlotSource = NoiseSignalSource::EnhancedA;
    settings.secondPlotSource = NoiseSignalSource::SuppressionB1;
    settings.enhancedA = {SourceAzimuth, SourceElevation};
    settings.suppressionB1 = {-47.0, 31.0};
    settings.suppressionB2 = {69.0, 42.0};
    worker.configure(settings, 48000);
    worker.setActive(true);

    FractionalDelayBeamformer expectedBeamformer;
    expectedBeamformer.configure(48000,
                                 settings.enhancedA,
                                 settings.suppressionB1,
                                 settings.suppressionB2);
    QVector<float> expectedFirstElement;
    QVector<float> expectedEnhancedA;
    QVector<float> expectedSuppressionB1;
    QVector<float> expectedSuppressionB2;
    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    for (int frame = 0; frame < 7; ++frame) {
        QByteArray payload = planeWavePayload(
            frame * AudioFrameDecoder::SamplesPerFrame,
            SourceAzimuth,
            SourceElevation,
            FrequencyHz);
        fillChannelSamples(payload, 1, 24000 << 8);
        fillChannelSamples(payload, 2, -16000 * 256);
        fillChannelSamples(payload, 3, 8000 << 8);
        const BeamformedDirectionFrame expected =
            expectedBeamformer.process(payload);
        QVERIFY2(expected.valid, qPrintable(expected.error));
        expectedFirstElement += expected.firstElement;
        expectedEnhancedA += expected.enhancedA;
        expectedSuppressionB1 += expected.suppressionB1;
        expectedSuppressionB2 += expected.suppressionB2;
        worker.processRawFrame(payload, 2, frame * 50000);
    }

    QVERIFY(!plots.isEmpty());
    const NoiseReductionPlotFrame firstPlot =
        qvariant_cast<NoiseReductionPlotFrame>(plots.last().at(0));
    QCOMPARE(firstPlot.first.waveform,
             expectedEnhancedA.first(firstPlot.first.waveform.size()));
    QCOMPARE(firstPlot.second.waveform,
             expectedSuppressionB1.first(firstPlot.second.waveform.size()));

    settings.firstPlotSource = NoiseSignalSource::SuppressionB2;
    settings.secondPlotSource = NoiseSignalSource::FirstElement;
    worker.configure(settings, 48000);
    plots.clear();
    QByteArray payload = planeWavePayload(
        7 * AudioFrameDecoder::SamplesPerFrame,
        SourceAzimuth,
        SourceElevation,
        FrequencyHz);
    fillChannelSamples(payload, 1, 24000 << 8);
    fillChannelSamples(payload, 2, -16000 * 256);
    fillChannelSamples(payload, 3, 8000 << 8);
    const BeamformedDirectionFrame expected = expectedBeamformer.process(payload);
    QVERIFY2(expected.valid, qPrintable(expected.error));
    expectedFirstElement += expected.firstElement;
    expectedSuppressionB2 += expected.suppressionB2;
    worker.processRawFrame(payload, 2, 350000);

    QCOMPARE(plots.count(), 1);
    const NoiseReductionPlotFrame secondPlot =
        qvariant_cast<NoiseReductionPlotFrame>(plots.last().at(0));
    QCOMPARE(secondPlot.first.waveform, expectedSuppressionB2);
    QCOMPARE(secondPlot.second.waveform, expectedFirstElement);
}

void MediaTest::noiseReductionWorkerKeepsHistoryAcrossAngleChanges()
{
    constexpr double SourceAzimuth = 37.25;
    constexpr double SourceElevation = -21.5;
    constexpr double FrequencyHz = 4200.0;
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.monitorEnabled = false;
    settings.algorithm = NoiseReductionAlgorithm::FixedParameterWiener;
    settings.singleSuppressionCoefficient = 0.0;
    settings.firstPlotSource = NoiseSignalSource::EnhancedA;
    settings.secondPlotSource = NoiseSignalSource::FirstElement;
    settings.enhancedA = {-63.0, 47.0};
    settings.suppressionB1 = {0.0, 0.0};
    settings.suppressionB2 = {63.0, -47.0};
    worker.configure(settings, 48000);
    worker.setActive(true);

    FractionalDelayBeamformer updatedBeamformer;
    updatedBeamformer.configure(48000,
                                settings.enhancedA,
                                settings.suppressionB1,
                                settings.suppressionB2);
    FractionalDelayBeamformer staleBeamformer;
    staleBeamformer.configure(48000,
                              settings.enhancedA,
                              settings.suppressionB1,
                              settings.suppressionB2);
    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    for (int frame = 0; frame < 7; ++frame) {
        const QByteArray payload = planeWavePayload(
            frame * AudioFrameDecoder::SamplesPerFrame,
            SourceAzimuth,
            SourceElevation,
            FrequencyHz);
        QVERIFY(updatedBeamformer.process(payload).valid);
        QVERIFY(staleBeamformer.process(payload).valid);
        worker.processRawFrame(payload, 3, frame * 50000);
    }
    QVERIFY(!plots.isEmpty());
    plots.clear();

    settings.enhancedA = {SourceAzimuth, SourceElevation};
    settings.suppressionB1 = {-18.75, 9.5};
    settings.suppressionB2 = {72.0, 33.0};
    worker.configure(settings, 48000);
    updatedBeamformer.configure(48000,
                                settings.enhancedA,
                                settings.suppressionB1,
                                settings.suppressionB2);
    const QByteArray payload = planeWavePayload(
        7 * AudioFrameDecoder::SamplesPerFrame,
        SourceAzimuth,
        SourceElevation,
        FrequencyHz);
    const BeamformedDirectionFrame expected =
        updatedBeamformer.process(payload);
    const BeamformedDirectionFrame stale = staleBeamformer.process(payload);
    QVERIFY2(expected.valid, qPrintable(expected.error));
    QVERIFY2(stale.valid, qPrintable(stale.error));
    QVERIFY(rootMeanSquareError(expected.enhancedA, stale.enhancedA, 0)
            > 1.0e-3);
    worker.processRawFrame(payload, 3, 350000);

    QCOMPARE(plots.count(), 1);
    const NoiseReductionPlotFrame plot =
        qvariant_cast<NoiseReductionPlotFrame>(plots.last().at(0));
    const int firstNewSample = 7 * AudioFrameDecoder::SamplesPerFrame;
    QCOMPARE(plot.first.waveform.size(),
             8 * AudioFrameDecoder::SamplesPerFrame);
    QCOMPARE(plot.first.waveform.mid(
                 firstNewSample, AudioFrameDecoder::SamplesPerFrame),
             expected.enhancedA);
    QVERIFY(std::abs(plot.first.waveform.at(firstNewSample)) > 1.0e-6f);
}

void MediaTest::noiseReductionWorkerResetsBeamformerAfterDeactivate()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.monitorEnabled = false;
    settings.algorithm = NoiseReductionAlgorithm::FixedParameterWiener;
    settings.singleSuppressionCoefficient = 0.0;
    settings.firstPlotSource = NoiseSignalSource::EnhancedA;
    settings.secondPlotSource = NoiseSignalSource::FirstElement;
    worker.configure(settings, 48000);
    worker.setActive(true);

    const QByteArray payload = constantArrayPayload(0.25f);
    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    for (int frame = 0; frame < 7; ++frame) {
        worker.processRawFrame(payload, 4, frame * 50000);
    }
    QVERIFY(!plots.isEmpty());

    worker.setActive(false);
    worker.setActive(true);
    plots.clear();
    for (int frame = 0; frame < 6; ++frame) {
        worker.processRawFrame(payload, 5, frame * 50000);
    }

    QCOMPARE(plots.count(), 1);
    const NoiseReductionPlotFrame restarted =
        qvariant_cast<NoiseReductionPlotFrame>(plots.first().at(0));
    QCOMPARE(restarted.first.waveform.size(),
             6 * AudioFrameDecoder::SamplesPerFrame);
    QVERIFY(firstNonZeroSample(restarted.first.waveform) > 0);
}

void MediaTest::noiseReductionWorkerResetsBeamformerAfterEnableChange()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.monitorEnabled = false;
    settings.algorithm = NoiseReductionAlgorithm::FixedParameterWiener;
    settings.singleSuppressionCoefficient = 0.0;
    settings.firstPlotSource = NoiseSignalSource::EnhancedA;
    settings.secondPlotSource = NoiseSignalSource::FirstElement;
    worker.configure(settings, 48000);
    worker.setActive(true);

    const QByteArray payload = constantArrayPayload(0.25f);
    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    for (int frame = 0; frame < 7; ++frame) {
        worker.processRawFrame(payload, 6, frame * 50000);
    }
    QVERIFY(!plots.isEmpty());

    settings.enabled = false;
    worker.configure(settings, 48000);
    settings.enabled = true;
    worker.configure(settings, 48000);
    plots.clear();
    for (int frame = 0; frame < 6; ++frame) {
        worker.processRawFrame(payload, 7, frame * 50000);
    }

    QCOMPARE(plots.count(), 1);
    const NoiseReductionPlotFrame restarted =
        qvariant_cast<NoiseReductionPlotFrame>(plots.first().at(0));
    QCOMPARE(restarted.first.waveform.size(),
             6 * AudioFrameDecoder::SamplesPerFrame);
    QVERIFY(firstNonZeroSample(restarted.first.waveform) > 0);
}

void MediaTest::noiseReductionWorkerResetsAfterInputModeChange()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.monitorEnabled = false;
    settings.algorithm = NoiseReductionAlgorithm::FixedParameterWiener;
    settings.singleSuppressionCoefficient = 0.0;
    settings.firstPlotSource = NoiseSignalSource::EnhancedA;
    settings.secondPlotSource = NoiseSignalSource::FirstElement;
    worker.configure(settings, 48000);
    worker.setActive(true);

    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    const QByteArray payload = constantArrayPayload(0.25f);
    for (int frame = 0; frame < 7; ++frame) {
        worker.processRawFrame(payload, 4, frame * 50000);
    }
    QVERIFY(!plots.isEmpty());

    settings.inputMode = NoiseReductionInputMode::FpgaBeamformedChannels;
    worker.configure(settings, 48000);
    plots.clear();
    for (int frame = 0; frame < 5; ++frame) {
        worker.processRawFrame(payload, 5, frame * 50000);
    }
    QCOMPARE(plots.count(), 0);
    worker.processRawFrame(payload, 5, 250000);

    QCOMPARE(plots.count(), 1);
    const NoiseReductionPlotFrame plot =
        qvariant_cast<NoiseReductionPlotFrame>(plots.last().at(0));
    QCOMPARE(plot.first.waveform.size(),
             6 * AudioFrameDecoder::SamplesPerFrame);
    QCOMPARE(firstNonZeroSample(plot.first.waveform), 0);

    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    worker.configure(settings, 48000);
    plots.clear();
    for (int frame = 0; frame < 5; ++frame) {
        worker.processRawFrame(payload, 6, frame * 50000);
    }
    QCOMPARE(plots.count(), 0);
    worker.processRawFrame(payload, 6, 250000);

    QCOMPARE(plots.count(), 1);
    const NoiseReductionPlotFrame directPlot =
        qvariant_cast<NoiseReductionPlotFrame>(plots.last().at(0));
    QCOMPARE(directPlot.first.waveform.size(),
             6 * AudioFrameDecoder::SamplesPerFrame);
    QVERIFY(firstNonZeroSample(directPlot.first.waveform) > 0);
}

void MediaTest::noiseReductionWorkerResetsAfterSampleRateChange()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.monitorEnabled = false;
    settings.algorithm = NoiseReductionAlgorithm::FixedParameterWiener;
    settings.singleSuppressionCoefficient = 0.0;
    settings.firstPlotSource = NoiseSignalSource::EnhancedA;
    settings.secondPlotSource = NoiseSignalSource::FirstElement;
    worker.configure(settings, 48000);
    worker.setActive(true);

    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    const QByteArray payload = constantArrayPayload(0.25f);
    for (int frame = 0; frame < 7; ++frame) {
        worker.processRawFrame(payload, 6, frame * 50000);
    }
    QVERIFY(!plots.isEmpty());

    worker.configure(settings, 999999);
    plots.clear();
    for (int frame = 0; frame < 5; ++frame) {
        worker.processRawFrame(payload, 7, frame * 50000);
    }
    QCOMPARE(plots.count(), 0);
    worker.processRawFrame(payload, 7, 250000);

    QCOMPARE(plots.count(), 1);
    const NoiseReductionPlotFrame plot =
        qvariant_cast<NoiseReductionPlotFrame>(plots.last().at(0));
    QCOMPARE(plot.sampleRate, 192000);
    const int startupEnd = firstNonZeroSample(plot.first.waveform);
    QVERIFY(startupEnd > 0);
    QVERIFY(startupEnd < AudioFrameDecoder::SamplesPerFrame * 6);
}

void MediaTest::noiseReductionWorkerRejectsInvalidDirectFrameAndContinues()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.monitorEnabled = false;
    settings.algorithm = NoiseReductionAlgorithm::FixedParameterWiener;
    settings.singleSuppressionCoefficient = 0.0;
    settings.firstPlotSource = NoiseSignalSource::EnhancedA;
    settings.secondPlotSource = NoiseSignalSource::FirstElement;
    worker.configure(settings, 48000);
    worker.setActive(true);

    const QByteArray payload = constantArrayPayload(0.25f);
    QSignalSpy consumed(&worker, &NoiseReductionWorker::frameConsumed);
    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    QSignalSpy warnings(&worker, &NoiseReductionWorker::warningRaised);
    for (int frame = 0; frame < 7; ++frame) {
        worker.processRawFrame(payload, 8, frame * 50000);
    }
    QVERIFY(!plots.isEmpty());
    consumed.clear();
    plots.clear();
    warnings.clear();

    const QByteArray invalidPayload(
        AudioFrameDecoder::FramePayloadBytes - 4, char(0));
    for (int frame = 0; frame < 3; ++frame) {
        worker.processRawFrame(
            invalidPayload, 8, 350000 + frame * 50000);
    }
    QCOMPARE(consumed.count(), 3);
    QCOMPARE(warnings.count(), 1);
    QVERIFY(!warnings.first().at(0).toString().isEmpty());
    QCOMPARE(plots.count(), 0);

    worker.processRawFrame(payload, 8, 500000);
    QCOMPARE(consumed.count(), 4);
    QCOMPARE(warnings.count(), 1);
    QCOMPARE(plots.count(), 1);
    const NoiseReductionPlotFrame continued =
        qvariant_cast<NoiseReductionPlotFrame>(plots.last().at(0));
    const int firstNewSample = 7 * AudioFrameDecoder::SamplesPerFrame;
    QCOMPARE(continued.first.waveform.size(),
             8 * AudioFrameDecoder::SamplesPerFrame);
    QVERIFY(std::abs(continued.first.waveform.at(firstNewSample) - 0.25f)
            < 1.0e-5f);

    worker.processRawFrame(invalidPayload, 8, 550000);
    QCOMPARE(consumed.count(), 5);
    QCOMPARE(warnings.count(), 2);
    QCOMPARE(plots.count(), 1);
}

void MediaTest::
    noiseReductionWorkerResetsRaw48WarningLatchAtEpochBoundaries()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.monitorEnabled = false;
    worker.configure(settings, 48000);
    worker.setActive(true);

    const QByteArray invalidPayload(
        AudioFrameDecoder::FramePayloadBytes - 4, char(0));
    QSignalSpy consumed(&worker, &NoiseReductionWorker::frameConsumed);
    QSignalSpy warnings(&worker, &NoiseReductionWorker::warningRaised);

    worker.processRawFrame(invalidPayload, 9, 0);
    QCOMPARE(warnings.count(), 1);

    worker.setActive(false);
    worker.setActive(true);
    worker.processRawFrame(invalidPayload, 10, 0);
    QCOMPARE(warnings.count(), 2);

    settings.enabled = false;
    worker.configure(settings, 48000);
    settings.enabled = true;
    worker.configure(settings, 48000);
    worker.processRawFrame(invalidPayload, 11, 0);
    QCOMPARE(warnings.count(), 3);

    worker.configure(settings, 96000);
    worker.processRawFrame(invalidPayload, 12, 0);
    QCOMPARE(warnings.count(), 4);

    settings.inputMode = NoiseReductionInputMode::FpgaBeamformedChannels;
    worker.configure(settings, 96000);
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    worker.configure(settings, 96000);
    worker.processRawFrame(invalidPayload, 13, 0);
    QCOMPARE(warnings.count(), 5);
    QCOMPARE(consumed.count(), 5);
}

void MediaTest::noiseReductionWorkerConsumesRawFramesAndPublishesSelectedSources()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.firstPlotSource = NoiseSignalSource::FirstElement;
    settings.secondPlotSource = NoiseSignalSource::Denoised;
    worker.configure(settings, 48000);
    worker.setActive(true);

    QSignalSpy consumed(&worker, &NoiseReductionWorker::frameConsumed);
    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    qint64 globalSample = 0;
    for (int frame = 0; frame < 20; ++frame) {
        for (int sample = 0; sample < AudioFrameDecoder::SamplesPerFrame;
             ++sample, ++globalSample) {
            const qint32 desired = static_cast<qint32>(
                std::sin(2.0 * std::numbers::pi * 1000.0
                         * globalSample / 48000.0)
                * 5000.0) << 8;
            const qint32 reference = static_cast<qint32>(
                std::sin(2.0 * std::numbers::pi * 3000.0
                         * globalSample / 48000.0)
                * 2500.0) << 8;
            putSample(payload, sample, 0, desired);
            putSample(payload, sample, 1, desired + reference);
            putSample(payload, sample, 2, reference);
            putSample(payload, sample, 3, 0);
        }
        worker.processRawFrame(payload, 1, static_cast<quint32>(frame * 4167));
    }

    QCOMPARE(consumed.count(), 20);
    QVERIFY(!plots.isEmpty());
    const NoiseReductionPlotFrame plot =
        qvariant_cast<NoiseReductionPlotFrame>(plots.last().at(0));
    QCOMPARE(plot.first.source, NoiseSignalSource::FirstElement);
    QCOMPARE(plot.second.source, NoiseSignalSource::Denoised);
    QVERIFY(!plot.first.waveform.isEmpty());
    QVERIFY(!plot.second.waveform.isEmpty());
    QCOMPARE(plot.first.spectrumDbfs.size(), 1025);
    QCOMPARE(plot.second.spectrumDbfs.size(), 1025);
    for (float value : plot.second.spectrumDbfs) {
        QVERIFY(std::isfinite(value));
        QVERIFY(value >= -120.0f && value <= 0.0f);
    }

    worker.setActive(false);
    const int previousPlots = plots.count();
    worker.processRawFrame(payload, 2, 0);
    QCOMPARE(consumed.count(), 21);
    QCOMPARE(plots.count(), previousPlots);
}

void MediaTest::rawMonitorShowsFirstMicrophoneBeforeDenoisingIsReady()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.monitorEnabled = false;
    settings.firstPlotSource = settings.secondPlotSource = settings.monitorSource;
    worker.configure(settings, 48000);
    worker.setActive(true);
    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);

    auto payload = constantArrayPayload(0.5f);
    fillChannelSamples(payload, 0, -4096 * 256);
    worker.processRawFrame(payload, 1, 0);
    QCOMPARE(plots.count(), 1);
    const auto raw = qvariant_cast<NoiseReductionPlotFrame>(plots.takeFirst().at(0));
    QCOMPARE(raw.first.source, NoiseSignalSource::FirstElement);
    QCOMPARE(raw.first.waveform, QVector<float>(AudioFrameDecoder::SamplesPerFrame, -0.125f));

    settings.monitorSource = NoiseSignalSource::Denoised;
    settings.firstPlotSource = settings.secondPlotSource = settings.monitorSource;
    worker.configure(settings, 48000);
    QCOMPARE(plots.count(), 0);
    settings.monitorSource = NoiseSignalSource::FirstElement;
    settings.firstPlotSource = settings.secondPlotSource = settings.monitorSource;
    worker.configure(settings, 48000);
    QCOMPARE(plots.count(), 1);
    QCOMPARE(qvariant_cast<NoiseReductionPlotFrame>(plots.first().at(0)).first.waveform, raw.first.waveform);
}

void MediaTest::rawChannelChangeRebuildsPausedSpectrumAndDropsOldAudio()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.monitorBufferMilliseconds = 50;
    settings.firstPlotSource = settings.secondPlotSource = settings.monitorSource;
    worker.configure(settings, 8000);
    worker.setActive(true);
    worker.setMonitorPaused(true);
    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    QSignalSpy warnings(&worker, &NoiseReductionWorker::warningRaised);
    // The paused output queue holds four 25 ms frames. Each channel has an identifiable history.
    for (int index = 0; index < 4; ++index) {
        auto payload = constantArrayPayload(-0.125f);
        fillChannelSamples(payload, 47, 1024 * (index + 1) * 256);
        worker.processRawFrame(payload, 1, index * 25000);
    }
    QVERIFY(!plots.isEmpty());
    QCOMPARE(warnings.size(), 0);
    plots.clear();
    worker.setStreamGeneration(23);
    settings.rawMonitorChannel = 47;
    worker.configure(settings, 8000);
    QCOMPARE(plots.size(), 1);
    const auto snapshot = qvariant_cast<NoiseReductionPlotFrame>(plots.takeFirst().first());
    QCOMPARE(snapshot.streamGeneration, quint64(23));
    QCOMPARE(snapshot.rawMonitorChannel, 47);
    QCOMPARE(snapshot.timestampMicroseconds, 1075000);
    QCOMPARE(snapshot.first.waveform.size(), 800);
    for (int sample = 0; sample < 800; ++sample) {
        QCOMPARE(snapshot.first.waveform.at(sample), (1 + sample / 200) / 32.0f);
    }

    auto next = constantArrayPayload(-0.125f);
    fillChannelSamples(next, 47, -16384 * 256);
    worker.processRawFrame(next, 1, 125000);
    QCOMPARE(warnings.size(), 0);
    QCOMPARE(plots.size(), 1);
    QCOMPARE(qvariant_cast<NoiseReductionPlotFrame>(plots.takeFirst().first()).first.waveform.last(), -0.5f);
    worker.setActive(false);
    worker.setActive(true);
    settings.rawMonitorChannel = 3;
    worker.configure(settings, 8000);
    QCOMPARE(plots.size(), 0);
}

void MediaTest::reportsAbsoluteArrayRmsWhileMonitoringIsOff()
{
    for (auto mode : {NoiseReductionInputMode::Raw48SoftwareBeamforming,
                      NoiseReductionInputMode::FpgaBeamformedChannels}) {
        NoiseReductionWorker worker;
        NoiseReductionSettings settings;
        settings.enabled = true;
        settings.inputMode = mode;
        settings.monitorEnabled = false;
        settings.monitorGainDb = 48;
        worker.configure(settings, 48000);
        worker.setActive(true);
        worker.setStreamGeneration(12);
        QSignalSpy levels(&worker, &NoiseReductionWorker::elementLevelsReady);
        const QByteArray silence(AudioFrameDecoder::FramePayloadBytes, '\0');
        QByteArray pulse = silence;
        fillChannelSamples(pulse, 3, -16384 * 256);
        putSample(pulse, 0, 47, -32768 * 256);
        worker.processRawFrame(pulse, 2, 0);
        QCOMPARE(levels.size(), 1);
        const auto first = levels.takeFirst();
        QCOMPARE(first[0].toULongLong(), quint64(12));
        const auto dbfs = first[1].value<QVector<float>>();
        QCOMPARE(dbfs.size(), 48);
        QCOMPARE(dbfs[0], -120.0f);
        QVERIFY(qAbs(dbfs[3] + 6.0206f) < 0.001f);
        QVERIFY(qAbs(dbfs[47] + 23.0103f) < 0.001f);

        for (int frame = 1; frame <= 11; ++frame) {
            worker.processRawFrame(frame == 1 ? pulse : silence, 2, frame * 4167);
        }
        QCOMPARE(levels.size(), 0);
        worker.processRawFrame(silence, 2, 50000);
        QCOMPARE(levels.size(), 1);
        const auto averaged = levels.takeFirst()[1].value<QVector<float>>();
        QVERIFY(qAbs(averaged[3] - 10.0 * std::log10(0.25 / 12.0)) < 0.001);
        worker.processRawFrame(pulse.left(12), 2, 100000);
        QCOMPARE(levels.size(), 0);
        worker.setActive(false);
        worker.setActive(true);
        worker.processRawFrame(silence, 0, 0);
        QCOMPARE(levels.takeFirst()[1].value<QVector<float>>(), QVector<float>(48, -120.0f));
    }
}

void MediaTest::changingMonitorGainPreservesAudioAlreadyQueuedForOutput()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.monitorBufferMilliseconds = 50;
    constexpr int sampleRate = 8000;
    worker.configure(settings, sampleRate);
    worker.setActive(true);
    worker.setMonitorPaused(true);
    QSignalSpy warnings(&worker, &NoiseReductionWorker::warningRaised);
    const QByteArray silence(AudioFrameDecoder::FramePayloadBytes, '\0');
    // Fill both 50 ms of pre-roll and its 50 ms reserve while the sink is paused.
    for (int frame = 0; frame < 4; ++frame) {
        worker.processRawFrame(silence, 0, frame * 25000);
    }
    QCOMPARE(warnings.size(), 0);
    settings.monitorGainDb = 6;
    worker.configure(settings, sampleRate);
    worker.setMonitorGainDb(-3.5);
    worker.processRawFrame(silence, 0, 100000);
    QCOMPARE(warnings.size(), 1);
    QVERIFY(warnings.first().first().toString().contains(QStringLiteral("缓冲区已满")));
}

void MediaTest::filtersDenoisedWorkerOutputWhileMonitoringIsDisabled()
{
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.algorithm = NoiseReductionAlgorithm::FixedParameterWiener;
    settings.singleSuppressionCoefficient = 0.0;
    settings.monitorEnabled = false;
    settings.firstPlotSource = NoiseSignalSource::EnhancedA;
    settings.secondPlotSource = NoiseSignalSource::Denoised;
    settings.bandPass.enabled = true;
    settings.bandPass.preset = BandPassPreset::Voice;
    settings.bandPass.lowCutoffHz = 100.0;
    settings.bandPass.highCutoffHz = 8000.0;
    worker.configure(settings, 48000);
    worker.setActive(true);

    QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
    QSignalSpy warnings(&worker, &NoiseReductionWorker::warningRaised);
    QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
    qint64 globalSample = 0;
    for (int frame = 0; frame < 40; ++frame) {
        for (int sample = 0; sample < AudioFrameDecoder::SamplesPerFrame;
             ++sample, ++globalSample) {
            const double mixed =
                0.25 * std::sin(2.0 * std::numbers::pi * 1000.0
                                * globalSample / 48000.0)
                + 0.25 * std::sin(2.0 * std::numbers::pi * 12000.0
                                  * globalSample / 48000.0);
            const qint32 value =
                static_cast<qint32>(mixed * 8388607.0) << 8;
            putSample(payload, sample, 1, value);
            putSample(payload, sample, 2, 0);
            putSample(payload, sample, 3, 0);
        }
        worker.processRawFrame(
            payload, 1, static_cast<quint32>(frame * 4167));
    }

    QVERIFY(!plots.isEmpty());
    QCOMPARE(warnings.count(), 0);
    const NoiseReductionPlotFrame plot =
        qvariant_cast<NoiseReductionPlotFrame>(plots.last().at(0));
    constexpr int MidBin = 43;
    constexpr int HighBin = 512;
    QVERIFY(plot.second.spectrumDbfs.at(MidBin)
            > plot.first.spectrumDbfs.at(MidBin) - 2.0f);
    QVERIFY(plot.second.spectrumDbfs.at(HighBin)
            < plot.first.spectrumDbfs.at(HighBin) - 5.0f);
}

void MediaTest::noiseReductionWorkerHonorsPostProcessingOrder()
{
    auto runPipeline = [](const QVector<NoisePostProcessingNode> &order) {
        NoiseReductionWorker worker;
        NoiseReductionSettings settings;
        settings.enabled = true;
        settings.algorithm =
            NoiseReductionAlgorithm::FixedParameterWiener;
        settings.singleSuppressionCoefficient = 0.0;
        settings.monitorEnabled = false;
        settings.firstPlotSource = NoiseSignalSource::EnhancedA;
        settings.secondPlotSource = NoiseSignalSource::Denoised;
        settings.bandPass.enabled = true;
        settings.bandPass.lowCutoffHz = 100.0;
        settings.bandPass.highCutoffHz = 8000.0;
        settings.logMmse.enabled = false;
        settings.automaticGainControl.enabled = true;
        settings.postProcessingOrder = order;
        worker.configure(settings, 48000);
        worker.setActive(true);

        QSignalSpy plots(&worker, &NoiseReductionWorker::plotFrameReady);
        QByteArray payload(AudioFrameDecoder::FramePayloadBytes, char(0));
        qint64 globalSample = 0;
        for (int frame = 0; frame < 80; ++frame) {
            for (int sample = 0;
                 sample < AudioFrameDecoder::SamplesPerFrame;
                 ++sample, ++globalSample) {
                const double mixed =
                    0.30 * std::sin(
                        2.0 * std::numbers::pi * 50.0
                        * globalSample / 48000.0)
                    + 0.01 * std::sin(
                        2.0 * std::numbers::pi * 1000.0
                        * globalSample / 48000.0);
                const qint32 value =
                    static_cast<qint32>(mixed * 8388607.0) << 8;
                putSample(payload, sample, 1, value);
            }
            worker.processRawFrame(
                payload, 1, static_cast<quint32>(frame * 5000));
        }
        if (plots.isEmpty()) {
            return QVector<float> {};
        }
        return qvariant_cast<NoiseReductionPlotFrame>(
                   plots.last().at(0))
            .second.waveform;
    };

    const QVector<float> filterThenAgc = runPipeline({
        NoisePostProcessingNode::BandPass,
        NoisePostProcessingNode::AutomaticGainControl,
        NoisePostProcessingNode::LogMmse,
    });
    const QVector<float> agcThenFilter = runPipeline({
        NoisePostProcessingNode::AutomaticGainControl,
        NoisePostProcessingNode::BandPass,
        NoisePostProcessingNode::LogMmse,
    });
    const double filterThenAgcTone =
        toneAmplitude(filterThenAgc, 1000.0, 48000, 1000);
    const double agcThenFilterTone =
        toneAmplitude(agcThenFilter, 1000.0, 48000, 1000);
    QVERIFY(!filterThenAgc.isEmpty());
    QVERIFY(!agcThenFilter.isEmpty());
    QVERIFY(filterThenAgcTone > agcThenFilterTone * 2.0);
}

void MediaTest::clarityMonitorLimitsPeaksAcrossBlocksAndRestoresQuietSamples_data()
{
    QTest::addColumn<QString>("profile");
    QTest::newRow("manual") << SpatialSpeechProfile::manualKey();
    QTest::newRow("clarity") << SpatialSpeechProfile::clarityKey();
}

void MediaTest::clarityMonitorLimitsPeaksAcrossBlocksAndRestoresQuietSamples()
{
    QFETCH(QString, profile);
    NoiseReductionWorker worker;
    NoiseReductionSettings settings;
    settings.enabled = true;
    settings.monitorEnabled = false; // Test the converter without an audio device.
    settings.monitorSource = NoiseSignalSource::Denoised;
    settings.inputMode = NoiseReductionInputMode::Raw48SoftwareBeamforming;
    settings.monitorGainDb = 20.58;
    settings.spatialSpeechProfilePath = profile;
    worker.configure(settings, 48000);

    const QVector<float> quiet(45, 0.012f);
    const auto quietPcm = NoiseReductionWorker::pcm16WithGain(quiet, settings.monitorGainDb);
    QVERIFY(worker.pcm16ForMonitor(quiet).isEmpty());
    QCOMPARE(worker.pcm16ForMonitor({}, true), quietPcm);
    QVERIFY(worker.pcm16ForMonitor({}, true).isEmpty());

    // The first loud sample lands exactly on the next FFT hop boundary.
    QVector<float> audio(48000, quiet.front());
    audio[1024] = 0.50f;
    audio[1025] = -0.25f;
    const QByteArray whole = worker.pcm16ForMonitor(audio, true);
    QByteArray split = worker.pcm16ForMonitor(audio.first(1024));
    QCOMPARE(split.size(), (1024 - 96) * 2);
    split += worker.pcm16ForMonitor(audio.sliced(1024, 1));
    split += worker.pcm16ForMonitor(audio.sliced(1025));
    split += worker.pcm16ForMonitor({}, true);
    QCOMPARE(split, whole);
    QCOMPARE(whole.size(), audio.size() * 2);
    const auto sample = [&whole](int i) { return qFromLittleEndian<qint16>(whole.constData() + i * 2); };
    QCOMPARE(whole.left(quietPcm.size()), quietPcm);
    QVERIFY(sample(980) < sample(930));
    QVERIFY(sample(980) > sample(1023));
    QVERIFY(sample(1024) > 30000 && sample(1024) < 31000);
    QVERIFY(std::abs(sample(1024) + 2 * sample(1025)) <= 1);
    QVERIFY(sample(1500) > sample(1026));
    QCOMPARE(whole.right(quietPcm.size()), quietPcm);

    const QVector<float> loud{0.5f, -0.5f};
    const auto original = NoiseReductionWorker::pcm16WithGain(loud, settings.monitorGainDb);
    settings.monitorSource = NoiseSignalSource::EnhancedA;
    worker.configure(settings, 48000);
    QCOMPARE(worker.pcm16ForMonitor(loud), original);
    settings.monitorSource = NoiseSignalSource::Denoised;
    settings.spatialSpeechProfilePath = SpatialSpeechProfile::speechKey();
    worker.configure(settings, 48000);
    QCOMPARE(worker.pcm16ForMonitor(loud), original);
}

void MediaTest::computesNoiseReductionSpectrumAndSaturatingMonitorGain()
{
    QVector<float> tone(2048);
    for (int index = 0; index < tone.size(); ++index) {
        tone[index] = 0.5f * std::sin(
            2.0 * std::numbers::pi * 1000.0 * index / 48000.0);
    }
    const QVector<float> spectrum =
        NoiseReductionWorker::powerSpectrumDbfs(tone, 48000);
    QCOMPARE(spectrum.size(), 1025);
    const auto peak = std::max_element(spectrum.cbegin(), spectrum.cend());
    QVERIFY(peak != spectrum.cend());
    const int peakBin = static_cast<int>(peak - spectrum.cbegin());
    QVERIFY(qAbs(peakBin - 43) <= 1);

    const QByteArray pcm = NoiseReductionWorker::pcm16WithGain(
        QVector<float> {0.5f, -0.5f, 1.0f, -1.0f}, 12.0);
    QCOMPARE(pcm.size(), 8);
    QCOMPARE(qFromLittleEndian<qint16>(
                 reinterpret_cast<const uchar *>(pcm.constData())),
             qint16(32767));
    QCOMPARE(qFromLittleEndian<qint16>(
                 reinterpret_cast<const uchar *>(pcm.constData() + 2)),
             qint16(-32768));
    QCOMPARE(qFromLittleEndian<qint16>(
                 reinterpret_cast<const uchar *>(pcm.constData() + 4)),
             qint16(32767));
    QCOMPARE(qFromLittleEndian<qint16>(
                 reinterpret_cast<const uchar *>(pcm.constData() + 6)),
             qint16(-32768));

    const QVector<float> quiet {0.001f};
    const QByteArray gain24 =
        NoiseReductionWorker::pcm16WithGain(quiet, 24.0);
    const QByteArray gain48 =
        NoiseReductionWorker::pcm16WithGain(quiet, 48.0);
    const qint16 sample24 = qFromLittleEndian<qint16>(
        reinterpret_cast<const uchar *>(gain24.constData()));
    const qint16 sample48 = qFromLittleEndian<qint16>(
        reinterpret_cast<const uchar *>(gain48.constData()));
    QVERIFY(sample48 > sample24 * 10);
}

QTEST_MAIN(MediaTest)
#include "test_media.moc"
