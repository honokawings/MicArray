#include "media/audioframedecoder.h"
#include "media/avsession.h"

#include <QBuffer>
#include <QFile>
#include <QImage>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

using namespace MicArray;

namespace {

HostFrame audio(quint32 us)
{
    HostFrame frame;
    frame.type = FrameType::Audio;
    frame.timestampSeconds = 17;
    frame.timestampMicros = us;
    frame.payload.resize(AudioFrameDecoder::FramePayloadBytes);
    for (int offset = 0; offset < frame.payload.size(); offset += 4) {
        qToLittleEndian<qint32>(offset - 12000, frame.payload.data() + offset);
    }
    return frame;
}

HostFrame video(quint32 us)
{
    HostFrame frame;
    frame.type = FrameType::Video;
    frame.timestampSeconds = 17;
    frame.timestampMicros = us;
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::green);
    QBuffer buffer(&frame.payload);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "JPEG");
    return frame;
}

bool record(const QString &path, const QList<HostFrame> &frames, QString *error)
{
    AvSessionRecorder recorder;
    if (!recorder.start(path, error)) {
        return false;
    }
    for (const HostFrame &frame : frames) {
        recorder.append(frame);
    }
    return recorder.stop(error);
}

} // namespace

class AvSessionTest : public QObject
{
    Q_OBJECT

private slots:
    void roundTripPreservesRaw48AndOrdersBothTracks();
    void acceptsRawV2HeaderWithMatchingIndex();
    void embeddedReferencePreservesRawCompressedAndMissingBlocks();
    void embeddedReferenceRejectsInvalidDataAndHeaderMismatch();
    void incompleteRecordingPreservesDestination();
    void pauseResumeAndReplay();
    void damagedIndexAndPayloadAreReported();
    void playsAcrossIndexBlocks();
    void backpressureFreezesAudioAndVideoTogether();
    void asynchronousFailureDoesNotRepeatOnStop();
    void asynchronousSaveDrainsAndReportsExactlyOnce();
    void synchronousStopWaitsForAnOutstandingSave();
    void seekWhilePausedAndAfterFinish();
    void seekKeepsPlayingAcrossIndexBlocks();
    void repeatedSeekAndCloseIgnoreObsoletePreviews();
    void asynchronousOpenCancelsAndPreservesPreviousOnFailure();
    void destructionDuringOpenJoinsAllOutstandingReaders();
};

void AvSessionTest::roundTripPreservesRaw48AndOrdersBothTracks()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("test.mav");
    const HostFrame first = audio(100), last = audio(12100), middle = video(6100);
    QString error;
    QVERIFY2(record(path, {middle, first, last}, &error), qPrintable(error));
    QVERIFY(QFileInfo(path).size() < 2 * AudioFrameDecoder::FramePayloadBytes);

    AvSessionPlayer player;
    QVERIFY2(player.open(path, &error), qPrintable(error));
    QVERIFY(!player.hasRecordedReference());
    QVERIFY(!player.isSimulatedReference());
    QCOMPARE(player.durationMs(), 17);
    QList<HostFrame> played;
    connect(&player, &AvSessionPlayer::frameReady, this,
            [&](const HostFrame &frame) { played.append(frame); });
    QSignalSpy done(&player, &AvSessionPlayer::finished);
    player.play();
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(played.size(), 3);
    const QList<HostFrame> expected {first, middle, last};
    for (int i = 0; i < played.size(); ++i) {
        QCOMPARE(played[i].type, expected[i].type);
        QCOMPARE(played[i].payload, expected[i].payload);
        QCOMPARE(played[i].timestampSeconds, expected[i].timestampSeconds);
        QCOMPARE(played[i].timestampMicros, expected[i].timestampMicros);
    }
    QCOMPARE(player.positionMs(), player.durationMs());
}

