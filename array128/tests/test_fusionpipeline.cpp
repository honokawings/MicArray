#include "fusioncontext.h"
#include "fusionworker.h"
#include "mvidreceiver.h"
#include "pipeline.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QSet>
#include <QTest>
#include <QUdpSocket>
#include <QtEndian>

#include <algorithm>
#include <bit>
#include <cmath>
#include <functional>
#include <stdexcept>

using namespace MicArray;
using namespace MicArray::Array128;

namespace {
void require(bool condition, const QString &message)
{
    if (!condition) throw std::runtime_error(message.toStdString());
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), path + ": " + file.errorString());
    return file.readAll();
}

// This is a component wiring regression, NOT an accuracy evaluation. The
// stationary simulated RGB frame is timestamped repeatedly on the same host
// clock as the UDP stream. Only input.json/audio.f32/rgb.png are opened; no
// truth, source directions, saved heat or desired target counts enter inference.
class LocalFusionStream
{
public:
    explicit LocalFusionStream(QElapsedTimer &deadline) : m_deadline(deadline) {}
    ~LocalFusionStream() { videoReceiver.stop(); }

    ProcessingSettings settings;
    Pipeline pipeline;
    FusionWorker worker;
    FusionVideoBuffer videoBuffer;
    MvidReceiver videoReceiver;
    bool withholdVideoEnd = true;
    bool videoStreaming = true;
    quint64 completedVideo = 0;
    quint64 omittedVideoEnds = 0;
    quint32 epoch = 1;
    quint32 flags = 0;
    int clippedChannel = -1;
    QString error;

    void open(const QString &fixture, const QString &modelDirectory, const QString &runtime, bool mvid = false)
    {
        m_useMvid = mvid;
        QJsonParseError parse;
        const auto document = QJsonDocument::fromJson(readFile(fixture + "/input.json"), &parse);
        require(parse.error == QJsonParseError::NoError && document.isObject(), "Invalid fixture input JSON");
        const auto input = document.object();
        require(input["format"].toString() == "micarray128-srp-input-v1", "Wrong fixture format");
        QString geometryError;
        require(Geometry::load(QJsonDocument(input["geometry"].toObject()).toJson(), &settings.geometry, &geometryError), geometryError);
        settings.localization = true;
        settings.generation = 1;
        const auto camera = input["camera"].toObject();
        settings.camera = {camera["center_azimuth_deg"].toDouble(), camera["center_elevation_deg"].toDouble(),
            camera["horizontal_fov_deg"].toDouble(), camera["vertical_fov_deg"].toDouble(), camera["roll_deg"].toDouble()};
        require(settings.camera.isValid(), "Invalid fixture camera");
        settings.gridColumns = input["grid"].toObject()["columns"].toInt();
        settings.gridRows = input["grid"].toObject()["rows"].toInt();
        settings.soundSpeed = input["sound_speed_m_s"].toDouble(343);
        settings.confidenceThreshold = input["confidence_threshold"].toDouble(.35);
        settings.maxSources = input["max_sources"].toInt(4);
        settings.minimumSourceSeparationDegrees = input["minimum_source_separation_deg"].toDouble(8);
        for (const auto &value : input["disabled_channels"].toArray()) {
            const int channel = value.toInt(-1);
            require(channel >= 0 && channel < Channels, "Invalid fixture channel mask");
            settings.disabledChannels[channel] = true;
        }
        const auto pcm = input["pcm"].toObject();
        require(pcm["path"].toString() == "audio.f32" && pcm["format"].toString() == "f32le-interleaved"
            && pcm["frames"].toInt() == 2048 && pcm["channels"].toInt() == Channels && pcm["sample_rate"].toInt() == SampleRate,
            "Fixture must contain 2048 x 128 f32le audio at 48 kHz");
        const auto bytes = readFile(fixture + "/audio.f32");
        require(bytes.size() == 2048 * Channels * 4, "Wrong PCM length");
        QVector<qint32> samples(2048 * Channels);
        for (qsizetype i = 0; i < samples.size(); ++i) {
            const float sample = std::bit_cast<float>(qFromLittleEndian<quint32>(bytes.constData() + i * 4));
            require(std::isfinite(sample), "Nonfinite PCM fixture");
            samples[i] = qint32(std::lround(std::clamp(double(sample), -1.0, 8388607.0 / 8388608) * 8388608));
        }
        m_image = QImage(fixture + "/rgb.png");
        require(m_image.size() == QSize(320, 192), "Fixture RGB must be 320 x 192");
        QByteArray prototype(DatagramBytes, 0);
        prototype.replace(0, 8, QByteArray::fromHex("4d31323801200180"));
        qToBigEndian<quint32>(SampleRate, prototype.data() + 8);
        qToBigEndian<quint16>(3, prototype.data() + 12);
        qToBigEndian<quint16>(392, prototype.data() + 14);
        // 3 and 2048 are coprime, so 2048 packets cover the payload repetition.
        m_payloads.reserve(2048);
        for (int sequence = 0; sequence < 2048; ++sequence) {
            auto packet = prototype;
            for (int r = 0; r < 3; ++r) for (int ch = 0; ch < Channels; ++ch) {
                const quint32 value = quint32(samples[((sequence * 3 + r) % 2048) * Channels + ch]);
                char *target = packet.data() + 40 + r * 392 + ch * 3;
                target[0] = char(value); target[1] = char(value >> 8); target[2] = char(value >> 16);
            }
            m_payloads.append(packet);
        }
        require(m_sender.bind(QHostAddress::LocalHost, 0), m_sender.errorString());
        QUdpSocket reservation;
        require(reservation.bind(QHostAddress::LocalHost, 0), reservation.errorString());
        m_port = reservation.localPort(); reservation.close();
        FusionWorkerSettings fusion;
        fusion.enabled = true; fusion.generation = settings.generation;
        fusion.modelPath = modelDirectory + "/fusion.onnx";
        fusion.metadataPath = modelDirectory + "/fusion.json";
        fusion.runtimePath = runtime;
        worker.configure(fusion);
        pipeline.configure(settings);
        pipeline.start({"127.0.0.1", m_port, "127.0.0.1", m_sender.localPort()});
        require(waitUntil([&] { return pipeline.snapshot().listening && (worker.snapshot().ready || !worker.snapshot().error.isEmpty()); }, 4000, false),
            "Timed out opening actual pipeline/runtime");
        require(worker.snapshot().ready, worker.snapshot().error);
        require(!worker.snapshot().runtimeVersion.isEmpty(), "Actual runtime version is missing");
        if (m_useMvid) {
            // Explicit synthetic camera/geometry contract, not a physical calibration.
            require(fusionDomainError(worker.snapshot().metadata, settings).isEmpty(),
                "Synthetic fixture geometry/camera is outside the model's declared domain");
            openVideo();
        }
        m_pacing.start();
    }

