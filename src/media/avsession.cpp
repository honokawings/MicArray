#include "media/avsession.h"

#include "media/audioframedecoder.h"

#include <QCryptographicHash>
#include <QFile>
#include <QImage>
#include <QMutex>
#include <QQueue>
#include <QSaveFile>
#include <QWaitCondition>
#include <QtEndian>

#include <algorithm>
#include <limits>

namespace MicArray {
namespace {

// MAV v1: fixed format header, frame payloads in arrival order, timestamp-sorted
// fixed-width index, then index offset, end timestamp, SHA-256 and footer magic.
constexpr int HeaderSize = 16;
constexpr int EntrySize = 24;
constexpr int FooterSize = 56;
constexpr qint64 AudioDurationUs = (1000000LL * AudioFrameDecoder::SamplesPerFrame
                                    + AudioFrameDecoder::DefaultSampleRate - 1)
    / AudioFrameDecoder::DefaultSampleRate;
constexpr qint64 MaxTimestamp = 1000000LL * std::numeric_limits<quint32>::max() + 999999;
constexpr qint64 MaxPendingBytes = 64 * 1024 * 1024;
constexpr auto FooterMagic = "MAVEND01";

enum class Encoding : quint16 { AudioDeflate = 1, AudioRaw = 2, VideoJpeg = 3 };

struct Entry {
    qint64 timestamp;
    qint64 offset;
    quint32 bytes;
    Encoding encoding;
    quint16 checksum;
};

QByteArray fileHeader()
{
    QByteArray header(HeaderSize, Qt::Uninitialized);
    header.replace(0, 8, "MAVRAW01");
    qToLittleEndian<quint32>(AudioFrameDecoder::DefaultSampleRate, header.data() + 8);
    qToLittleEndian<quint32>(AudioFrameDecoder::ChannelCount, header.data() + 12);
    return header;
}

void encodeEntry(const Entry &entry, char *out)
{
    qToLittleEndian(entry.timestamp, out);
    qToLittleEndian(entry.offset, out + 8);
    qToLittleEndian(entry.bytes, out + 16);
    qToLittleEndian(static_cast<quint16>(entry.encoding), out + 20);
    qToLittleEndian(entry.checksum, out + 22);
}

Entry decodeEntry(const char *in)
{
    return {qFromLittleEndian<qint64>(in), qFromLittleEndian<qint64>(in + 8),
            qFromLittleEndian<quint32>(in + 16),
            static_cast<Encoding>(qFromLittleEndian<quint16>(in + 20)),
            qFromLittleEndian<quint16>(in + 22)};
}

bool validEntry(const Entry &entry, qint64 indexOffset)
{
    if (entry.offset < HeaderSize || entry.offset > indexOffset - entry.bytes
        || entry.timestamp < 0 || entry.timestamp > MaxTimestamp) {
        return false;
    }
    switch (entry.encoding) {
    case Encoding::AudioDeflate:
        return entry.bytes > 4 && entry.bytes < AudioFrameDecoder::FramePayloadBytes;
    case Encoding::AudioRaw:
        return entry.bytes == AudioFrameDecoder::FramePayloadBytes;
    case Encoding::VideoJpeg:
        return entry.bytes >= 4 && entry.bytes <= ProtocolCodec::MaxPayloadSize;
    }
    return false;
}

// Keep all four protocol bytes. Grouping equal significance bytes before
// DEFLATE compresses signed PCM efficiently without narrowing it to 16/24 bits.
QByteArray shufflePcm(const QByteArray &input, bool reverse)
{
    constexpr int count = AudioFrameDecoder::FramePayloadBytes / 4;
    QByteArray output(input.size(), Qt::Uninitialized);
    const char *src = input.constData();
    char *dst = output.data();
    for (int byte = 0; byte < 4; ++byte) {
        for (int sample = 0; sample < count; ++sample) {
            if (reverse) {
                dst[4 * sample + byte] = src[byte * count + sample];
            } else {
                dst[byte * count + sample] = src[4 * sample + byte];
            }
        }
    }
    return output;
}

bool report(const QString &message, QString *error)
{
    if (error) {
        *error = message;
    }
    return message.isEmpty();
}

} // namespace

class AvSessionRecorder::Writer : public QObject
{
public:
    QString start(const QString &path)
    {
        m_error.clear();
        m_entries.clear();
        m_endUs = 0;
        m_audioSeen = m_videoSeen = false;
        m_file = std::make_unique<QSaveFile>(path);
        if (!m_file->open(QIODevice::WriteOnly) || m_file->write(fileHeader()) != HeaderSize) {
            return abort(QStringLiteral("无法创建录制文件：%1").arg(m_file->errorString()));
        }
        return {};
    }

