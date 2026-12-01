#include "media/audioframedecoder.h"
#include "media/avsession.h"

#include <QBuffer>
#include <QFile>
#include <QImage>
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
    void incompleteRecordingPreservesDestination();
    void pauseResumeAndReplay();
    void damagedIndexAndPayloadAreReported();
    void playsAcrossIndexBlocks();
    void backpressureFreezesAudioAndVideoTogether();
    void asynchronousFailureDoesNotRepeatOnStop();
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
    QVERIFY(previous.open(QIODevice::ReadOnly));
    QCOMPARE(previous.readAll(), "previous");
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

QTEST_GUILESS_MAIN(AvSessionTest)
#include "test_avsession.moc"