    bool waitUntil(const std::function<bool()> &condition, qint64 timeoutMs, bool stream = true)
    {
        QElapsedTimer phase; phase.start();
        while (phase.elapsed() < timeoutMs && m_deadline.elapsed() < 15000) {
            if (stream && !sendDuePackets()) return false;
            if (m_useMvid && (!error.isEmpty() || !sendDueVideoPackets())) return false;
            refresh();
            if (condition()) return true;
            QTest::qWait(1);
        }
        return condition();
    }

    bool hasResult() const
    {
        const auto state = worker.snapshot();
        return state.result.valid && state.generation == settings.generation && state.run == pipeline.snapshot().runs;
    }

    void verifyResult()
    {
        const auto result = worker.snapshot();
        require(result.result.valid, result.error);
        require(m_submissions.contains(result.frame), "Result frame did not originate in this UDP/SRP session");
        const auto submitted = m_submissions[result.frame];
        require(result.generation == submitted.generation && result.run == submitted.run, "Inference identity changed across the seam");
        require(result.audioVideoSkewMs == submitted.audioVideoSkewMs, "Pairing skew was not preserved");
        require(result.ageMs >= submitted.ageMs && result.ageMs <= 500 && std::abs(result.audioVideoSkewMs) <= 100,
            "Result age/skew contract violated");
        require(result.result.rawOutput.size() == FusionModel::OutputAnchors * FusionModel::OutputFields,
            "Actual ONNX inference did not return the numeric output tensor");
        require(std::all_of(result.result.rawOutput.cbegin(), result.result.rawOutput.cend(), [](float value) { return std::isfinite(value); }),
            "Nonfinite neural output");
        require(submitted.columns == 72 && submitted.rows == 45 && submitted.heat.size() == 72 * 45,
            "Production SRP heat shape changed");
        require(*std::max_element(submitted.heat.cbegin(), submitted.heat.cend()) > 0,
            "Fixture produced no numerical SRP response");
        if (m_useMvid) {
            require(m_submittedVideo.contains(result.frame), "Neural result has no completed MVID frame provenance");
            const auto video = m_submittedVideo[result.frame];
            require(video.streamId == VideoStream && m_sentVideoEnds.contains(video.frameId),
                "Neural result used a wrong stream or an END-less frame");
            require(submitted.video == video.image.convertToFormat(QImage::Format_RGB888),
                "Paired RGB did not originate in the completed MVID frame");
            require(!videoReceiver.snapshot()["device_timestamps_used_for_pairing"].toBool(),
                "Opaque device ticks were used for host-time pairing");
        } else {
            require(submitted.video == m_image.convertToFormat(QImage::Format_RGB888), "Buffered pixels changed before inference");
        }
        require(pipeline.snapshot().invalid == 0 && pipeline.snapshot().queueDrops == 0 && pipeline.snapshot().discontinuities == 0,
            "Local test lost or malformed UDP packets");
    }