    QString append(FrameType type, quint32 sec, quint32 us, const QByteArray &payload)
    {
        if (!m_file) {
            return {}; // A previous frame already reported the failure.
        }
        if (us >= 1000000) {
            return abort(QStringLiteral("设备帧的微秒时间戳无效"));
        }
        const qint64 stamp = 1000000LL * sec + us;
        Encoding encoding = Encoding::VideoJpeg;
        QByteArray stored = payload;
        if (type == FrameType::Audio) {
            if (payload.size() != AudioFrameDecoder::FramePayloadBytes) {
                return abort(QStringLiteral("设备音频帧不是有效的 48 通道原始音频"));
            }
            const QByteArray packed = qCompress(shufflePcm(payload, false), 1);
            if (!packed.isEmpty() && packed.size() < payload.size()) {
                stored = packed;
                encoding = Encoding::AudioDeflate;
            } else {
                encoding = Encoding::AudioRaw;
            }
            m_audioSeen = true;
            m_endUs = std::max(m_endUs, stamp + AudioDurationUs);
        } else {
            if (payload.size() < 4 || payload.size() > ProtocolCodec::MaxPayloadSize
                || !payload.startsWith("\xff\xd8") || !payload.contains("\xff\xd9")
                || (!m_videoSeen && QImage::fromData(payload, "JPEG").isNull())) {
                return abort(QStringLiteral("设备视频帧缺少有效的 JPEG 数据"));
            }
            m_videoSeen = true;
            m_endUs = std::max(m_endUs, stamp);
        }
        const qint64 offset = m_file->pos();
        if (m_file->write(stored) != stored.size()) {
            return abort(QStringLiteral("写入录制数据失败：%1").arg(m_file->errorString()));
        }
        m_entries.append({stamp, offset, static_cast<quint32>(stored.size()), encoding, qChecksum(stored)});
        return {};
    }

    QString finish()
    {
        if (!m_file) {
            return m_error;
        }
        if (!m_audioSeen || !m_videoSeen) {
            return abort(!m_audioSeen ? QStringLiteral("录制未保存：没有收到有效的 48 通道音频")
                                     : QStringLiteral("录制未保存：没有收到有效的视频"));
        }
        std::stable_sort(m_entries.begin(), m_entries.end(), [](const Entry &a, const Entry &b) {
            return a.timestamp < b.timestamp;
        });
        const qint64 indexOffset = m_file->pos();
        QCryptographicHash hash(QCryptographicHash::Sha256);
        QByteArray block(EntrySize * 1024, Qt::Uninitialized);
        for (qsizetype i = 0; i < m_entries.size();) {
            const qsizetype count = std::min<qsizetype>(1024, m_entries.size() - i);
            for (qsizetype j = 0; j < count; ++j) {
                encodeEntry(m_entries.at(i + j), block.data() + j * EntrySize);
            }
            const QByteArrayView bytes(block.constData(), count * EntrySize);
            hash.addData(bytes);
            if (m_file->write(bytes.data(), bytes.size()) != bytes.size()) {
                return abort(QStringLiteral("写入录制索引失败：%1").arg(m_file->errorString()));
            }
            i += count;
        }
        QByteArray footer(16, Qt::Uninitialized);
        qToLittleEndian(indexOffset, footer.data());
        qToLittleEndian(m_endUs, footer.data() + 8);
        hash.addData(footer);
        footer += hash.result();
        footer += FooterMagic;
        if (m_file->write(footer) != FooterSize || !m_file->commit()) {
            return abort(QStringLiteral("保存录制文件失败：%1").arg(m_file->errorString()));
        }
        m_file.reset();
        m_entries = {};
        return {};
    }

