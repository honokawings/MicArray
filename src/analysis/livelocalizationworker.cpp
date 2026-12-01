#include "analysis/livelocalizationworker.h"

#include "analysis/arraygeometry.h"
#include "media/audioframedecoder.h"

#include <QElapsedTimer>
#include <QScopeGuard>
#include <QtEndian>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <utility>

namespace MicArray {

namespace {

constexpr qint64 CalibrationFreshnessMicroseconds = 250'000;

} // namespace

LiveLocalizationWorker::LiveLocalizationWorker(QObject *parent)
    : QObject(parent)
{
    qRegisterMetaType<LiveLocalizationSettings>("MicArray::LiveLocalizationSettings");
    qRegisterMetaType<SpatialResponseGrid>("MicArray::SpatialResponseGrid");
    qRegisterMetaType<LiveLocalizationResult>("MicArray::LiveLocalizationResult");
    qRegisterMetaType<LiveSpatialResponse>("MicArray::LiveSpatialResponse");
    qRegisterMetaType<VideoCalibrationSample>("MicArray::VideoCalibrationSample");
    registerBuiltInSoundSourceLocators(&m_registry);
    m_channels.resize(AudioFrameDecoder::ChannelCount);
}

void LiveLocalizationWorker::configure(const LiveLocalizationSettings &settings)
{
    const bool updateIntervalChanged =
        settings.updateIntervalMs
        != m_settings.updateIntervalMs;
    const bool locatorChanged = settings.locatorId != m_settings.locatorId
        || settings.windowSamples != m_settings.windowSamples
        || settings.soundSpeedMetersPerSecond != m_settings.soundSpeedMetersPerSecond
        || settings.smoothingFactor != m_settings.smoothingFactor
        || settings.confidenceThreshold != m_settings.confidenceThreshold
        || settings.spatialResolutionMode
            != m_settings.spatialResolutionMode
        || settings.neuralPeakEnhancementEnabled
            != m_settings.neuralPeakEnhancementEnabled
        || settings.neuralPeakEnhancementStrength
            != m_settings.neuralPeakEnhancementStrength;
    m_settings = settings;
    if (!m_settings.enabled) {
        setActive(false);
        return;
    }
    if (m_active && (locatorChanged || m_locator == nullptr)) {
        rebuildLocator();
    }
    if (locatorChanged || updateIntervalChanged) {
        clearStreamState();
    }
}

void LiveLocalizationWorker::setActive(bool active)
{
    active = active && m_settings.enabled;
    if (m_active == active) {
        return;
    }
    m_active = active;
    clearStreamState();
    if (!active) {
        // The locator retains temporal correlations between windows.
        m_spatialProvider = nullptr;
        m_locator.reset();
    } else if (!m_locator) {
        rebuildLocator();
    }
    emit statusChanged(active ? QStringLiteral("正在积累阵列音频")
                              : QStringLiteral("声源定位已暂停"));
}

void LiveLocalizationWorker::setSpatialGrid(const SpatialResponseGrid &grid,
                                            quint64 generation)
{
    m_processingCostMs = 0;
    m_grid = grid;
    m_gridGeneration = generation;
    if (m_spatialProvider != nullptr) {
        m_spatialProvider->prepareSpatialResponseGrid(m_grid);
    }
}

void LiveLocalizationWorker::pushAdjustedFrame(const QByteArray &payload,
                                               quint32 timestampSeconds,
                                               quint32 timestampMicros)
{
    const auto consumed = qScopeGuard([this] {
        emit audioFrameConsumed();
    });
    if (!m_active) {
        return;
    }
    if (payload.size() != AudioFrameDecoder::FramePayloadBytes) {
        emit statusChanged(QStringLiteral("音频帧长度无效"));
        return;
    }
    const qint64 timestamp =
        static_cast<qint64>(timestampSeconds) * 1'000'000
        + timestampMicros;
    if (m_lastAnalysisTimestamp >= 0
        && timestamp < m_lastAnalysisTimestamp) {
        clearStreamState();
        rebuildLocator();
        publishEmptySpatialResponse(timestamp);
    }
    for (int sample = 0; sample < AudioFrameDecoder::SamplesPerFrame; ++sample) {
        for (int channel = 0; channel < AudioFrameDecoder::ChannelCount; ++channel) {
            const int offset =
                (sample * AudioFrameDecoder::ChannelCount + channel) * 4;
            const qint32 value = qFromLittleEndian<qint32>(
                reinterpret_cast<const uchar *>(payload.constData() + offset));
            m_channels[channel].append(
                std::clamp(static_cast<float>(value / 8388608.0), -1.0f, 1.0f));
        }
    }
    m_totalSamples += AudioFrameDecoder::SamplesPerFrame;
    const int capacity = m_settings.windowSamples;
    const int excess = m_channels.first().size() - capacity;
    if (excess > 0) {
        for (QVector<float> &channel : m_channels) {
            channel.remove(0, excess);
        }
    }
    if (m_channels.first().size() < m_settings.windowSamples) {
        return;
    }
    m_latestFrameTimestamp = timestamp;
    if (m_lastAnalysisTimestamp >= 0
        && timestamp - m_lastAnalysisTimestamp
            < scheduledIntervalMs() * 1000) {
        return;
    }
    m_lastAnalysisTimestamp = timestamp;
    analyzeLatest(timestamp);
}

void LiveLocalizationWorker::captureStableDirection(quint64 requestId)
{
    VideoCalibrationSample sample;
    if (m_directionHistory.size() < 5
        || m_latestFrameTimestamp < 0
        || m_latestFrameTimestamp - m_directionHistory.last().timestampMicroseconds
            > std::max(CalibrationFreshnessMicroseconds, scheduledIntervalMs() * 1500)) {
        emit calibrationSampleReady(requestId, false, sample,
                                    QStringLiteral("有效定位样本不足，请保持声源稳定"));
        return;
    }
    QVector3D weighted;
    double totalWeight = 0.0;
    for (const TimedDirection &timed : std::as_const(m_directionHistory)) {
        const double weight = std::clamp(timed.direction.confidence, 0.0, 1.0);
        weighted += directionFromAngles(timed.direction.azimuthDegrees,
                                        timed.direction.elevationDegrees)
            * static_cast<float>(weight);
        totalWeight += weight;
    }
    if (totalWeight <= 0.0 || weighted.lengthSquared() < 1.0e-12f) {
        emit calibrationSampleReady(requestId, false, sample,
                                    QStringLiteral("定位置信度不足"));
        return;
    }
    weighted.normalize();
    const SoundSourceDirection mean = anglesFromDirection(weighted);
    double squaredDeviation = 0.0;
    double meanConfidence = 0.0;
    for (const TimedDirection &timed : std::as_const(m_directionHistory)) {
        const QVector3D direction = directionFromAngles(timed.direction.azimuthDegrees,
                                                        timed.direction.elevationDegrees);
        const double cosine = std::clamp(
            static_cast<double>(QVector3D::dotProduct(weighted, direction)),
            -1.0, 1.0);
        const double angle = qRadiansToDegrees(std::acos(cosine));
        squaredDeviation += angle * angle;
        meanConfidence += timed.direction.confidence;
    }
    const double deviation = std::sqrt(squaredDeviation / m_directionHistory.size());
    meanConfidence /= m_directionHistory.size();
    if (meanConfidence < m_settings.confidenceThreshold || deviation > 5.0) {
        emit calibrationSampleReady(
            requestId, false, sample,
            QStringLiteral("声源方向不够稳定（波动 %1°）").arg(deviation, 0, 'f', 1));
        return;
    }
    sample.direction = {mean.azimuthDegrees, mean.elevationDegrees};
    sample.confidence = meanConfidence;
    sample.angularDeviationDegrees = deviation;
    emit calibrationSampleReady(requestId, true, sample, QString());
}

void LiveLocalizationWorker::shutdown()
{
    m_active = false;
    clearStreamState();
    m_locator.reset();
    m_spatialProvider = nullptr;
    emit shutdownFinished();
}

void LiveLocalizationWorker::discardIncompleteWindow()
{
    for (QVector<float> &channel : m_channels) {
        channel.clear();
    }
    m_directionHistory.clear();
    m_latestFrameTimestamp = -1;
}

void LiveLocalizationWorker::clearStreamState()
{
    discardIncompleteWindow();
    m_totalSamples = 0;
    m_lastAnalysisTimestamp = -1;
    m_processingCostMs = 0;
}

qint64 LiveLocalizationWorker::scheduledIntervalMs() const
{
    // Leave time between passes for ingesting the next 48-channel window.
    return std::max<qint64>(m_settings.updateIntervalMs, (m_processingCostMs * 5 + 3) / 4);
}

bool LiveLocalizationWorker::rebuildLocator()
{
    m_locator = m_registry.create(m_settings.locatorId);
    m_spatialProvider = dynamic_cast<ISpatialResponseProvider *>(m_locator.get());
    if (m_locator == nullptr) {
        emit spatialResponseSupported(false);
        emit statusChanged(QStringLiteral("定位算法不存在"));
        return false;
    }
    LocatorConfiguration configuration;
    configuration.microphones = createDefaultArrayGeometry();
    configuration.sampleRate = AudioFrameDecoder::DefaultSampleRate;
    configuration.windowSamples = m_settings.windowSamples;
    configuration.soundSpeedMetersPerSecond = m_settings.soundSpeedMetersPerSecond;
    configuration.confidenceThreshold = m_settings.confidenceThreshold;
    configuration.smoothingFactor = m_settings.smoothingFactor;
    configuration.spatialResolutionMode =
        m_settings.spatialResolutionMode;
    configuration.neuralPeakEnhancementEnabled =
        m_settings.neuralPeakEnhancementEnabled;
    configuration.neuralPeakEnhancementStrength =
        m_settings.neuralPeakEnhancementStrength;
    QString error;
    if (!m_locator->configure(configuration, &error)) {
        m_locator.reset();
        m_spatialProvider = nullptr;
        emit statusChanged(error);
        emit spatialResponseSupported(false);
        return false;
    }
    emit spatialResponseSupported(m_spatialProvider != nullptr);
    if (m_spatialProvider != nullptr && !m_grid.directions.isEmpty()) {
        m_spatialProvider->prepareSpatialResponseGrid(m_grid);
    }
    return true;
}

MultiChannelAudioWindow LiveLocalizationWorker::latestWindow() const
{
    MultiChannelAudioWindow window;
    window.sampleRate = AudioFrameDecoder::DefaultSampleRate;
    window.centerSample = m_totalSamples - m_settings.windowSamples / 2;
    window.channels.resize(m_channels.size());
    const int start = m_channels.first().size() - m_settings.windowSamples;
    for (int channel = 0; channel < m_channels.size(); ++channel) {
        window.channels[channel] =
            m_channels.at(channel).mid(start, m_settings.windowSamples);
    }
    return window;
}

void LiveLocalizationWorker::analyzeLatest(qint64 timestampMicroseconds)
{
    if (m_locator == nullptr && !rebuildLocator()) {
        return;
    }
    QElapsedTimer elapsed;
    elapsed.start();
    const MultiChannelAudioWindow window = latestWindow();
    const QVector<SoundSourceDirection> directions = m_locator->locate(window);
    // The spatial scan and peak refinement below are part of the same pass.
    const auto publishResult = qScopeGuard([&] {
        const qint64 cost = (elapsed.nsecsElapsed() + 999'999) / 1'000'000;
        m_processingCostMs = std::max(cost, (3 * m_processingCostMs + cost) / 4);
        LiveLocalizationResult result;
        result.directions = directions;
        result.timestampMicroseconds = timestampMicroseconds;
        result.elapsedMilliseconds = cost;
        result.generation = m_gridGeneration;
        result.scheduledIntervalMs = scheduledIntervalMs();
        emit localizationReady(result);
    });
    if (!directions.isEmpty()) {
        m_directionHistory.append({
            timestampMicroseconds, directions.first(),
        });
        while (!m_directionHistory.isEmpty()
               && timestampMicroseconds
                       - m_directionHistory.first().timestampMicroseconds
                   > std::max<qint64>(1'000'000, scheduledIntervalMs() * 5000)) {
            m_directionHistory.removeFirst();
        }
    } else {
        m_directionHistory.clear();
    }
    if (m_spatialProvider == nullptr || m_grid.directions.isEmpty()) {
        emit statusChanged(
            directions.isEmpty()
                ? QStringLiteral("未检测到可信声源")
                : QStringLiteral("声源定位正常"));
        return;
    }
    const SpatialResponseResult spatial =
        m_spatialProvider->evaluateSpatialResponse(window, m_grid);
    if (spatial.values.size() != m_grid.directions.size()
        || spatial.reliability <= 0.0) {
        publishEmptySpatialResponse(timestampMicroseconds);
        emit statusChanged(QStringLiteral("空间响应不足"));
        return;
    }
    if (!std::all_of(
            spatial.values.cbegin(),
            spatial.values.cend(),
            [](float value) {
        return std::isfinite(value)
            && value >= 0.0f && value <= 1.0f;
    })) {
        publishEmptySpatialResponse(timestampMicroseconds);
        emit statusChanged(QStringLiteral("空间响应数值无效"));
        return;
    }
    LiveSpatialResponse response;
    response.columns = m_grid.columns;
    response.rows = m_grid.rows;
    response.normalizedValues = spatial.values;
    response.timestampMicroseconds = timestampMicroseconds;
    response.generation = m_gridGeneration;
    response.reliability = spatial.reliability;
    response.trustedDirection = !directions.isEmpty();
    response.hasRefinedPeak = spatial.hasRefinedPeak;
    response.refinedPeak = spatial.refinedPeak;
    response.physicalPeak = spatial.physicalPeak;
    response.azimuthStandardDeviationDegrees =
        spatial.azimuthStandardDeviationDegrees;
    response.elevationStandardDeviationDegrees =
        spatial.elevationStandardDeviationDegrees;
    response.azimuthElevationCorrelation =
        spatial.azimuthElevationCorrelation;
    response.peakToSidelobeRatio =
        spatial.peakToSidelobeRatio;
    response.neuralPeakAttempted =
        spatial.neuralPeakAttempted;
    response.neuralPeakApplied =
        spatial.neuralPeakApplied;
    response.neuralPeakConfidence =
        spatial.neuralPeakConfidence;
    response.neuralAzimuthCorrectionDegrees =
        spatial.neuralAzimuthCorrectionDegrees;
    response.neuralElevationCorrectionDegrees =
        spatial.neuralElevationCorrectionDegrees;
    emit spatialResponseReady(response);
    if (!directions.isEmpty()) {
        emit statusChanged(QStringLiteral("声源定位正常"));
    } else if (spatial.reliability
               < m_settings.confidenceThreshold) {
        emit statusChanged(
            QStringLiteral("候选可靠度 %1%，未达到门限 %2%")
                .arg(spatial.reliability * 100.0, 0, 'f', 1)
                .arg(m_settings.confidenceThreshold * 100.0,
                     0, 'f', 1));
    } else {
        emit statusChanged(
            QStringLiteral(
                "候选可靠度 %1%，物理证据不足（门限 %2%）")
                .arg(spatial.reliability * 100.0, 0, 'f', 1)
                .arg(m_settings.confidenceThreshold * 100.0,
                     0, 'f', 1));
    }
}

void LiveLocalizationWorker::publishEmptySpatialResponse(
    qint64 timestampMicroseconds)
{
    LiveSpatialResponse response;
    response.timestampMicroseconds = timestampMicroseconds;
    response.generation = m_gridGeneration;
    emit spatialResponseReady(response);
}

} // namespace MicArray
