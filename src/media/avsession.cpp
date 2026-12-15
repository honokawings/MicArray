#include "media/avsession.h"

#include "media/audioframedecoder.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QFile>
#include <QImageReader>
#include <QMutex>
#include <QQueue>
#include <QSaveFile>
#include <QWaitCondition>
#include <QtEndian>

#include <algorithm>
#include <limits>

namespace MicArray {
namespace {

// MAV: fixed format header, frame payloads in arrival order, timestamp-sorted
// fixed-width index, then index offset, end timestamp, SHA-256 and footer magic.
// A v3 audio entry can append a 200-sample B3 block after the original audio.
// Keeping it inside the same checksummed entry makes seeking and gaps atomic.
constexpr int HeaderSize = 16;
constexpr int EntrySize = 24;
constexpr int FooterSize = 56;
constexpr quint32 ReferenceBytes = AudioFrameDecoder::SamplesPerFrame * sizeof(qint16);
constexpr qint64 AudioDurationUs = (1000000LL * AudioFrameDecoder::SamplesPerFrame
                                    + AudioFrameDecoder::DefaultSampleRate - 1)
    / AudioFrameDecoder::DefaultSampleRate;
constexpr qint64 MaxTimestamp = 1000000LL * std::numeric_limits<quint32>::max() + 999999;
constexpr qint64 MaxPendingBytes = 64 * 1024 * 1024;
constexpr auto FooterMagic = "MAVEND01";

enum class Encoding : quint16 {
    AudioDeflate = 1, AudioRaw = 2, VideoJpeg = 3,
    AudioDeflateWithReference = 4, AudioRawWithReference = 5
};

bool includesReference(Encoding encoding)
{
    return encoding == Encoding::AudioDeflateWithReference || encoding == Encoding::AudioRawWithReference;
}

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

bool validEntry(const Entry &entry, qint64 indexOffset, bool allowReference)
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
    case Encoding::AudioDeflateWithReference:
        return allowReference && entry.bytes > 4 + ReferenceBytes
            && entry.bytes < AudioFrameDecoder::FramePayloadBytes + ReferenceBytes;
    case Encoding::AudioRawWithReference:
        return allowReference && entry.bytes == AudioFrameDecoder::FramePayloadBytes + ReferenceBytes;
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

bool validJpeg(const QByteArray &payload, bool firstFrame)
{
    if (payload.size() < 4 || payload.size() > ProtocolCodec::MaxPayloadSize
        || !payload.startsWith("\xff\xd8") || !payload.contains("\xff\xd9")) {
        return false;
    }
    QBuffer buffer;
    buffer.setData(payload);
    buffer.open(QIODevice::ReadOnly);
    QImageReader jpeg(&buffer, "JPEG");
    // Confirm a decodable image on first contact. For subsequent frames,
    // reject malformed headers without reconstructing each 1080p image twice.
    return firstFrame ? !jpeg.read().isNull() : !jpeg.size().isEmpty();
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
        m_audioSeen = m_videoSeen = m_referenceSeen = false;
        m_file = std::make_unique<QSaveFile>(path);
        if (!m_file->open(QIODevice::WriteOnly) || m_file->write(fileHeader()) != HeaderSize) {
            return abort(QStringLiteral("无法创建录制文件：%1").arg(m_file->errorString()));
        }
        return {};
    }