    QString abort(const QString &error)
    {
        m_error = error;
        m_file.reset(); // QSaveFile discards the uncommitted temporary file.
        m_entries = {};
        return m_error;
    }

private:
    std::unique_ptr<QSaveFile> m_file;
    QList<Entry> m_entries;
    qint64 m_endUs = 0;
    bool m_audioSeen = false;
    bool m_videoSeen = false;
    QString m_error;
};

AvSessionRecorder::AvSessionRecorder(QObject *parent)
    : QObject(parent), m_writer(new Writer)
{
    m_writer->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_writer, &QObject::deleteLater);
    m_thread.start();
}

AvSessionRecorder::~AvSessionRecorder()
{
    stop();
    m_thread.quit();
    m_thread.wait();
}

bool AvSessionRecorder::start(const QString &path, QString *error)
{
    if (m_recording) {
        return report(QStringLiteral("正在录制"), error);
    }
    ++m_generation;
    QMetaObject::invokeMethod(m_writer, [&] {
        m_cancelled = false;
        m_error = m_writer->start(path);
    },
                              Qt::BlockingQueuedConnection);
    m_recording = m_error.isEmpty();
    m_clock.start();
    return report(m_error, error);
}

void AvSessionRecorder::append(const HostFrame &frame)
{
    if (!m_recording || (frame.type != FrameType::Audio && frame.type != FrameType::Video)) {
        return;
    }
    // Do not retain rawFrame/debug buffers in the bounded writer queue.
    const QByteArray payload = frame.payload;
    const qint64 cost = payload.size() + EntrySize;
    if (m_pendingBytes.load() + cost > MaxPendingBytes) {
        const QString message = QStringLiteral("写入速度不足，录制缓存已满，文件未保存");
        m_cancelled = true;
        QMetaObject::invokeMethod(m_writer, [this, message] { m_writer->abort(message); });
        reportFailure(message);
        return;
    }
    m_pendingBytes += cost;
    QMetaObject::invokeMethod(m_writer, [this, payload, cost, type = frame.type,
                                         sec = frame.timestampSeconds, us = frame.timestampMicros,
                                         generation = m_generation] {
        const QString message = m_cancelled ? QString() : m_writer->append(type, sec, us, payload);
        m_pendingBytes -= cost;
        if (!message.isEmpty()) {
            m_cancelled = true;
            QMetaObject::invokeMethod(this, [this, generation, message] {
                if (m_recording && m_generation == generation) {
                    reportFailure(message);
                }
            });
        }
    });
}

void AvSessionRecorder::reportFailure(const QString &message)
{
    m_error = message;
    m_recording = false;
    emit failed(message);
}

bool AvSessionRecorder::stop(QString *error)
{
    if (m_recording) {
        m_recording = false;
        QMetaObject::invokeMethod(m_writer, [&] { m_error = m_writer->finish(); },
                                  Qt::BlockingQueuedConnection);
    }
    return report(m_error, error);
}

