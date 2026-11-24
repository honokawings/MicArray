#include "mvidreceiver.h"
#include "pipeline.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QSet>
#include <QTest>
#include <QUdpSocket>
#include <QtEndian>

#include <algorithm>
#include <functional>

using namespace MicArray;
using namespace MicArray::Array128;

namespace {
constexpr int VideoWidth = 160;
constexpr int VideoHeight = 120;
constexpr quint32 VideoStream = 77;

quint64 count(const QJsonObject &object, const char *key)
{
    return object[QString::fromLatin1(key)].toString().toULongLong();
}

QByteArray audioPacket(quint64 sequence, quint32 epoch = 1)
{
    static const QByteArray reference = selftestReference();
    QByteArray bytes(DatagramBytes, 0);
    bytes.replace(0, 8, QByteArray::fromHex("4d31323801200180"));
    qToBigEndian<quint32>(SampleRate, bytes.data() + 8);
    qToBigEndian<quint16>(3, bytes.data() + 12);
    qToBigEndian<quint16>(392, bytes.data() + 14);
    qToBigEndian(sequence, bytes.data() + 16);
    qToBigEndian(epoch, bytes.data() + 24);
    qToBigEndian<quint32>(0x10, bytes.data() + 28);
    for (int r = 0; r < 3; ++r)
    {
        const quint64 frame = 96 + 3 * sequence + quint64(r);
        qToBigEndian(frame, bytes.data() + 32 + r * 392);
        bytes.replace(40 + r * 392, PcmFrameBytes,
                      reference.mid(int(frame % 16) * PcmFrameBytes, PcmFrameBytes));
    }
    return bytes;
}

quint16 pattern(int x, int y, quint32 frame)
{
    return quint16((((quint32(x) + frame) & 31) << 11)
        | (((quint32(y) + frame) & 63) << 5) | ((quint32(x ^ y) ^ frame) & 31));
}

QVector<QByteArray> videoPackets(quint32 frame)
{
    // Independent test encoder from the documented header, not the decoder.
    // These deterministic pixels are a software pattern, not camera imagery.
    QByteArray pixels(VideoWidth * VideoHeight * 2, 0);
    for (int y = 0; y < VideoHeight; ++y)
        for (int x = 0; x < VideoWidth; ++x)
            qToBigEndian(pattern(x, y, frame), pixels.data() + (y * VideoWidth + x) * 2);
    QVector<QByteArray> packets;
    for (int offset = 0; offset < pixels.size(); offset += 1152)
    {
        const int length = std::min(1152, int(pixels.size()) - offset);
        QByteArray bytes(48, 0);
        bytes.replace(0, 4, "MV01");
        bytes[4] = 1; bytes[5] = 48; bytes[6] = 1;
        bytes[7] = char((offset == 0 ? 1 : 0) | (offset + length == pixels.size() ? 2 : 0));
        qToBigEndian(VideoStream, bytes.data() + 8);
        qToBigEndian(frame, bytes.data() + 12);
        qToBigEndian<quint64>(quint64(frame) * 1000, bytes.data() + 16);
        qToBigEndian<quint16>(VideoWidth, bytes.data() + 24);
        qToBigEndian<quint16>(VideoHeight, bytes.data() + 26);
        qToBigEndian<quint16>(VideoWidth * 2, bytes.data() + 28);
        qToBigEndian<quint16>(quint16(length), bytes.data() + 30);
        qToBigEndian<quint32>(quint32(offset), bytes.data() + 32);
        qToBigEndian<quint32>(quint32(pixels.size()), bytes.data() + 36);
        // Unknown device tick frequency deliberately stays zero. Host timestamps
        // in the receiver use this Pipeline instance's clock, not these ticks.
        bytes.append(pixels.mid(offset, length));
        packets.append(bytes);
    }
    return packets;
}

QString imageError(const MvidFrame &frame)
{
    if (frame.image.size() != QSize(VideoWidth, VideoHeight)) return "Wrong reconstructed size";
    if (frame.streamId != VideoStream || frame.timestampTicks != quint64(frame.frameId) * 1000
        || frame.timestampFrequencyHz != 0) return "Changed video identity or device ticks";
    if (frame.firstArrivalNs < 0 || frame.lastArrivalNs < frame.firstArrivalNs)
        return "Invalid host arrival interval";
    for (int y = 0; y < VideoHeight; ++y)
        for (int x = 0; x < VideoWidth; ++x)
        {
            const quint16 expected = pattern(x, y, frame.frameId);
            const auto actual = frame.image.pixel(x, y);
            const int red = (expected >> 11) & 31;
            const int green = (expected >> 5) & 63;
            const int blue = expected & 31;
            if (qRed(actual) != ((red << 3) | (red >> 2))
                || qGreen(actual) != ((green << 2) | (green >> 4))
                || qBlue(actual) != ((blue << 3) | (blue >> 2)))
                return QString("Pixel mismatch at %1,%2 frame %3").arg(x).arg(y).arg(frame.frameId);
        }
    return {};
}

bool waitUntil(const std::function<bool()> &condition, int milliseconds)
{
    QElapsedTimer timer; timer.start();
    while (!condition() && timer.elapsed() < milliseconds) QTest::qWait(1);
    return condition();
}

class Streams
{
public:
    Pipeline audio;
    MvidReceiver video;
    QUdpSocket audioSender, videoSender, foreignSender;
    quint16 audioPort = 0, videoPort = 0;
    QVector<quint32> completeFrames;
    QString error;