    void changeConfiguration()
    {
        ++settings.generation;
        settings.confidenceThreshold = settings.confidenceThreshold == .35 ? .36 : .35;
        pipeline.configure(settings);
        // Same explicit integration seam as MainWindow::resetFusion. The worker
        // does not magically observe Pipeline state without its owning caller.
        invalidate();
    }

    void invalidate()
    {
        worker.invalidate(settings.generation, pipeline.snapshot().runs);
        videoBuffer.clear(); m_submissions.clear(); m_submittedVideo.clear(); m_lastSubmitted = 0;
    }

private:
    static constexpr quint32 VideoStream = 421;

    void openVideo()
    {
        require(m_videoSender.bind(QHostAddress::LocalHost, 0), m_videoSender.errorString());
        QUdpSocket reservation;
        require(reservation.bind(QHostAddress::LocalHost, 0), reservation.errorString());
        m_videoPort = reservation.localPort(); reservation.close();
        MvidReceiverConfig config;
        config.bindAddress = QHostAddress::LocalHost; config.bindPort = m_videoPort;
        config.sourceAddress = QHostAddress::LocalHost; config.sourcePort = m_videoSender.localPort();
        config.monotonicNowNs = [this] { return pipeline.monotonicNowNs(); };
        QObject::connect(&videoReceiver, &MvidReceiver::frameReady, &videoReceiver, [this](const MvidFrame &frame) {
            if (frame.streamId != VideoStream || !m_sentVideoEnds.contains(frame.frameId)
                || frame.image.size() != m_image.size() || frame.firstArrivalNs < 0
                || frame.lastArrivalNs < frame.firstArrivalNs || frame.lastArrivalNs > pipeline.monotonicNowNs()
                || frame.timestampTicks != quint64(frame.frameId) * 987654321 || frame.timestampFrequencyHz != 0) {
                error = "MVID complete-frame identity, extent or clock contract changed"; return;
            }
            // The first RGB565 pixel independently tags each frame. The rest is
            // quantized synthetic RGB; it is not compared to the float golden.
            const quint16 tag = quint16(frame.frameId);
            const auto pixel = frame.image.pixel(0, 0);
            const int red = (tag >> 11) & 31, green = (tag >> 5) & 63, blue = tag & 31;
            if (qRed(pixel) != ((red << 3) | (red >> 2)) || qGreen(pixel) != ((green << 2) | (green >> 4))
                || qBlue(pixel) != ((blue << 3) | (blue >> 2))) {
                error = "MVID frame pixel tag does not match its header identity"; return;
            }
            ++completedVideo;
            m_completedVideo.insert(frame.frameId, frame);
            while (m_completedVideo.size() > 32) m_completedVideo.erase(m_completedVideo.begin());
            // Same production seam as MainWindow::acceptVideoFrame: complete
            // decoded pixels and last arrival on this Pipeline instance's clock.
            videoBuffer.append(frame.image, frame.lastArrivalNs);
        });
        QObject::connect(&videoReceiver, &MvidReceiver::errorOccurred, &videoReceiver,
            [this](const QString &message) { error = message; });
        require(videoReceiver.start(config, &error), error);
        const auto rgb = m_image.convertToFormat(QImage::Format_RGB888);
        m_videoPixels.resize(rgb.width() * rgb.height() * 2);
        for (int y = 0; y < rgb.height(); ++y) for (int x = 0; x < rgb.width(); ++x) {
            const auto *pixel = rgb.constScanLine(y) + x * 3;
            const quint16 value = quint16((quint16(pixel[0] >> 3) << 11)
                | (quint16(pixel[1] >> 2) << 5) | quint16(pixel[2] >> 3));
            qToBigEndian(value, m_videoPixels.data() + (y * rgb.width() + x) * 2);
        }
        m_videoOffset = int(m_videoPixels.size());
    }