class AvSessionPlayer::Reader
{
public:
    QString open(const QString &path)
    {
        m_file.setFileName(path);
        if (!m_file.open(QIODevice::ReadOnly)) {
            return QStringLiteral("无法打开录制：%1").arg(m_file.errorString());
        }
        const qint64 footerAt = m_file.size() - FooterSize;
        if (m_file.read(HeaderSize) != fileHeader() || footerAt < HeaderSize
            || !m_file.seek(footerAt)) {
            return QStringLiteral("文件不是受支持的 MicArray 录制");
        }
        const QByteArray footer = m_file.read(FooterSize);
        if (footer.size() != FooterSize || !footer.endsWith(FooterMagic)) {
            return QStringLiteral("录制文件不完整");
        }
        m_indexOffset = qFromLittleEndian<qint64>(footer.constData());
        const qint64 endUs = qFromLittleEndian<qint64>(footer.constData() + 8);
        if (m_indexOffset < HeaderSize || m_indexOffset > footerAt
            || (footerAt - m_indexOffset) % EntrySize != 0 || !m_file.seek(m_indexOffset)) {
            return QStringLiteral("录制索引无效");
        }
        m_count = (footerAt - m_indexOffset) / EntrySize;
        QCryptographicHash hash(QCryptographicHash::Sha256);
        qint64 previous = -1;
        qint64 expectedEndUs = 0;
        bool hasAudio = false;
        bool hasVideo = false;
        for (qint64 i = 0; i < m_count;) {
            const qint64 count = std::min<qint64>(2048, m_count - i);
            const QByteArray block = m_file.read(count * EntrySize);
            if (block.size() != count * EntrySize) {
                return QStringLiteral("录制索引已截断");
            }
            hash.addData(block);
            for (qint64 j = 0; j < count; ++j) {
                const Entry entry = decodeEntry(block.constData() + j * EntrySize);
                if (!validEntry(entry, m_indexOffset) || entry.timestamp < previous) {
                    return QStringLiteral("录制索引包含无效的帧");
                }
                if (previous < 0) {
                    m_startUs = entry.timestamp;
                }
                previous = entry.timestamp;
                const bool audio = entry.encoding != Encoding::VideoJpeg;
                hasAudio |= audio;
                hasVideo |= !audio;
                expectedEndUs = std::max(expectedEndUs, entry.timestamp + (audio ? AudioDurationUs : 0));
            }
            i += count;
        }
        hash.addData(QByteArrayView(footer).first(16));
        if (hash.result() != footer.mid(16, 32) || !hasAudio || !hasVideo
            || endUs != expectedEndUs) {
            return QStringLiteral("音视频索引不完整或校验失败");
        }
        durationUs = endUs - m_startUs;
        return {};
    }

    void rewind()
    {
        m_cursor = 0;
        m_indexBlock.clear();
    }

    bool atEnd() const { return m_cursor == m_count; }
    void moveFileToThread(QThread *thread) { m_file.moveToThread(thread); }

    bool peek(Entry &entry)
    {
        constexpr int Batch = 256;
        const qint64 slot = m_cursor % Batch;
        if (slot == 0 && m_indexBlock.isEmpty()) {
            const qint64 size = std::min<qint64>(Batch, m_count - m_cursor) * EntrySize;
            if (!m_file.seek(m_indexOffset + m_cursor * EntrySize)) {
                return false;
            }
            m_indexBlock = m_file.read(size);
            if (m_indexBlock.size() != size) {
                return false;
            }
        }
        entry = decodeEntry(m_indexBlock.constData() + slot * EntrySize);
        return validEntry(entry, m_indexOffset);
    }