    QString append(FrameType type, quint32 sec, quint32 us, const QByteArray &payload, const QByteArray &reference)
    {
        if (!m_file) {
            return {}; // A previous frame already reported the failure.
        }
        if (us >= 1000000) {
            return abort(QStringLiteral("设备帧的微秒时间戳无效"));
        }
        if (!reference.isEmpty() && (type != FrameType::Audio || reference.size() != ReferenceBytes)) {
            return abort(QStringLiteral("B3 参考音频需要与阵列帧对应的 200 个单声道 PCM16 采样点"));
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
            if (!reference.isEmpty()) {
                stored.append(reference);
                encoding = encoding == Encoding::AudioDeflate
                    ? Encoding::AudioDeflateWithReference : Encoding::AudioRawWithReference;
                m_referenceSeen = true;
            }
            m_audioSeen = true;
            m_endUs = std::max(m_endUs, stamp + AudioDurationUs);
        } else {
            if (!validJpeg(payload, !m_videoSeen)) {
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
        if (m_referenceSeen && (!m_file->seek(0) || m_file->write("MAVRAW03", 8) != 8 || !m_file->seek(indexOffset))) {
            return abort(QStringLiteral("写入 B3 录制文件头失败：%1").arg(m_file->errorString()));
        }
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
    bool m_referenceSeen = false;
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
    if (m_saving) {
        return report(QStringLiteral("正在保存上一段录制"), error);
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
    const QByteArray reference = frame.recordedReference;
    const qint64 cost = payload.size() + reference.size() + EntrySize;
    if (m_pendingBytes.load() + cost > MaxPendingBytes) {
        const QString message = QStringLiteral("写入速度不足，录制缓存已满，文件未保存");
        m_cancelled = true;
        QMetaObject::invokeMethod(m_writer, [this, message] { m_writer->abort(message); });
        reportFailure(message);
        return;
    }
    m_pendingBytes += cost;
    QMetaObject::invokeMethod(m_writer, [this, payload, reference, cost, type = frame.type,
                                         sec = frame.timestampSeconds, us = frame.timestampMicros,
                                         generation = m_generation] {
        const QString message = m_cancelled ? QString() : m_writer->append(type, sec, us, payload, reference);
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
    if (m_recording || m_saving) {
        m_recording = m_saving = false;
        // finish() retains its result. If an asynchronous finish is already
        // queued, this call follows it on the writer thread.
        QMetaObject::invokeMethod(m_writer, [&] { m_error = m_writer->finish(); },
                                  Qt::BlockingQueuedConnection);
    }
    return report(m_error, error);
}

void AvSessionRecorder::stopAsync()
{
    if (!m_recording) {
        return;
    }
    m_recording = false;
    m_saving = true;
    QMetaObject::invokeMethod(m_writer, [this, generation = m_generation] {
        const QString result = m_writer->finish();
        QMetaObject::invokeMethod(this, [this, generation, result] {
            if (m_saving && m_generation == generation) {
                m_saving = false;
                m_error = result;
                emit saved(result);
            }
        });
    });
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
        const QByteArray header = m_file.read(HeaderSize);
        const QByteArray expected = fileHeader();
        simulatedReference = header.startsWith("MAVSIM03");
        const bool version3 = header.startsWith("MAVRAW03") || simulatedReference;
        const bool compatible = header == expected
            || ((header.startsWith("MAVRAW02") || version3) && header.sliced(8) == expected.sliced(8));
        if (!compatible || footerAt < HeaderSize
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
        qint64 previousVideo = -1;
        qint64 expectedEndUs = 0;
        bool hasAudio = false;
        bool hasVideo = false;
        for (qint64 i = 0; i < m_count;) {
            if (QThread::currentThread()->isInterruptionRequested()) {
                return QStringLiteral("已取消打开录制");
            }
            const qint64 count = std::min<qint64>(2048, m_count - i);
            const QByteArray block = m_file.read(count * EntrySize);
            if (block.size() != count * EntrySize) {
                return QStringLiteral("录制索引已截断");
            }
            hash.addData(block);
            for (qint64 j = 0; j < count; ++j) {
                const Entry entry = decodeEntry(block.constData() + j * EntrySize);
                if (!validEntry(entry, m_indexOffset, version3) || entry.timestamp < previous) {
                    return QStringLiteral("录制索引包含无效的帧");
                }
                hasReference |= includesReference(entry.encoding);
                if (previous < 0) {
                    m_startUs = entry.timestamp;
                }
                if ((i + j) % IndexBlockSize == 0) {
                    m_blocks.append({entry.timestamp, previousVideo});
                }
                previous = entry.timestamp;
                const bool audio = entry.encoding != Encoding::VideoJpeg;
                if (!audio) {
                    previousVideo = i + j;
                }
                hasAudio |= audio;
                hasVideo |= !audio;
                expectedEndUs = std::max(expectedEndUs, entry.timestamp + (audio ? AudioDurationUs : 0));
            }
            i += count;
        }
        hash.addData(QByteArrayView(footer).first(16));
        if (hash.result() != footer.mid(16, 32) || !hasAudio || !hasVideo
            || hasReference != version3 || endUs != expectedEndUs) {
            return QStringLiteral("音视频索引不完整或校验失败");
        }
        durationUs = endUs - m_startUs;
        return {};
    }

    void rewind()
    {
        m_cursor = 0;
    }

    // Locate the next complete protocol frame, and the image that would
    // already be on screen at this position. Long audio-only gaps cost one
    // index-block scan, regardless of the distance to the previous video.
    bool seek(qint64 relativeUs, HostFrame &preview)
    {
        const qint64 timestamp = m_startUs + relativeUs;
        const auto first = std::lower_bound(m_blocks.cbegin(), m_blocks.cend(), timestamp,
            [](const SeekBlock &block, qint64 stamp) { return block.firstTimestamp < stamp; });
        const qint64 lowerBlock = std::max<qint64>(0, first - m_blocks.cbegin() - 1);
        m_cursor = lowerBlock * IndexBlockSize;
        Entry entry {};
        while (m_cursor < m_count) {
            if (!readEntry(m_cursor, entry)) {
                return false;
            }
            if (entry.timestamp >= timestamp) {
                break;
            }
            ++m_cursor;
        }

        const auto last = std::upper_bound(first, m_blocks.cend(), timestamp,
            [](qint64 stamp, const SeekBlock &block) { return stamp < block.firstTimestamp; });
        const qint64 upperBlock = last - m_blocks.cbegin() - 1;
        qint64 videoIndex = m_blocks.at(upperBlock).previousVideo;
        for (qint64 i = upperBlock * IndexBlockSize; i < m_count; ++i) {
            if (!readEntry(i, entry)) {
                return false;
            }
            if (entry.timestamp > timestamp) {
                break;
            }
            if (entry.encoding == Encoding::VideoJpeg) {
                videoIndex = i;
            }
        }
        return videoIndex < 0 || (readEntry(videoIndex, entry) && readFrame(entry, preview));
    }

    bool atEnd() const { return m_cursor == m_count; }
    void moveFileToThread(QThread *thread) { m_file.moveToThread(thread); }

    bool next(Entry &entry, HostFrame &frame)
    {
        if (!readEntry(m_cursor, entry) || !readFrame(entry, frame)) {
            return false;
        }
        ++m_cursor;
        return true;
    }

    qint64 relativeUs(const Entry &entry) const { return entry.timestamp - m_startUs; }
    qint64 durationUs = 0;
    bool hasReference = false;
    bool simulatedReference = false;

private:
    static constexpr int IndexBlockSize = 256;
    struct SeekBlock {
        qint64 firstTimestamp;
        qint64 previousVideo;
    };

    bool readEntry(qint64 index, Entry &entry)
    {
        const qint64 block = index / IndexBlockSize;
        if (block != m_cachedBlock) {
            const qint64 first = block * IndexBlockSize;
            const qint64 size = std::min<qint64>(IndexBlockSize, m_count - first) * EntrySize;
            if (!m_file.seek(m_indexOffset + first * EntrySize)) {
                return false;
            }
            m_indexBlock = m_file.read(size);
            if (m_indexBlock.size() != size) {
                return false;
            }
            m_cachedBlock = block;
        }
        entry = decodeEntry(m_indexBlock.constData() + (index % IndexBlockSize) * EntrySize);
        return validEntry(entry, m_indexOffset, hasReference);
    }

    bool readFrame(const Entry &entry, HostFrame &frame)
    {
        if (!m_file.seek(entry.offset)) {
            return false;
        }
        QByteArray data = m_file.read(entry.bytes);
        if (data.size() != entry.bytes || qChecksum(data) != entry.checksum) {
            return false;
        }
        frame.recordedReference.clear();
        if (includesReference(entry.encoding)) {
            frame.recordedReference = data.right(ReferenceBytes);
            data.chop(ReferenceBytes);
        }
        if (entry.encoding == Encoding::AudioDeflate || entry.encoding == Encoding::AudioDeflateWithReference) {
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
        return true;
    }

    QFile m_file;
    QByteArray m_indexBlock;
    QVector<SeekBlock> m_blocks;
    qint64 m_cachedBlock = -1;
    qint64 m_count = 0;
    qint64 m_cursor = 0;
    qint64 m_indexOffset = 0;
    qint64 m_startUs = 0;
};

class AvSessionPlayer::OpenRequest : public QThread
{
public:
    OpenRequest(const QString &path, AvSessionPlayer *player)
        : QThread(player), path(path)
    {
    }

    ~OpenRequest() override
    {
        requestInterruption();
        wait();
    }

    const QString path;
    QString error;
    std::unique_ptr<Reader> reader;

private:
    void run() override
    {
        reader = std::make_unique<Reader>();
        error = reader->open(path);
        if (error.isEmpty() && !isInterruptionRequested()) {
            reader->moveFileToThread(thread());
        } else {
            reader.reset();
        }
    }
};

class AvSessionPlayer::ReadAhead : public QThread
{
public:
    enum class Result { Waiting, Scheduled, Ready, End, Error };

    ReadAhead(Reader *reader, AvSessionPlayer *player, qint64 seekPosition = -1)
        : m_reader(reader), m_player(player), m_generation(player->m_readGeneration),
          m_seekPosition(seekPosition)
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
        m_bytes -= m_queue.head().frame.payload.size() + m_queue.head().frame.recordedReference.size();
        m_queue.dequeue();
        m_space.wakeOne();
    }

private:
    void run() override
    {
        if (m_seekPosition >= 0) {
            HostFrame preview;
            const bool ok = m_reader->seek(m_seekPosition, preview);
            QMetaObject::invokeMethod(m_player, [player = m_player, generation = m_generation,
                                                ok, preview = std::move(preview)] {
                if (player->m_readGeneration != generation) {
                    return;
                }
                player->m_seeking = false;
                if (!ok) {
                    player->stop();
                    emit player->failed(QStringLiteral("无法读取该位置的音视频帧"));
                    return;
                }
                if (!preview.payload.isEmpty()) {
                    emit player->frameReady(preview);
                }
                if (player->m_readGeneration == generation && player->m_playing) {
                    player->m_timer.start(0);
                }
            });
            if (!ok) {
                m_reader->moveFileToThread(thread());
                return;
            }
        } else {
            m_reader->rewind();
        }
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
            const bool ok = m_reader->next(entry, frame);
            QMutexLocker lock(&m_mutex);
            if (!ok) {
                m_error = true;
                break;
            }
            m_bytes += frame.payload.size() + frame.recordedReference.size();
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
            QMetaObject::invokeMethod(m_player, [player = m_player, generation = m_generation] {
                if (player->m_readGeneration == generation && player->m_playing
                    && !player->m_seeking && !player->m_timer.isActive()) {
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
    quint64 m_generation;
    qint64 m_seekPosition;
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
    cancelOpen();
    auto reader = std::make_unique<Reader>();
    const QString message = reader->open(path);
    if (message.isEmpty()) {
        close();
        m_reader = std::move(reader);
    }
    return report(message, error);
}

void AvSessionPlayer::openAsync(const QString &path)
{
    cancelOpen();
    auto *request = new OpenRequest(path, this);
    m_openRequest = request;
    connect(request, &QThread::finished, this, [this, request] {
        request->deleteLater();
        if (m_openRequest != request) {
            return;
        }
        m_openRequest = nullptr;
        if (request->reader) {
            stop();
            m_reader = std::move(request->reader);
        }
        emit opened(request->path, request->error);
    });
    request->start();
}

void AvSessionPlayer::cancelOpen()
{
    if (m_openRequest) {
        m_openRequest->requestInterruption();
        m_openRequest = nullptr;
    }
}

void AvSessionPlayer::play()
{
    if (m_reader) {
        stop();
        m_readAhead = std::make_unique<ReadAhead>(m_reader.get(), this);
        m_playing = true;
        m_timer.start(0);
    }
}

void AvSessionPlayer::pause()
{
    if (m_playing) {
        ++m_generation;
        m_offsetUs = positionUs();
        m_clock.invalidate();
        m_timer.stop();
        m_playing = false;
        m_paused = true;
    }
}

void AvSessionPlayer::resume()
{
    if (m_paused) {
        m_paused = false;
        m_playing = true;
        if (!m_seeking) {
            m_timer.start(0);
        }
    }
}

void AvSessionPlayer::seek(qint64 positionMs)
{
    if (!m_reader) {
        return;
    }
    const bool playing = m_playing;
    stop();
    m_offsetUs = std::min(std::clamp(positionMs, 0LL, durationMs()) * 1000,
                          m_reader->durationUs);
    if (m_offsetUs < m_reader->durationUs) {
        m_playing = playing;
        m_paused = !playing;
    }
    m_seeking = true;
    m_readAhead = std::make_unique<ReadAhead>(m_reader.get(), this, m_offsetUs);
}

void AvSessionPlayer::stop()
{
    ++m_generation;
    ++m_readGeneration;
    m_timer.stop();
    m_clock.invalidate();
    m_seeking = false;
    m_playing = m_paused = false;
    m_offsetUs = 0;
    m_readAhead.reset();
}

void AvSessionPlayer::close()
{
    cancelOpen();
    stop();
    m_reader.reset();
}

bool AvSessionPlayer::hasRecordedReference() const
{
    return m_reader && m_reader->hasReference;
}

bool AvSessionPlayer::isSimulatedReference() const
{
    return m_reader && m_reader->simulatedReference;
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
            m_offsetUs = position;
            m_clock.invalidate();
            return;
        }
        if (result == ReadAhead::Result::Error) {
            stop();
            emit failed(QStringLiteral("音视频帧已损坏或无法读取"));
            return;
        }
        const qint64 delay = due - position;
        if (delay > 0) {
            if (!m_clock.isValid()) {
                m_clock.start();
            }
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