void AvSessionTest::incompleteRecordingPreservesDestination()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("previous.mav");
    QFile previous(path);
    QVERIFY(previous.open(QIODevice::WriteOnly));
    previous.write("previous");
    previous.close();

    QString error;
    QVERIFY(!record(path, {audio(0)}, &error));
    QVERIFY(error.contains(QStringLiteral("视频")));
    QVERIFY(!record(path, {video(0)}, &error));
    QVERIFY(error.contains(QStringLiteral("音频")));
    HostFrame invalid = audio(0);
    invalid.payload.chop(1);
    QVERIFY(!record(path, {video(0), invalid}, &error));
    QVERIFY(!error.isEmpty());
    HostFrame invalidVideo = video(10000);
    invalidVideo.payload = QByteArray::fromHex("ffd8626164ffd9");
    QVERIFY(!record(path, {audio(0), video(0), invalidVideo}, &error));
    QVERIFY(error.contains(QStringLiteral("JPEG")));
    QVERIFY(previous.open(QIODevice::ReadOnly));
    QCOMPARE(previous.readAll(), "previous");
}

void AvSessionTest::acceptsRawV2HeaderWithMatchingIndex()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("v2.mav"));
    const HostFrame input = audio(5000);
    QString error;
    QVERIFY2(record(path, {video(0), input}, &error), qPrintable(error));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadWrite));
    QVERIFY(file.seek(7));
    QCOMPARE(file.write("2", 1), 1);
    file.close();

    AvSessionPlayer player;
    QVERIFY2(player.open(path, &error), qPrintable(error));
    QVERIFY(!player.hasRecordedReference());
    QVERIFY(!player.isSimulatedReference());
    QList<HostFrame> played;
    connect(&player, &AvSessionPlayer::frameReady, this,
            [&](const HostFrame &frame) { played.append(frame); });
    QSignalSpy done(&player, &AvSessionPlayer::finished);
    player.play();
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(played.size(), 2);
    QCOMPARE(played.last().payload, input.payload);
}

void AvSessionTest::embeddedReferencePreservesRawCompressedAndMissingBlocks()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("with-reference.mav");
    HostFrame compressed = audio(5000), raw = audio(15000);
    compressed.recordedReference.fill('\x27', 400);
    raw.recordedReference.fill('\x52', 400);
    QRandomGenerator random(87);
    for (int i = 0; i < raw.payload.size(); i += 4) {
        qToLittleEndian(random.generate(), raw.payload.data() + i);
    }
    const QList<HostFrame> expected{video(0), compressed, audio(10000), raw};
    QString error;
    QVERIFY2(record(path, {raw, expected[0], expected[2], compressed}, &error), qPrintable(error));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.read(8), QByteArray("MAVRAW03"));
    QVERIFY(file.seek(file.size() - 56 - 4 * 24));
    const auto index = file.read(4 * 24);
    QCOMPARE(index.size(), 4 * 24);
    QCOMPARE(qFromLittleEndian<quint16>(index.constData() + 24 + 20), 4);
    QCOMPARE(qFromLittleEndian<quint16>(index.constData() + 3 * 24 + 20), 5);
    file.close();

    AvSessionPlayer player;
    QVERIFY2(player.open(path, &error), qPrintable(error));
    QVERIFY(player.hasRecordedReference());
    QVERIFY(!player.isSimulatedReference());
    QList<HostFrame> played;
    connect(&player, &AvSessionPlayer::frameReady, this, [&](const HostFrame &frame) { played.append(frame); });
    QSignalSpy done(&player, &AvSessionPlayer::finished);
    player.play();
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(played.size(), expected.size());
    for (int i = 0; i < played.size(); ++i) {
        QCOMPARE(played[i].timestampMicros, expected[i].timestampMicros);
        QCOMPARE(played[i].payload, expected[i].payload);
        QCOMPARE(played[i].payloadLength, expected[i].payload.size());
        QCOMPARE(played[i].recordedReference, expected[i].recordedReference);
    }
    played.clear();
    player.seek(15);
    player.resume();
    QTRY_COMPARE(done.size(), 2);
    QCOMPARE(played.size(), 2);
    QCOMPARE(played.front().type, FrameType::Video);
    QVERIFY(played.front().recordedReference.isEmpty());
    QCOMPARE(played.last().recordedReference, raw.recordedReference);
    player.close();
    QVERIFY(!player.hasRecordedReference());

    QVERIFY(file.open(QIODevice::ReadWrite));
    QCOMPARE(file.write("MAVSIM03", 8), 8);
    file.close();
    QSignalSpy opened(&player, &AvSessionPlayer::opened);
    player.openAsync(path);
    QTRY_COMPARE(opened.size(), 1);
    QVERIFY(opened.first().at(1).toString().isEmpty());
    QVERIFY(player.hasRecordedReference());
    QVERIFY(player.isSimulatedReference());
    player.close();
    QVERIFY(!player.isSimulatedReference());
}

