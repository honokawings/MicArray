#pragma once

#include "protocol/protocolcodec.h"

#include <QElapsedTimer>
#include <QObject>
#include <QThread>
#include <QTimer>

#include <atomic>
#include <functional>
#include <memory>

namespace MicArray {

class AvSessionRecorder : public QObject
{
    Q_OBJECT

public:
    explicit AvSessionRecorder(QObject *parent = nullptr);
    ~AvSessionRecorder() override;

    bool start(const QString &path, QString *error = nullptr);
    void append(const HostFrame &frame);
    bool stop(QString *error = nullptr);
    void stopAsync();
    bool isRecording() const { return m_recording; }
    bool isSaving() const { return m_saving; }
    qint64 elapsedMs() const { return m_recording ? m_clock.elapsed() : 0; }

signals:
    void failed(const QString &message);
    void saved(const QString &error);

private:
    class Writer;
    void reportFailure(const QString &message);

    QThread m_thread;
    Writer *m_writer;
    QElapsedTimer m_clock;
    std::atomic<qint64> m_pendingBytes {0};
    std::atomic<bool> m_cancelled {false};
    quint64 m_generation = 0;
    bool m_recording = false;
    bool m_saving = false;
    QString m_error;
};

class AvSessionPlayer : public QObject
{
    Q_OBJECT

public:
    explicit AvSessionPlayer(QObject *parent = nullptr);
    ~AvSessionPlayer() override;

    bool open(const QString &path, QString *error = nullptr);
    void openAsync(const QString &path);
    void cancelOpen();
    bool isOpening() const { return m_openRequest != nullptr; }
    void play();
    void pause();
    void resume();
    void seek(qint64 positionMs);
    void stop();
    void close();
    bool isPlaying() const { return m_playing; }
    bool isPaused() const { return m_paused; }
    bool hasRecordedReference() const;
    bool isSimulatedReference() const;
    qint64 durationMs() const;
    qint64 positionMs() const;
    void setAudioReadyCheck(std::function<bool()> ready);

signals:
    void opened(const QString &path, const QString &error);
    void frameReady(const MicArray::HostFrame &frame);
    void finished();
    void failed(const QString &message);

private:
    class Reader;
    class OpenRequest;
    class ReadAhead;
    qint64 positionUs() const;
    void dispatch();

    std::unique_ptr<Reader> m_reader;
    OpenRequest *m_openRequest = nullptr;
    std::unique_ptr<ReadAhead> m_readAhead;
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_offsetUs = 0;
    quint64 m_generation = 0;
    quint64 m_readGeneration = 0;
    bool m_seeking = false;
    bool m_playing = false;
    bool m_paused = false;
    std::function<bool()> m_audioReady;
};

} // namespace MicArray