    bool open()
    {
        if (!audioSender.bind(QHostAddress::LocalHost, 0)
            || !videoSender.bind(QHostAddress::LocalHost, 0)
            || !foreignSender.bind(QHostAddress::LocalHost, 0))
        {
            error = "Unable to bind loopback senders";
            return false;
        }
        QUdpSocket audioReservation, videoReservation;
        if (!audioReservation.bind(QHostAddress::LocalHost, 0)
            || !videoReservation.bind(QHostAddress::LocalHost, 0))
        {
            error = "Unable to reserve distinct loopback receive ports";
            return false;
        }
        audioPort = audioReservation.localPort();
        videoPort = videoReservation.localPort();
        audioReservation.close(); videoReservation.close();

        ProcessingSettings processing;
        processing.generation = 1;
        processing.localization = true;
        processing.gridColumns = 18; processing.gridRows = 12;
        processing.camera = {0, 0, 90, 60, 0};
        processing.soundSpeed = 343; // Explicit synthetic test parameter.
        processing.geometry.name = "Synthetic rectangular test geometry; not physical hardware";
        for (int channel = 0; channel < Channels; ++channel)
            processing.geometry.microphones.append({(channel % 16 - 7.5) * .01,
                                                     (channel / 16 - 3.5) * .01, 0});
        audio.configure(processing);
        audio.start({"127.0.0.1", audioPort, "127.0.0.1", audioSender.localPort()});
        if (!waitUntil([this] { return audio.snapshot().listening || audio.snapshot().receiverFailed; }, 3000)
            || !audio.snapshot().listening)
        {
            error = "Audio receiver failed: " + audio.snapshot().error;
            return false;
        }
        MvidReceiverConfig config;
        config.bindAddress = QHostAddress::LocalHost; config.bindPort = videoPort;
        config.sourceAddress = QHostAddress::LocalHost; config.sourcePort = videoSender.localPort();
        config.frameTimeoutMs = 500;
        config.monotonicNowNs = [this] { return audio.monotonicNowNs(); };
        QObject::connect(&video, &MvidReceiver::frameReady, &video, [this](const MvidFrame &frame)
        {
            const auto validation = imageError(frame);
            if (error.isEmpty() && !validation.isEmpty()) error = validation;
            completeFrames.append(frame.frameId);
        });
        return video.start(config, &error);
    }

    bool sendAudio(quint64 sequence, quint32 epoch = 1)
    {
        return send(audioSender, audioPacket(sequence, epoch), audioPort);
    }