void AvSessionTest::embeddedReferenceRejectsInvalidDataAndHeaderMismatch()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("invalid-reference.mav");
    QString error;
    HostFrame first = audio(0), image = video(5000);
    first.recordedReference.fill('a', 399);
    QVERIFY(!record(path, {first, image}, &error));
    QVERIFY(error.contains("B3"));
    first.recordedReference.append('b');
    image.recordedReference = first.recordedReference;
    QVERIFY(!record(path, {first, image}, &error));
    QVERIFY(error.contains("B3"));
    image.recordedReference.clear();
    QVERIFY2(record(path, {image, first}, &error), qPrintable(error));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadWrite));
    QCOMPARE(file.write("MAVRAW02", 8), 8);
    file.close();
    AvSessionPlayer player;
    QVERIFY(!player.open(path, &error));
    QVERIFY(file.open(QIODevice::ReadWrite));
    QCOMPARE(file.write("MAVRAW03", 8), 8);
    // Flip only the final reference byte before the two timestamp index entries.
    QVERIFY(file.seek(file.size() - 56 - 2 * 24 - 1));
    QCOMPARE(file.write("a", 1), 1);
    file.close();
    QVERIFY2(player.open(path, &error), qPrintable(error));
    QSignalSpy failure(&player, &AvSessionPlayer::failed);
    QSignalSpy played(&player, &AvSessionPlayer::frameReady);
    player.play();
    QTRY_COMPARE(failure.size(), 1);
    QCOMPARE(played.size(), 0);
}

void AvSessionTest::pauseResumeAndReplay()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("pause.mav");
    QString error;
    QVERIFY2(record(path, {audio(0), video(50000)}, &error), qPrintable(error));
    AvSessionPlayer player;
    QVERIFY2(player.open(path, &error), qPrintable(error));
    QSignalSpy frames(&player, &AvSessionPlayer::frameReady);
    QSignalSpy done(&player, &AvSessionPlayer::finished);
    const auto connection = connect(&player, &AvSessionPlayer::frameReady, this, [&] { player.pause(); });
    player.play();
    QTRY_VERIFY(player.isPaused());
    disconnect(connection);
    QCOMPARE(frames.size(), 1);
    const qint64 pausedAt = player.positionMs();
    QTest::qWait(60);
    QCOMPARE(player.positionMs(), pausedAt);
    player.resume();
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(frames.size(), 2);
    player.play();
    QTRY_COMPARE(done.size(), 2);
    QCOMPARE(frames.size(), 4);
    player.close();
    QCOMPARE(player.durationMs(), 0);
}

void AvSessionTest::damagedIndexAndPayloadAreReported()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("damaged.mav");
    QString error;
    QVERIFY2(record(path, {audio(0), video(1)}, &error), qPrintable(error));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadWrite));
    QVERIFY(file.seek(16));
    const char byte = file.read(1).at(0) ^ 1;
    QVERIFY(file.seek(16));
    QCOMPARE(file.write(&byte, 1), 1);
    file.close();
    AvSessionPlayer player;
    QVERIFY2(player.open(path, &error), qPrintable(error));
    QSignalSpy failure(&player, &AvSessionPlayer::failed);
    QSignalSpy done(&player, &AvSessionPlayer::finished);
    player.play();
    QTRY_COMPARE(failure.size(), 1);
    QCOMPARE(done.size(), 0);
    QVERIFY(!player.isPlaying());
    player.close();
    QVERIFY(file.open(QIODevice::ReadWrite));
    QVERIFY(file.resize(file.size() - 1));
    file.close();
    QVERIFY(!player.open(path, &error));
    QVERIFY(!error.isEmpty());
}