    bool sendDueVideoPackets()
    {
        if (!videoStreaming || !m_pacing.isValid()) return true;
        if (m_videoOffset == m_videoPixels.size()) {
            if (m_pacing.elapsed() - m_lastVideoSendMs < 33) return true;
            ++m_videoFrame; m_videoOffset = 0; m_lastVideoSendMs = m_pacing.elapsed();
            m_dropCurrentVideoEnd = withholdVideoEnd;
            qToBigEndian(quint16(m_videoFrame), m_videoPixels.data());
        }
        // At most 16 video chunks per event-loop iteration. Audio remains paced
        // independently at 16 kpackets/s, with unchanged zero-loss assertions.
        for (int count = 0; count < 16 && m_videoOffset < m_videoPixels.size(); ++count) {
            const int size = std::min(1152, int(m_videoPixels.size()) - m_videoOffset);
            const bool end = m_videoOffset + size == m_videoPixels.size();
            QByteArray bytes(48, 0);
            bytes.replace(0, 4, "MV01"); bytes[4] = 1; bytes[5] = 48; bytes[6] = 1;
            bytes[7] = char((m_videoOffset == 0 ? 1 : 0) | (end ? 2 : 0));
            qToBigEndian(VideoStream, bytes.data() + 8); qToBigEndian(m_videoFrame, bytes.data() + 12);
            qToBigEndian<quint64>(quint64(m_videoFrame) * 987654321, bytes.data() + 16);
            qToBigEndian<quint16>(quint16(m_image.width()), bytes.data() + 24);
            qToBigEndian<quint16>(quint16(m_image.height()), bytes.data() + 26);
            qToBigEndian<quint16>(quint16(m_image.width() * 2), bytes.data() + 28);
            qToBigEndian<quint16>(quint16(size), bytes.data() + 30);
            qToBigEndian<quint32>(quint32(m_videoOffset), bytes.data() + 32);
            qToBigEndian<quint32>(quint32(m_videoPixels.size()), bytes.data() + 36);
            bytes.append(m_videoPixels.mid(m_videoOffset, size));
            m_videoOffset += size;
            if (end && m_dropCurrentVideoEnd) { ++omittedVideoEnds; continue; }
            if (m_videoSender.writeDatagram(bytes, QHostAddress::LocalHost, m_videoPort) != bytes.size()) {
                error = m_videoSender.errorString(); return false;
            }
            if (end) m_sentVideoEnds.insert(m_videoFrame);
        }
        return true;
    }

    bool sendDuePackets()
    {
        if (!m_pacing.isValid()) return true;
        const quint64 due = quint64(m_pacing.nsecsElapsed() / 62500); // 16000 packets/s, 48000 frames/s.
        while (m_sent < due) {
            auto bytes = m_payloads[m_sent % 2048];
            qToBigEndian(m_sent, bytes.data() + 16);
            qToBigEndian(epoch, bytes.data() + 24); qToBigEndian(flags, bytes.data() + 28);
            for (int r = 0; r < 3; ++r) qToBigEndian(m_sent * 3 + quint64(r), bytes.data() + 32 + r * 392);
            if (clippedChannel >= 0) for (int r = 0; r < 3; ++r) {
                char *sample = bytes.data() + 40 + r * 392 + clippedChannel * 3;
                sample[0] = char(0xff); sample[1] = char(0xff); sample[2] = 0x7f;
            }
            if (m_sender.writeDatagram(bytes, QHostAddress::LocalHost, m_port) != bytes.size()) {
                error = m_sender.errorString(); return false;
            }
            ++m_sent;
        }
        return true;
    }