    bool sendVideo(quint32 frame, int defect = 0)
    {
        auto packets = videoPackets(frame);
        if (defect == 2) std::swap(packets[1], packets[2]);
        for (int index = 0; index < packets.size(); ++index)
        {
            if (defect == 1 && index == 1) continue; // Lost middle packet.
            if (defect == 4 && index + 1 == packets.size()) continue; // Lost END.
            if (!send(videoSender, packets[index], videoPort)) return false;
            if (defect == 3 && index == 1 && !send(videoSender, packets[index], videoPort)) return false;
        }
        return true;
    }

    bool send(QUdpSocket &sender, const QByteArray &bytes, quint16 destination)
    {
        if (sender.writeDatagram(bytes, QHostAddress::LocalHost, destination) != bytes.size())
        {
            error = sender.errorString();
            return false;
        }
        return true;
    }

    ~Streams() { video.stop(); audio.stop(); }
};
}

class AvTransportTest final : public QObject
{
    Q_OBJECT
private slots:
    void nominalAudioWithDamagedVideoStaysContinuousAndSelftestIsolated()
    {
        Streams streams;
        QVERIFY2(streams.open(), qPrintable(streams.error));
        constexpr quint64 AudioPackets = 48000;
        constexpr quint32 VideoFrames = 45;
        const QSet<quint32> rejectedFrames {5, 10, 15, 20};
        quint64 sentAudio = 0;
        quint32 sentVideo = 0;
        QElapsedTimer pacing; pacing.start();
        while ((sentAudio < AudioPackets || sentVideo < VideoFrames) && pacing.elapsed() < 10000)
        {
            const quint64 dueAudio = std::min(AudioPackets, quint64(pacing.nsecsElapsed() / 62500) + 1);
            // Bounded bursts preserve responsiveness even if a slow test host
            // temporarily falls behind the nominal 16,000 packet/s schedule.
            const quint64 burstEnd = std::min(dueAudio, sentAudio + 256);
            while (sentAudio < burstEnd)
            {
                QVERIFY2(streams.sendAudio(sentAudio), qPrintable(streams.error));
                ++sentAudio;
            }
            const quint32 dueVideo = std::min(VideoFrames, quint32(pacing.nsecsElapsed() * 15 / 1000000000) + 1);
            while (sentVideo < dueVideo)
            {
                const int defect = sentVideo == 5 ? 1 : sentVideo == 10 ? 2 : sentVideo == 15 ? 3 : sentVideo == 20 ? 4 : 0;
                QVERIFY2(streams.sendVideo(sentVideo, defect), qPrintable(streams.error));
                ++sentVideo;
            }
            QTest::qWait(1);
        }
        QCOMPARE(sentAudio, AudioPackets); QCOMPARE(sentVideo, VideoFrames);
        const qint64 sendElapsedMs = pacing.elapsed();
        QVERIFY2(waitUntil([&] { return streams.audio.snapshot().valid == AudioPackets
            && streams.completeFrames.size() == VideoFrames - rejectedFrames.size(); }, 3000),
            "Combined loopback stream lost expected audio or complete video");
        QVERIFY2(streams.error.isEmpty(), qPrintable(streams.error));
        for (quint32 frame = 0; frame < VideoFrames; ++frame)
            QCOMPARE(streams.completeFrames.contains(frame), !rejectedFrames.contains(frame));
        // Check the live pipeline before stop() clears any processing output:
        // localization was explicitly enabled with a valid synthetic geometry,
        // so an empty result here exercises BIST isolation, not missing setup.
        const auto liveAudio = streams.audio.snapshot();
        QVERIFY(liveAudio.listening); QVERIFY(liveAudio.flags & 0x10);
        QVERIFY(liveAudio.localization.heat.isEmpty()); QVERIFY(!liveAudio.localization.trusted);
        streams.audio.stop(); // Flush the final audit, after the receiver drained.
        const auto audio = streams.audio.snapshot();
        const auto video = streams.video.snapshot();
        QCOMPARE(audio.valid, AudioPackets);
        QCOMPARE(audio.invalid, quint64(0)); QCOMPARE(audio.queueDrops, quint64(0));
        QCOMPARE(audio.discontinuities, quint64(0)); QCOMPARE(audio.staleEpochPackets, quint64(0));
        QCOMPARE(audio.selftest.frames, AudioPackets * 3);
        QCOMPARE(audio.selftest.mismatchingSamples, quint64(0));
        QCOMPARE(audio.selftest.continuityErrors, quint64(0));
        QVERIFY(!audio.selftest.hostLoss);
        QCOMPARE(audio.selftest.status(), QStringLiteral("PASS（PC 数字链路，不代表声学验收）"));
        QVERIFY(audio.flags & 0x10);
        QVERIFY(audio.localization.heat.isEmpty()); QVERIFY(!audio.localization.trusted);
        QCOMPARE(count(video, "frames_completed"), quint64(VideoFrames - rejectedFrames.size()));
        QCOMPARE(count(video, "frames_dropped"), quint64(rejectedFrames.size()));
        QCOMPARE(count(video, "malformed_datagrams"), quint64(0));
        QVERIFY(!video["incomplete_frame"].toBool());
        QVERIFY(!video["hardware_validated"].toBool());
        QVERIFY(!video["device_timestamps_used_for_pairing"].toBool());
        qInfo().noquote() << QJsonDocument(QJsonObject {{"scope", "synthetic loopback transport only"},
            {"audio_packets", QString::number(audio.valid)}, {"audio_selftest_frames", QString::number(audio.selftest.frames)},
            {"video_frames_completed", QString::number(count(video, "frames_completed"))},
            {"video_frames_intentionally_dropped", int(rejectedFrames.size())},
            {"send_elapsed_ms", double(sendElapsedMs)}, {"hardware_validated", false}}).toJson(QJsonDocument::Compact);
    }

