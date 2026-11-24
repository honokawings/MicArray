#include "mvidprotocol.h"
#include "mvidreceiver.h"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTest>
#include <QtEndian>

using namespace MicArray::Array128;

namespace {

template<typename T>
void put(QByteArray &bytes, int offset, T value)
{
    qToBigEndian<T>(value, reinterpret_cast<uchar *>(bytes.data() + offset));
}

// Test vectors are deliberately encoded independently of the production
// decoder; the RTL fixture test below does not use this builder at all.
QByteArray packet(const QByteArray &pixels, int width, int height, quint32 offset,
                  int count, quint32 stream = 11, quint32 frame = 4,
                  quint64 ticks = 0x1000000000000001ULL, quint32 frequency = 0)
{
    QByteArray bytes(MvidHeaderBytes, 0);
    bytes.replace(0, 4, "MV01");
    bytes[4] = 1;
    bytes[5] = 48;
    bytes[6] = 1;
    bytes[7] = char((offset == 0 ? 1 : 0) | (offset + count == quint32(pixels.size()) ? 2 : 0));
    put<quint32>(bytes, 8, stream);
    put<quint32>(bytes, 12, frame);
    put<quint64>(bytes, 16, ticks);
    put<quint16>(bytes, 24, quint16(width));
    put<quint16>(bytes, 26, quint16(height));
    put<quint16>(bytes, 28, quint16(width * 2));
    put<quint16>(bytes, 30, quint16(count));
    put<quint32>(bytes, 32, offset);
    put<quint32>(bytes, 36, quint32(pixels.size()));
    put<quint32>(bytes, 40, frequency);
    bytes.append(pixels.mid(offset, count));
    return bytes;
}

QByteArray colors()
{
    return QByteArray::fromHex("f80007e0001fffff");
}

quint64 counter(const QJsonObject &object, const char *key)
{
    return object[QLatin1String(key)].toString().toULongLong();
}

quint16 freePort()
{
    QUdpSocket socket;
    if (!socket.bind(QHostAddress::LocalHost, 0)) return 0;
    return socket.localPort();
}

void verifyPixels(const MvidFrame &frame, const QByteArray &pixels)
{
    QCOMPARE(pixels.size(), frame.image.width() * frame.image.height() * 2);
    for (int y = 0; y < frame.image.height(); ++y)
    {
        for (int x = 0; x < frame.image.width(); ++x)
        {
            const auto *data = reinterpret_cast<const uchar *>(pixels.constData() + 2 * (y * frame.image.width() + x));
            const quint16 value = quint16(data[0]) * 256U + data[1];
            const int r = (value >> 11) & 31;
            const int g = (value >> 5) & 63;
            const int b = value & 31;
            QCOMPARE(frame.image.pixelColor(x, y), QColor((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)));
        }
    }
}

} // namespace

class TestMvid final : public QObject
{
    Q_OBJECT
private slots:
    void singlePacketColorsAndOpaqueTicks()
    {
        MvidAssembler assembler;
        const auto output = assembler.ingest(packet(colors(), 2, 2, 0, 8), 100);
        QVERIFY(output);
        QCOMPARE(output->streamId, 11U);
        QCOMPARE(output->frameId, 4U);
        QCOMPARE(output->timestampTicks, 0x1000000000000001ULL);
        QCOMPARE(output->timestampFrequencyHz, 0U);
        QCOMPARE(output->firstArrivalNs, 100);
        QCOMPARE(output->lastArrivalNs, 100);
        QCOMPARE(output->json()["timestamp_ticks"].toString(), QStringLiteral("1152921504606846977"));
        QVERIFY(!output->json()["audio_video_hardware_sync_verified"].toBool());
        QVERIFY(!assembler.snapshot()["device_timestamps_used_for_pairing"].toBool());
        verifyPixels(*output, colors());
        QVERIFY(!assembler.hasIncompleteFrame());
        QCOMPARE(counter(assembler.snapshot(), "frames_completed"), 1ULL);
    }

    void multiPacketFrameAndMaximumPayload()
    {
        QByteArray pixels(2560, 0);
        for (int i = 0; i < pixels.size(); ++i) pixels[i] = char(i * 13);
        MvidAssembler assembler;
        QVERIFY(!assembler.ingest(packet(pixels, 320, 4, 0, 1152), 100));
        QVERIFY(!assembler.ingest(packet(pixels, 320, 4, 1152, 1152), 200));
        const auto frame = assembler.ingest(packet(pixels, 320, 4, 2304, 256), 300);
        QVERIFY(frame);
        QCOMPARE(frame->firstArrivalNs, 100);
        QCOMPARE(frame->lastArrivalNs, 300);
        verifyPixels(*frame, pixels);
        QCOMPARE(assembler.snapshot()["buffer_bytes"].toDouble(), 0.0);
    }