    void refresh()
    {
        const auto audio = pipeline.snapshot();
        auto neural = worker.snapshot();
        if (neural.generation != settings.generation || neural.run != audio.runs) {
            invalidate(); neural = worker.snapshot();
        }
        const auto now = pipeline.monotonicNowNs();
        if (!m_useMvid && now - m_lastVideoNs >= 16000000) {
            videoBuffer.append(m_image, now); m_lastVideoNs = now;
        }
        if (!audio.listening || audio.flags & 0x10 || audio.acousticFaultFlags() || audio.lastPacketAgeMs < 0
            || audio.lastPacketAgeMs >= 500 || audio.localization.heat.isEmpty()) {
            if (neural.result.valid || neural.busy || neural.queued) invalidate();
            return;
        }
        if (!neural.ready || audio.localization.generation != settings.generation || audio.localization.run != audio.runs
            || audio.localization.lastFrame == m_lastSubmitted) return;
        const auto paired = videoBuffer.nearest(audio.localization.observationTimeNs, now);
        if (!paired.error.isEmpty()) return;
        MvidFrame pairedMvid;
        if (m_useMvid) {
            const auto matched = std::find_if(m_completedVideo.cbegin(), m_completedVideo.cend(),
                [&](const MvidFrame &frame) { return frame.image == paired.image; });
            require(matched != m_completedVideo.cend(), "Paired image did not pass through MvidReceiver");
            pairedMvid = *matched;
        }
        FusionPacket packet;
        packet.video = paired.image; packet.heat = audio.localization.heat;
        packet.columns = audio.localization.columns; packet.rows = audio.localization.rows;
        packet.camera = settings.camera; packet.generation = settings.generation;
        packet.run = audio.runs; packet.frame = audio.localization.lastFrame;
        packet.ageMs = qint64(std::ceil(paired.ageMs));
        packet.audioVideoSkewMs = qint64(std::copysign(std::ceil(std::abs(paired.skewMs)), paired.skewMs));
        if (worker.submit(packet)) {
            m_lastSubmitted = packet.frame;
            m_submissions.insert(packet.frame, packet);
            if (m_useMvid) m_submittedVideo.insert(packet.frame, pairedMvid);
            while (m_submissions.size() > 32) m_submissions.erase(m_submissions.begin());
            while (m_submittedVideo.size() > 32) m_submittedVideo.erase(m_submittedVideo.begin());
        }
    }

    QElapsedTimer &m_deadline;
    QElapsedTimer m_pacing;
    QUdpSocket m_sender;
    quint16 m_port = 0;
    QVector<QByteArray> m_payloads;
    QImage m_image;
    quint64 m_sent = 0;
    quint64 m_lastSubmitted = 0;
    qint64 m_lastVideoNs = -16000000;
    QMap<quint64, FusionPacket> m_submissions;
    bool m_useMvid = false;
    QUdpSocket m_videoSender;
    quint16 m_videoPort = 0;
    QByteArray m_videoPixels;
    int m_videoOffset = 0;
    quint32 m_videoFrame = 0;
    qint64 m_lastVideoSendMs = -33;
    bool m_dropCurrentVideoEnd = true;
    QSet<quint32> m_sentVideoEnds;
    QMap<quint32, MvidFrame> m_completedVideo;
    QMap<quint64, MvidFrame> m_submittedVideo;
};
}