    void audioDiscontinuityAndSourceFilteringDoNotCorruptVideo()
    {
        Streams streams;
        QVERIFY2(streams.open(), qPrintable(streams.error));
        QVERIFY(streams.sendAudio(0)); QVERIFY(streams.sendAudio(2)); // Intentional gap.
        QVERIFY(streams.sendVideo(0));
        QVERIFY(waitUntil([&] { return streams.audio.snapshot().valid == 2 && streams.completeFrames.size() == 1; }, 2000));
        // Wrong ports on the same host must be rejected independently, even
        // when packet formats and all content are otherwise well formed.
        QVERIFY(streams.send(streams.foreignSender, audioPacket(3), streams.audioPort));
        for (const auto &packet : videoPackets(99)) QVERIFY(streams.send(streams.foreignSender, packet, streams.videoPort));
        QVERIFY(streams.sendAudio(0, 2)); // New audio epoch, same healthy video stream.
        QVERIFY(streams.sendVideo(1));
        QVERIFY(waitUntil([&] { return streams.audio.snapshot().valid == 3 && streams.completeFrames.size() == 2
            && streams.audio.snapshot().rejectedSource == 1; }, 2000));
        streams.audio.stop();
        const auto audio = streams.audio.snapshot();
        const auto video = streams.video.snapshot();
        QVERIFY2(streams.error.isEmpty(), qPrintable(streams.error));
        QCOMPARE(audio.invalid, quint64(0)); QCOMPARE(audio.queueDrops, quint64(0));
        QVERIFY(audio.discontinuities > 0); QCOMPARE(audio.epoch, quint32(2)); QVERIFY(audio.runs >= 2);
        QCOMPARE(audio.rejectedSource, quint64(1));
        QVERIFY(audio.localization.heat.isEmpty());
        QCOMPARE(streams.completeFrames, QVector<quint32>({0, 1}));
        QCOMPARE(count(video, "source_filtered_datagrams"), quint64(videoPackets(99).size()));
        QCOMPARE(count(video, "frames_dropped"), quint64(0));
        QCOMPARE(count(video, "frames_completed"), quint64(2));
    }
};

QTEST_GUILESS_MAIN(AvTransportTest)
#include "test_avtransport.moc"