void AvSessionTest::playsAcrossIndexBlocks()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("many.mav");
    QList<HostFrame> stream {audio(0)};
    const HostFrame image = video(1);
    for (int i = 0; i < 256; ++i) {
        stream.append(image);
    }
    QString error;
    QVERIFY2(record(path, stream, &error), qPrintable(error));
    AvSessionPlayer player;
    QVERIFY2(player.open(path, &error), qPrintable(error));
    QSignalSpy frames(&player, &AvSessionPlayer::frameReady);
    QSignalSpy done(&player, &AvSessionPlayer::finished);
    player.play();
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(frames.size(), stream.size());
}

void AvSessionTest::backpressureFreezesAudioAndVideoTogether()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("backpressure.mav");
    QString error;
    QVERIFY2(record(path, {audio(0), video(50000)}, &error), qPrintable(error));
    AvSessionPlayer player;
    QVERIFY2(player.open(path, &error), qPrintable(error));
    bool ready = false;
    int checks = 0;
    player.setAudioReadyCheck([&] { ++checks; return ready; });
    QSignalSpy frames(&player, &AvSessionPlayer::frameReady);
    QSignalSpy done(&player, &AvSessionPlayer::finished);
    QElapsedTimer released;
    qint64 videoAt = -1;
    connect(&player, &AvSessionPlayer::frameReady, this, [&](const HostFrame &frame) {
        if (frame.type == FrameType::Video) {
            videoAt = released.elapsed();
        }
    });
    player.play();
    QTRY_VERIFY(checks > 0);
    QTest::qWait(80);
    QCOMPARE(frames.size(), 0);
    QCOMPARE(player.positionMs(), 0);
    released.start();
    ready = true;
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(frames.size(), 2);
    QVERIFY(videoAt >= 45);
}

void AvSessionTest::asynchronousFailureDoesNotRepeatOnStop()
{
    QTemporaryDir dir;
    AvSessionRecorder recorder;
    QSignalSpy failures(&recorder, &AvSessionRecorder::failed);
    QString error;
    QVERIFY2(recorder.start(dir.filePath("invalid.mav"), &error), qPrintable(error));
    HostFrame invalid = audio(0);
    invalid.payload.chop(1);
    recorder.append(invalid);
    recorder.append(invalid);
    QTRY_COMPARE(failures.size(), 1);
    QVERIFY(!recorder.isRecording());
    QVERIFY(!recorder.stop(&error));
    QCOMPARE(error, failures.first().first().toString());
    QCOMPARE(failures.size(), 1);
    QVERIFY2(recorder.start(dir.filePath("retry.mav"), &error), qPrintable(error));
    recorder.append(audio(0));
    recorder.append(video(0));
    QVERIFY2(recorder.stop(&error), qPrintable(error));
    QCOMPARE(failures.size(), 1);
}

void AvSessionTest::asynchronousSaveDrainsAndReportsExactlyOnce()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("saved.mav");
    QString error;
    AvSessionRecorder recorder;
    QSignalSpy saved(&recorder, &AvSessionRecorder::saved);
    QSignalSpy failed(&recorder, &AvSessionRecorder::failed);
    QVERIFY2(recorder.start(path, &error), qPrintable(error));
    recorder.append(video(0));
    recorder.append(audio(10000));
    recorder.stopAsync();
    QVERIFY(!recorder.isRecording());
    QVERIFY(recorder.isSaving());
    QVERIFY(!recorder.start(path, &error));
    recorder.stopAsync();
    recorder.append(audio(20000));
    QTRY_COMPARE(saved.size(), 1);
    QVERIFY(saved.first().first().toString().isEmpty());
    QVERIFY(!recorder.isSaving());
    AvSessionPlayer player;
    QVERIFY2(player.open(path, &error), qPrintable(error));
    QCOMPARE(player.durationMs(), 15);
    player.close();

    // The rejected retry must preserve the successfully committed file.
    QVERIFY2(recorder.start(path, &error), qPrintable(error));
    HostFrame invalid = audio(0);
    invalid.timestampMicros = 1000000;
    recorder.append(invalid);
    recorder.stopAsync();
    QTRY_COMPARE(saved.size(), 2);
    QVERIFY(saved.last().first().toString().contains(QStringLiteral("时间戳")));
    QCOMPARE(failed.size(), 0);
    QVERIFY2(player.open(path, &error), qPrintable(error));
    QCOMPARE(player.durationMs(), 15);
}