    bool consume(const Entry &entry, HostFrame &frame)
    {
        if (!m_file.seek(entry.offset)) {
            return false;
        }
        QByteArray data = m_file.read(entry.bytes);
        if (data.size() != entry.bytes || qChecksum(data) != entry.checksum) {
            return false;
        }
        if (entry.encoding == Encoding::AudioDeflate) {
            if (qFromBigEndian<quint32>(data.constData()) != AudioFrameDecoder::FramePayloadBytes) {
                return false;
            }
            const QByteArray unpacked = qUncompress(data);
            if (unpacked.size() != AudioFrameDecoder::FramePayloadBytes) {
                return false;
            }
            data = shufflePcm(unpacked, true);
        }
        frame.header = ProtocolCodec::HostHeader;
        frame.type = entry.encoding == Encoding::VideoJpeg ? FrameType::Video : FrameType::Audio;
        frame.rawType = static_cast<quint16>(frame.type);
        frame.timestampSeconds = static_cast<quint32>(entry.timestamp / 1000000);
        frame.timestampMicros = static_cast<quint32>(entry.timestamp % 1000000);
        frame.payloadLength = static_cast<quint32>(data.size());
        frame.payload = std::move(data);
        if (++m_cursor % 256 == 0) {
            m_indexBlock.clear();
        }
        return true;
    }

    qint64 relativeUs(const Entry &entry) const { return entry.timestamp - m_startUs; }
    qint64 durationUs = 0;

private:
    QFile m_file;
    QByteArray m_indexBlock;
    qint64 m_count = 0;
    qint64 m_cursor = 0;
    qint64 m_indexOffset = 0;
    qint64 m_startUs = 0;
};

class AvSessionPlayer::ReadAhead : public QThread
{
public:
    enum class Result { Waiting, Scheduled, Ready, End, Error };

    ReadAhead(Reader *reader, AvSessionPlayer *player)
        : m_reader(reader), m_player(player)
    {
        m_reader->moveFileToThread(this);
        start();
    }

    ~ReadAhead() override
    {
        {
            QMutexLocker lock(&m_mutex);
            m_cancelled = true;
            m_space.wakeOne();
        }
        wait();
    }

    Result next(qint64 position, HostFrame &frame, qint64 &due)
    {
        QMutexLocker lock(&m_mutex);
        if (m_queue.isEmpty()) {
            if (m_done) {
                return m_error ? Result::Error : Result::End;
            }
            m_waiting = true;
            return Result::Waiting;
        }
        due = m_queue.head().due;
        if (position < due) {
            return Result::Scheduled;
        }
        frame = m_queue.head().frame;
        return Result::Ready;
    }

    void consume()
    {
        QMutexLocker lock(&m_mutex);
        m_bytes -= m_queue.head().frame.payload.size();
        m_queue.dequeue();
        m_space.wakeOne();
    }

private:
    void run() override
    {
        m_reader->rewind();
        while (!m_reader->atEnd()) {
            {
                QMutexLocker lock(&m_mutex);
                while (!m_cancelled && (m_queue.size() >= 32 || m_bytes >= 4 * 1024 * 1024)) {
                    m_space.wait(&m_mutex);
                }
                if (m_cancelled) {
                    break;
                }
            }
            Entry entry {};
            HostFrame frame;
            const bool ok = m_reader->peek(entry) && m_reader->consume(entry, frame);
            QMutexLocker lock(&m_mutex);
            if (!ok) {
                m_error = true;
                break;
            }
            m_bytes += frame.payload.size();
            m_queue.enqueue({m_reader->relativeUs(entry), std::move(frame)});
            notifyIfWaiting();
        }
        m_reader->moveFileToThread(thread());
        QMutexLocker lock(&m_mutex);
        m_done = true;
        notifyIfWaiting();
    }

    void notifyIfWaiting()
    {
        if (m_waiting && !m_cancelled) {
            m_waiting = false;
            QMetaObject::invokeMethod(m_player, [player = m_player] {
                if (player->m_playing && !player->m_timer.isActive()) {
                    player->m_timer.start(0);
                }
            }, Qt::QueuedConnection);
        }
    }

    struct Packet {
        qint64 due;
        HostFrame frame;
    };
    Reader *m_reader;
    AvSessionPlayer *m_player;
    QMutex m_mutex;
    QWaitCondition m_space;
    QQueue<Packet> m_queue;
    qsizetype m_bytes = 0;
    bool m_cancelled = false;
    bool m_done = false;
    bool m_error = false;
    bool m_waiting = false;
};