class FusionPipelineTest : public QObject
{
    Q_OBJECT
private slots:
    void realMvidAndAudioUdpEnterProductionPairingAndOrt()
    {
        const auto fixtures = qEnvironmentVariable("M128_FUSION_PIPELINE_FIXTURES");
        const auto model = qEnvironmentVariable("M128_FUSION_MODEL_DIR");
        const auto runtime = qEnvironmentVariable("M128_ONNXRUNTIME");
        if (fixtures.isEmpty() || model.isEmpty() || runtime.isEmpty()) {
            if (qEnvironmentVariableIntValue("M128_REQUIRE_FUSION_RUNTIME"))
                QFAIL("Actual model/runtime and M128_FUSION_PIPELINE_FIXTURES are mandatory for this run");
            QSKIP("Set actual runtime and synthetic fixtures for dual-UDP MVID/audio fusion testing");
        }
        QElapsedTimer deadline; deadline.start();
        try {
            LocalFusionStream stream(deadline);
            stream.open(QDir(fixtures).filePath("val-000001"), model, runtime, true);
            require(stream.waitUntil([&] {
                return stream.omittedVideoEnds > 0 && !stream.pipeline.snapshot().localization.heat.isEmpty();
            }, 1500), "No audio SRP alongside deliberately incomplete MVID frame: " + stream.error);
            require(stream.completedVideo == 0 && stream.worker.snapshot().submitted == 0 && !stream.hasResult(),
                "Incomplete MVID frame entered production pairing or inference");

            stream.withholdVideoEnd = false;
            require(stream.waitUntil([&] { return stream.hasResult(); }, 1500),
                "No dual-UDP MVID/audio SRP/ORT result after complete-frame recovery: " + stream.error);
            stream.verifyResult();
            require(stream.completedVideo > 0 && stream.pipeline.snapshot().valid > 0,
                "Both UDP receivers must contribute to the result");
            stream.changeConfiguration();
            require(!stream.worker.snapshot().result.valid && stream.pipeline.snapshot().localization.heat.isEmpty(),
                "Configuration change retained a result paired from the preceding generation");
            require(stream.waitUntil([&] { return stream.hasResult(); }, 1500),
                "MVID/audio fusion did not recover after configuration invalidation: " + stream.error);
            stream.verifyResult();

            const auto beforePause = stream.pipeline.snapshot().valid;
            stream.videoStreaming = false;
            require(stream.waitUntil([&] {
                return !stream.worker.snapshot().result.valid
                    && !stream.videoReceiver.snapshot()["last_frame_is_current"].toBool();
            }, 1200), "Stopped video retained a stale neural result while audio continued");
            require(stream.pipeline.snapshot().valid > beforePause && !stream.pipeline.snapshot().localization.heat.isEmpty(),
                "Stopping video also stopped the independent audio/SRP path");
            stream.videoStreaming = true;
            require(stream.waitUntil([&] { return stream.hasResult(); }, 1500),
                "Dual-UDP fusion did not recover after resumed MVID: " + stream.error);
            stream.verifyResult();
            const auto video = stream.videoReceiver.snapshot();
            for (const char *key : {"malformed_datagrams", "source_filtered_datagrams", "oversized_datagrams"})
                require(video[QString::fromLatin1(key)].toString().toULongLong() == 0,
                    QString("Unexpected video transport failure: %1").arg(QString::fromLatin1(key)));
            require(video["frames_dropped"].toString().toULongLong() > 0,
                "Deliberately END-less video frame was not recorded as dropped");
            stream.videoReceiver.stop(); stream.pipeline.stop(); stream.invalidate();
            require(!stream.hasResult() && !stream.videoReceiver.isActive(), "Stopped AV receivers retained a fusion result");
            stream.worker.shutdown(); require(stream.worker.waitForStopped(1000), "Dual-UDP fusion worker did not stop");
            require(deadline.elapsed() < 15000, "Dual-UDP structural test exceeded its 15 s deadline");
            qInfo() << "MVID complete frames" << stream.completedVideo << "deliberately omitted ENDs" << stream.omittedVideoEnds
                    << "M128 UDP + MVID UDP -> production SRP/FusionVideoBuffer -> real ORT passed; synthetic geometry/RGB, not hardware calibration or accuracy";
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void realUdpSrpRgbAndOrtKeepIdentityAndInvalidate()
    {
        const auto fixtures = qEnvironmentVariable("M128_FUSION_PIPELINE_FIXTURES");
        const auto model = qEnvironmentVariable("M128_FUSION_MODEL_DIR");
        const auto runtime = qEnvironmentVariable("M128_ONNXRUNTIME");
        if (fixtures.isEmpty() || model.isEmpty() || runtime.isEmpty()) {
            if (qEnvironmentVariableIntValue("M128_REQUIRE_FUSION_RUNTIME"))
                QFAIL("Actual model/runtime and M128_FUSION_PIPELINE_FIXTURES are mandatory for this run");
            QSKIP("Set model/runtime and generated validation fixture paths for local UDP-to-ORT structural testing");
        }
        QElapsedTimer deadline; deadline.start();
        try {
            for (const QString &name : {QString("val-000001"), QString("val-000002")}) {
                LocalFusionStream stream(deadline);
                stream.open(QDir(fixtures).filePath(name), model, runtime);
                require(stream.waitUntil([&] { return stream.hasResult(); }, 1500), "No first real UDP/SRP/ORT result: " + stream.error);
                stream.verifyResult();
                stream.changeConfiguration();
                require(stream.pipeline.snapshot().localization.heat.isEmpty() && !stream.worker.snapshot().result.valid,
                    "Configuration change retained old acoustic/neural output");
                require(stream.waitUntil([&] { return stream.hasResult(); }, 1500), "No result for the updated configuration");
                stream.verifyResult();
                // A masked faulty input must reach real SRP + ONNX despite the
                // device's sticky saturation flag. Reuse an existing exclusion
                // where possible, so the test stays within the mask-count domain.
                const auto excluded = std::find(stream.settings.disabledChannels.cbegin(), stream.settings.disabledChannels.cend(), true);
                const int channel = excluded == stream.settings.disabledChannels.cend() ? 0
                    : int(excluded - stream.settings.disabledChannels.cbegin());
                stream.clippedChannel = channel; stream.flags = 1;
                stream.settings.disabledChannels[channel] = true; stream.changeConfiguration();
                require(stream.waitUntil([&] { return stream.hasResult() && stream.pipeline.snapshot().clippedChannels[channel]; }, 1500),
                    "Masked channel saturation blocked real fusion output");
                stream.verifyResult();
                const auto run = stream.pipeline.snapshot().runs;
                stream.settings.disabledChannels[channel] = false; stream.changeConfiguration();
                require(stream.waitUntil([&] { return stream.pipeline.snapshot().acousticFaultFlags() == 1
                    && stream.pipeline.snapshot().localization.heat.isEmpty() && !stream.worker.snapshot().result.valid; }, 600),
                    "Unmasking a saturated channel retained acoustic/neural output");
                stream.settings.disabledChannels[channel] = true; stream.changeConfiguration();
                require(stream.waitUntil([&] { return stream.hasResult(); }, 1500), "Masking did not recover fusion in the same epoch");
                require(stream.pipeline.snapshot().runs == run && stream.pipeline.snapshot().latchedFlags == 1,
                    "Mask recovery lost session fault evidence");
                stream.verifyResult();
                stream.flags = 4;
                require(stream.waitUntil([&] { return stream.pipeline.snapshot().latchedFlags != 0
                    && stream.pipeline.snapshot().localization.heat.isEmpty() && !stream.worker.snapshot().result.valid; }, 600),
                    "Quality fault did not clear the pipeline/fusion result");
                stream.flags = 0; stream.clippedChannel = -1;
                // A new epoch is the explicit clean-session boundary; no stale
                // pre-fault result is allowed to revive under the new run ID.
                ++stream.epoch;
                require(stream.waitUntil([&] { return stream.hasResult(); }, 1500), "No clean-epoch result after the fault");
                stream.verifyResult();
                require(stream.waitUntil([&] { return stream.pipeline.snapshot().localization.heat.isEmpty()
                    && !stream.worker.snapshot().result.valid; }, 2200, false),
                    "Stopping UDP while simulated video continues retained old results");
                stream.pipeline.stop(); stream.invalidate();
                require(!stream.pipeline.snapshot().listening && stream.pipeline.snapshot().localization.heat.isEmpty()
                    && !stream.worker.snapshot().result.valid, "Stopped acquisition retained output");
                stream.worker.shutdown();
                require(stream.worker.waitForStopped(1000), "Fusion worker did not stop");
                qInfo() << name << "local UDP -> production SRP -> paired simulated RGB -> real ORT passed; not an accuracy metric";
            }
            require(deadline.elapsed() < 15000, "Two-scene structural test exceeded the 15 s deadline");
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }
};

int main(int argc, char **argv)
{
    Q_INIT_RESOURCE(reference);
    QCoreApplication app(argc, argv);
    FusionPipelineTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "test_fusionpipeline.moc"