    void malformedHeader_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        const QByteArray valid = packet(colors(), 2, 2, 0, 8);
        const auto byte = [&](const char *name, int at, char value)
        {
            QByteArray corrupt = valid;
            corrupt[at] = value;
            QTest::newRow(name) << corrupt;
        };
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("truncated-header") << valid.first(47);
        QTest::newRow("truncated-payload") << valid.first(55);
        QTest::newRow("extra-byte") << (valid + 'x');
        QTest::newRow("oversized") << QByteArray(1201, 'x');
        byte("magic", 0, 'X');
        byte("version", 4, 2);
        byte("header-length", 5, 49);
        byte("pixel-format", 6, 2);
        byte("flags-reserved", 7, 7);
        byte("start-missing", 7, 2);
        byte("end-missing", 7, 1);
        byte("reserved-word", 47, 1);
        byte("width-zero", 25, 0);
        byte("height-zero", 27, 0);
        byte("stride", 29, 3);
        byte("payload-zero", 31, 0);
        byte("payload-odd", 31, 7);
        byte("offset-odd", 35, 1);
        byte("offset-outside", 35, 8);
        byte("frame-size", 39, 6);
        QByteArray huge = valid;
        put<quint16>(huge, 24, 4097);
        QTest::newRow("dimension-too-large") << huge;
        QByteArray wrap = valid;
        put<quint32>(wrap, 32, 0xfffffffeU);
        QTest::newRow("offset-overflow") << wrap;
    }

    void malformedHeader()
    {
        QFETCH(QByteArray, bytes);
        QString error;
        QVERIFY(!decodeMvidDatagram(bytes, &error));
        QVERIFY(!error.isEmpty());
        MvidAssembler assembler;
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 2), 0));
        QVERIFY(!assembler.ingest(bytes, 1));
        QVERIFY(!assembler.hasIncompleteFrame());
        QCOMPARE(counter(assembler.snapshot(), "malformed_datagrams"), 1ULL);
        QCOMPARE(counter(assembler.snapshot(), "frames_dropped"), 1ULL);
    }

    void droppedPacketCannotCreateImage()
    {
        MvidAssembler assembler;
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 2), 0));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 4, 4), 1));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 2, 2), 2));
        QVERIFY(!assembler.hasIncompleteFrame());
        QCOMPARE(counter(assembler.snapshot(), "frames_completed"), 0ULL);
        QVERIFY(assembler.ingest(packet(colors(), 2, 2, 0, 8, 11, 5), 3));
    }

    void duplicatePacketAndDuplicateFrameAreRejected()
    {
        MvidAssembler assembler;
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 2), 0));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 2, 2), 1));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 2, 2), 2));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 4, 4), 3));
        QVERIFY(assembler.ingest(packet(colors(), 2, 2, 0, 8, 11, 5), 4));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 8, 11, 5), 5));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 8, 11, 4), 6));
        QCOMPARE(counter(assembler.snapshot(), "frames_completed"), 1ULL);
        QCOMPARE(counter(assembler.snapshot(), "duplicate_or_old_frames"), 2ULL);
    }

    void duplicateStartPoisonsFrame()
    {
        MvidAssembler assembler;
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 4), 0));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 4), 1));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 4, 4), 2));
        QCOMPARE(counter(assembler.snapshot(), "frames_completed"), 0ULL);
        QCOMPARE(counter(assembler.snapshot(), "frames_dropped"), 1ULL);
    }

    void changedMetadataDropsFrame_data()
    {
        QTest::addColumn<QByteArray>("tail");
        QTest::newRow("ticks") << packet(colors(), 2, 2, 4, 4, 11, 4, 27);
        QTest::newRow("clock-frequency") << packet(colors(), 2, 2, 4, 4, 11, 4, 0x1000000000000001ULL, 24000000);
        QTest::newRow("dimensions") << packet(colors(), 1, 4, 4, 4);
        QTest::newRow("frame") << packet(colors(), 2, 2, 4, 4, 11, 5);
    }

    void changedMetadataDropsFrame()
    {
        QFETCH(QByteArray, tail);
        MvidAssembler assembler;
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 4), 0));
        QVERIFY(!assembler.ingest(tail, 1));
        QVERIFY(!assembler.hasIncompleteFrame());
        QCOMPARE(counter(assembler.snapshot(), "discontinuities"), 1ULL);
    }

    void streamChangeAndDelayedOldStream()
    {
        MvidAssembler assembler;
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 4, 11), 0));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 4, 4, 12), 1));
        QVERIFY(assembler.hasIncompleteFrame()); // orphan cannot steal active stream
        QVERIFY(assembler.ingest(packet(colors(), 2, 2, 0, 8, 12, 0), 2));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 8, 11, 100), 3));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 4, 4, 11), 4));
        QCOMPARE(counter(assembler.snapshot(), "retired_stream_packets"), 2ULL);
        QCOMPARE(counter(assembler.snapshot(), "frames_dropped"), 1ULL);
        QCOMPARE(counter(assembler.snapshot(), "frames_completed"), 1ULL);
    }

    void frameCounterWrap()
    {
        MvidAssembler assembler;
        QVERIFY(assembler.ingest(packet(colors(), 2, 2, 0, 8, 11, 0xffffffffU), 0));
        QVERIFY(assembler.ingest(packet(colors(), 2, 2, 0, 8, 11, 0), 1));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 8, 11, 0xffffffffU), 2));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 8, 11, 0x80000000U), 3));
        QCOMPARE(counter(assembler.snapshot(), "frames_completed"), 2ULL);
    }

    void timeoutClockRollbackAndSessionReset()
    {
        MvidAssembler assembler(100);
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 4), 10));
        assembler.expire(109);
        QVERIFY(assembler.hasIncompleteFrame());
        assembler.expire(110);
        QVERIFY(!assembler.hasIncompleteFrame());
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 4, 4), 111));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 4, 11, 5), 112));
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 4, 4, 11, 5), 100));
        QVERIFY(!assembler.hasIncompleteFrame());
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 8, 11, 6), -1));
        QCOMPARE(counter(assembler.snapshot(), "frame_timeouts"), 1ULL);
        QCOMPARE(counter(assembler.snapshot(), "discontinuities"), 2ULL);
        assembler.reset();
        QVERIFY(assembler.ingest(packet(colors(), 2, 2, 0, 8), 0));
        QCOMPARE(counter(assembler.snapshot(), "frames_completed"), 1ULL);
    }

    void configuredMemoryLimitAndSessionEnd()
    {
        MvidAssembler limited(100, 4);
        QVERIFY(!limited.ingest(packet(colors(), 2, 2, 0, 4), 0));
        QVERIFY(!limited.hasIncompleteFrame());
        QCOMPARE(limited.snapshot()["buffer_bytes"].toDouble(), 0.0);
        MvidAssembler assembler;
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 0, 4), 0));
        assembler.endSession();
        QVERIFY(!assembler.hasIncompleteFrame());
        QCOMPARE(counter(assembler.snapshot(), "frames_dropped"), 1ULL);
        QVERIFY(!assembler.ingest(packet(colors(), 2, 2, 4, 4), 1));
    }

    void explicitReceiverConfiguration()
    {
        MvidReceiver receiver;
        QString error;
        QVERIFY(!receiver.start({}, &error));
        QVERIFY(!error.isEmpty());
        MvidReceiverConfig config;
        config.bindAddress = QHostAddress::LocalHost;
        config.bindPort = 5009;
        config.sourceAddress = QHostAddress::LocalHost;
        config.sourcePort = 5010;
        QVERIFY(!config.validate().isEmpty()); // no clock origin
        config.monotonicNowNs = [] { return 0; };
        QVERIFY(config.validate().isEmpty());
        QCOMPARE(config.deviceId(7), QByteArray("mvid://127.0.0.1:5010/stream/7"));
        config.sourceAddress = QHostAddress::AnyIPv4;
        QVERIFY(!config.validate().isEmpty());
        config.sourceAddress = QHostAddress("239.0.0.1");
        QVERIFY(!config.validate().isEmpty());
        config.sourceAddress = QHostAddress::LocalHost;
        config.frameTimeoutMs = 0;
        QVERIFY(!config.validate().isEmpty());
    }

    void loopbackReceiverFiltersAndRecovers()
    {
        QUdpSocket source;
        QUdpSocket wrongSource;
        QVERIFY(source.bind(QHostAddress::LocalHost, 0));
        QVERIFY(wrongSource.bind(QHostAddress::LocalHost, 0));
        QElapsedTimer clock;
        clock.start();
        MvidReceiverConfig config;
        config.bindAddress = QHostAddress::LocalHost;
        config.bindPort = freePort();
        QVERIFY(config.bindPort != 0);
        config.sourceAddress = QHostAddress::LocalHost;
        config.sourcePort = source.localPort();
        config.monotonicNowNs = [&clock] { return clock.nsecsElapsed(); };
        config.frameTimeoutMs = 100;
        MvidReceiver receiver;
        QSignalSpy frames(&receiver, &MvidReceiver::frameReady);
        QString error;
        QVERIFY2(receiver.start(config, &error), qPrintable(error));
        QVERIFY(!receiver.start(config, &error));
        const auto bytes = packet(colors(), 2, 2, 0, 8);
        QCOMPARE(wrongSource.writeDatagram(bytes, QHostAddress::LocalHost, config.bindPort), qint64(bytes.size()));
        QTRY_COMPARE_WITH_TIMEOUT(counter(receiver.snapshot(), "source_filtered_datagrams"), 1ULL, 2000);
        QCOMPARE(frames.size(), 0);
        const QByteArray oversized(1201, 'x');
        QCOMPARE(source.writeDatagram(oversized, QHostAddress::LocalHost, config.bindPort), qint64(1201));
        QCOMPARE(source.writeDatagram(bytes, QHostAddress::LocalHost, config.bindPort), qint64(bytes.size()));
        QTRY_COMPARE_WITH_TIMEOUT(frames.size(), 1, 2000);
        const auto frame = qvariant_cast<MvidFrame>(frames.at(0).at(0));
        verifyPixels(frame, colors());
        QVERIFY(frame.firstArrivalNs >= 0);
        QVERIFY(frame.lastArrivalNs <= clock.nsecsElapsed());
        QCOMPARE(counter(receiver.snapshot(), "oversized_datagrams"), 1ULL);
        QVERIFY(receiver.snapshot()["last_frame_is_current"].toBool());
        QTest::qWait(120);
        QVERIFY(!receiver.snapshot()["last_frame_is_current"].toBool());
        receiver.stop();
        QVERIFY(!receiver.isActive());
        QVERIFY(!receiver.snapshot()["last_frame_is_current"].toBool());
        QVERIFY(receiver.start(config, &error));
        QCOMPARE(source.writeDatagram(bytes, QHostAddress::LocalHost, config.bindPort), qint64(bytes.size()));
        QTRY_COMPARE_WITH_TIMEOUT(frames.size(), 2, 2000); // new receiver session may restart frame IDs
        receiver.stop();
    }

    void rtlFixture()
    {
        const QString path = qEnvironmentVariable("MVID_RTL_FIXTURE");
        if (path.isEmpty()) QSKIP("MVID_RTL_FIXTURE not supplied; RTL cross-language evidence is separate from unit vectors");
        const QString manifestPath = qEnvironmentVariable("MVID_RTL_MANIFEST");
        QVERIFY2(!manifestPath.isEmpty(), "Set MVID_RTL_MANIFEST with the RTL pixel truth metadata");
        QFile input(path);
        QVERIFY2(input.open(QIODevice::ReadOnly), qPrintable(input.errorString()));
        QFile manifestFile(manifestPath);
        QVERIFY2(manifestFile.open(QIODevice::ReadOnly), qPrintable(manifestFile.errorString()));
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(manifestFile.readAll(), &parseError);
        QVERIFY2(parseError.error == QJsonParseError::NoError && document.isObject(), qPrintable(parseError.errorString()));
        const auto manifest = document.object();
        const QString expectedHex = manifest["expected_rgb565_hex"].toString();
        QVERIFY2(!expectedHex.isEmpty(), "RTL manifest must contain complete expected_rgb565_hex");
        const auto expected = QByteArray::fromHex(expectedHex.toLatin1());
        QCOMPARE(expected.size() * 2, expectedHex.size());
        MvidAssembler assembler;
        std::optional<MvidFrame> output;
        qint64 now = 0;
        int lines = 0;
        while (!input.atEnd())
        {
            const auto line = input.readLine().trimmed();
            if (line.isEmpty() || line.startsWith('#')) continue;
            for (const char value : line) QVERIFY2((value >= '0' && value <= '9') || (value >= 'a' && value <= 'f') || (value >= 'A' && value <= 'F'), "Invalid RTL hex character");
            const auto bytes = QByteArray::fromHex(line);
            QCOMPARE(bytes.size() * 2, line.size());
            QString error;
            QVERIFY2(decodeMvidDatagram(bytes, &error), qPrintable(error));
            const auto frame = assembler.ingest(bytes, now++);
            if (frame)
            {
                QVERIFY2(!output, "RTL fixture must contain exactly one complete frame");
                output = frame;
            }
            ++lines;
        }
        QVERIFY(lines > 0);
        QVERIFY2(output, qPrintable(assembler.snapshot()["last_error"].toString()));
        QVERIFY(!assembler.hasIncompleteFrame());
        QCOMPARE(counter(assembler.snapshot(), "frames_dropped"), 0ULL);
        QCOMPARE(output->image.width(), manifest["width"].toInt());
        QCOMPARE(output->image.height(), manifest["height"].toInt());
        QCOMPARE(output->streamId, quint32(manifest["stream_id"].toDouble()));
        QCOMPARE(output->frameId, quint32(manifest["frame_id"].toDouble()));
        verifyPixels(*output, expected);
        qInfo("[MVID_RTL_PASS] %d datagrams, %dx%d pixels verified from actual RTL output", lines, output->image.width(), output->image.height());
    }
};

QTEST_GUILESS_MAIN(TestMvid)
#include "test_mvid.moc"