AvSessionPlayer::AvSessionPlayer(QObject *parent)
    : QObject(parent)
{
    m_timer.setSingleShot(true);
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &AvSessionPlayer::dispatch);
}

AvSessionPlayer::~AvSessionPlayer()
{
    close();
}

bool AvSessionPlayer::open(const QString &path, QString *error)
{
    auto reader = std::make_unique<Reader>();
    const QString message = reader->open(path);
    if (message.isEmpty()) {
        close();
        m_reader = std::move(reader);
    }
    return report(message, error);
}

void AvSessionPlayer::play()
{
    if (m_reader) {
        stop();
        m_readAhead = std::make_unique<ReadAhead>(m_reader.get(), this);
        m_clock.start();
        m_playing = true;
        m_timer.start(0);
    }
}

void AvSessionPlayer::pause()
{
    if (m_playing) {
        ++m_generation;
        m_offsetUs = positionUs();
        m_timer.stop();
        m_playing = false;
        m_paused = true;
    }
}

void AvSessionPlayer::resume()
{
    if (m_paused) {
        m_clock.start();
        m_paused = false;
        m_playing = true;
        m_timer.start(0);
    }
}

void AvSessionPlayer::stop()
{
    ++m_generation;
    m_timer.stop();
    m_playing = m_paused = false;
    m_offsetUs = 0;
    m_readAhead.reset();
}

void AvSessionPlayer::close()
{
    stop();
    m_reader.reset();
}

qint64 AvSessionPlayer::durationMs() const
{
    return m_reader ? (m_reader->durationUs + 999) / 1000 : 0;
}

qint64 AvSessionPlayer::positionUs() const
{
    const qint64 us = m_offsetUs + (m_playing && m_clock.isValid() ? m_clock.nsecsElapsed() / 1000 : 0);
    return m_reader ? std::min(m_reader->durationUs, us) : 0;
}

qint64 AvSessionPlayer::positionMs() const
{
    return (positionUs() + 999) / 1000;
}

void AvSessionPlayer::setAudioReadyCheck(std::function<bool()> ready)
{
    m_audioReady = std::move(ready);
}

void AvSessionPlayer::dispatch()
{
    // Yield between batches even when the event loop was delayed or many device
    // frames have the same timestamp. Never skip archived frames to catch up.
    for (int batch = 0; m_playing && batch < 16; ++batch) {
        HostFrame frame;
        const qint64 position = positionUs();
        qint64 due = m_reader->durationUs;
        const ReadAhead::Result result = m_readAhead->next(position, frame, due);
        if (result == ReadAhead::Result::Waiting) {
            return;
        }
        if (result == ReadAhead::Result::Error) {
            stop();
            emit failed(QStringLiteral("音视频帧已损坏或无法读取"));
            return;
        }
        const qint64 delay = due - position;
        if (delay > 0) {
            m_timer.start(static_cast<int>(std::min<qint64>((delay + 999) / 1000, 60000)));
            return;
        }
        if (result == ReadAhead::Result::End) {
            m_playing = false;
            m_offsetUs = m_reader->durationUs;
            emit finished();
            return;
        }
        const quint64 generation = m_generation;
        if (frame.type == FrameType::Audio && m_audioReady) {
            const bool ready = m_audioReady();
            if (generation != m_generation) {
                return;
            }
            if (!ready) {
                m_offsetUs = due;
                m_clock.invalidate();
                m_timer.start(4);
                return;
            }
        }
        if (!m_clock.isValid()) {
            m_clock.start();
        }
        m_readAhead->consume();
        emit frameReady(frame);
        if (generation != m_generation) {
            return;
        }
    }
    if (m_playing) {
        m_timer.start(0);
    }
}

} // namespace MicArray