void AvSessionTest::synchronousStopWaitsForAnOutstandingSave()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("completion.mav");
    QString error;
    int notifications = 0;
    {
        AvSessionRecorder recorder;
        connect(&recorder, &AvSessionRecorder::saved, this, [&] { ++notifications; });
        QVERIFY2(recorder.start(path, &error), qPrintable(error));
        recorder.append(video(0));
        recorder.stopAsync();
        QVERIFY(!recorder.stop(&error));
        QVERIFY(error.contains(QStringLiteral("音频")));
        QVERIFY(!recorder.isSaving());
        QVERIFY2(recorder.start(path, &error), qPrintable(error));
        recorder.append(audio(0));
        recorder.append(video(40000));
        recorder.stopAsync();
        QVERIFY2(recorder.stop(&error), qPrintable(error));
        QCoreApplication::processEvents();
        QCOMPARE(notifications, 0);
        QVERIFY2(recorder.start(path, &error), qPrintable(error));
        recorder.append(audio(0));
        recorder.append(video(50000));
        recorder.stopAsync();
    }
    QCoreApplication::processEvents();
    QCOMPARE(notifications, 0);
    AvSessionPlayer player;
    QVERIFY2(player.open(path, &error), qPrintable(error));
    QCOMPARE(player.durationMs(), 50);
}

void AvSessionTest::seekWhilePausedAndAfterFinish()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("seek.mav");
    QString error;
    QVERIFY2(record(path, {audio(0), video(10000), audio(50000), video(80000)}, &error),
             qPrintable(error));
    AvSessionPlayer player;
    QVERIFY2(player.open(path, &error), qPrintable(error));
    QList<HostFrame> frames;
    connect(&player, &AvSessionPlayer::frameReady, this,
            [&](const HostFrame &frame) { frames.append(frame); });
    QSignalSpy done(&player, &AvSessionPlayer::finished);
    player.seek(43);
    QVERIFY(player.isPaused());
    QCOMPARE(player.positionMs(), 43);
    QTRY_COMPARE(frames.size(), 1);
    QCOMPARE(frames.first().type, FrameType::Video);
    QCOMPARE(frames.first().timestampMicros, 10000u);
    QTest::qWait(80);
    QCOMPARE(frames.size(), 1);
    player.resume();
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(frames.size(), 3);
    QCOMPARE(frames.at(1).type, FrameType::Audio);
    QCOMPARE(frames.at(1).timestampMicros, 50000u);
    frames.clear();
    player.seek(999);
    QCOMPARE(player.positionMs(), player.durationMs());
    QVERIFY(!player.isPaused() && !player.isPlaying());
    QTRY_COMPARE(frames.size(), 1);
    QCOMPARE(frames.first().timestampMicros, 80000u);
    player.seek(-1);
    QCOMPARE(player.positionMs(), 0);
    QVERIFY(player.isPaused());
    player.resume();
    QTRY_COMPARE(done.size(), 2);
    QCOMPARE(frames.size(), 5); // No video preview exists before the first image.
}

void AvSessionTest::seekKeepsPlayingAcrossIndexBlocks()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("blocks.mav");
    const HostFrame firstImage = video(0);
    HostFrame sample = audio(0);
    HostFrame lastImage = firstImage;
    lastImage.timestampSeconds += 3600;
    lastImage.timestampMicros = 80000;
    // The preceding video is three complete index blocks away. Equal
    // timestamps straddle a block boundary and must all be replayed.
    QList<HostFrame> source{firstImage};
    sample.timestampSeconds += 3600;
    for (int i = 0; i < 770; ++i) {
        sample.timestampMicros = i < 700 ? 0 : 50000;
        source.append(sample);
    }
    source.append(lastImage);
    QString error;
    QVERIFY2(record(path, source, &error), qPrintable(error));
    AvSessionPlayer player;
    QVERIFY2(player.open(path, &error), qPrintable(error));
    QList<HostFrame> frames;
    bool sought = false;
    connect(&player, &AvSessionPlayer::frameReady, this, [&](const HostFrame &frame) {
        frames.append(frame);
        if (!sought) {
            sought = true;
            player.seek(3600050);
        }
    });
    QSignalSpy done(&player, &AvSessionPlayer::finished);
    player.play();
    QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 4000);
    QCOMPARE(frames.size(), 73);
    QCOMPARE(frames.at(1).type, FrameType::Video);
    QCOMPARE(frames.at(1).timestampSeconds, firstImage.timestampSeconds);
    QCOMPARE(frames.at(2).timestampMicros, 50000u);
    QCOMPARE(frames.last().timestampMicros, 80000u);
}

void AvSessionTest::repeatedSeekAndCloseIgnoreObsoletePreviews()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("rapid.mav");
    QString error;
    QVERIFY2(record(path, {video(0), audio(0), video(20000), video(40000)}, &error), qPrintable(error));
    AvSessionPlayer player;
    QVERIFY2(player.open(path, &error), qPrintable(error));
    QSignalSpy frames(&player, &AvSessionPlayer::frameReady);
    player.seek(10);
    player.seek(30);
    QTRY_COMPARE(frames.size(), 1);
    QCOMPARE(qvariant_cast<HostFrame>(frames.first().first()).timestampMicros, 20000u);
    player.seek(39);
    player.close();
    QTest::qWait(30);
    QCOMPARE(frames.size(), 1);
    QVERIFY(!player.isPlaying() && !player.isPaused());
}

void AvSessionTest::asynchronousOpenCancelsAndPreservesPreviousOnFailure()
{
    QTemporaryDir dir;
    const QString original = dir.filePath("original.mav");
    const QString replacement = dir.filePath("replacement.mav");
    const QString missing = dir.filePath("missing.mav");
    QString error;
    QVERIFY2(record(original, {audio(0), video(20000)}, &error), qPrintable(error));
    QVERIFY2(record(replacement, {video(0), audio(30000)}, &error), qPrintable(error));
    AvSessionPlayer player;
    QSignalSpy opened(&player, &AvSessionPlayer::opened);
    player.openAsync(original);
    QVERIFY(player.isOpening());
    QTRY_COMPARE(opened.size(), 1);
    QCOMPARE(opened.first().at(0).toString(), original);
    QVERIFY(opened.first().at(1).toString().isEmpty());
    QVERIFY(!player.isOpening());
    player.seek(10);
    player.openAsync(missing);
    QTRY_COMPARE(opened.size(), 2);
    QCOMPARE(opened.at(1).at(0).toString(), missing);
    QVERIFY(!opened.at(1).at(1).toString().isEmpty());
    QVERIFY(player.isPaused());
    QCOMPARE(player.positionMs(), 10);
    QCOMPARE(player.durationMs(), 20);
    player.openAsync(missing);
    player.openAsync(replacement);
    QTRY_COMPARE(opened.size(), 3);
    QCOMPARE(opened.last().at(0).toString(), replacement);
    QVERIFY(opened.last().at(1).toString().isEmpty());
    QCOMPARE(player.durationMs(), 35);
    QCOMPARE(player.positionMs(), 0);
    player.openAsync(original);
    player.close();
    QVERIFY(!player.isOpening());
    QTest::qWait(30);
    QCOMPARE(opened.size(), 3);
    QCOMPARE(player.durationMs(), 0);
}

void AvSessionTest::destructionDuringOpenJoinsAllOutstandingReaders()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("pending.mav");
    QString error;
    QVERIFY2(record(path, {audio(0), video(0)}, &error), qPrintable(error));
    int delivered = 0;
    for (int round = 0; round < 4; ++round) {
        AvSessionPlayer player;
        connect(&player, &AvSessionPlayer::opened, this, [&] { ++delivered; });
        for (int i = 0; i < 8; ++i) {
            player.openAsync(path);
        }
    }
    QCoreApplication::processEvents();
    QCOMPARE(delivered, 0);
    QVERIFY(QFile::remove(path));
}

QTEST_GUILESS_MAIN(AvSessionTest)
#include "test_avsession.moc"
