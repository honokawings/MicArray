#include "mvidprotocol.h"

#include <QtEndian>
#include <algorithm>
#include <stdexcept>

namespace MicArray::Array128 {
namespace {

template<typename T>
T readBe(const char *data)
{
    return qFromBigEndian<T>(reinterpret_cast<const uchar *>(data));
}

bool newerFrame(quint32 candidate, quint32 previous)
{
    const quint32 delta = candidate - previous;
    return delta != 0 && delta < 0x80000000U;
}

QImage rgb565Image(const QByteArray &pixels, int width, int height)
{
    QImage image(width, height, QImage::Format_RGB888);
    if (image.isNull()) return {};
    const auto *source = reinterpret_cast<const uchar *>(pixels.constData());
    for (int y = 0; y < height; ++y)
    {
        auto *row = image.scanLine(y);
        for (int x = 0; x < width; ++x)
        {
            const quint16 pixel = (quint16(source[0]) << 8) | source[1];
            source += 2;
            const int red = (pixel >> 11) & 31;
            const int green = (pixel >> 5) & 63;
            const int blue = pixel & 31;
            row[3 * x] = uchar((red << 3) | (red >> 2));
            row[3 * x + 1] = uchar((green << 2) | (green >> 4));
            row[3 * x + 2] = uchar((blue << 3) | (blue >> 2));
        }
    }
    return image;
}

} // namespace

std::optional<MvidPacket> decodeMvidDatagram(const QByteArray &bytes, QString *error)
{
    if (error) error->clear();
    const auto fail = [&](const char *reason) -> std::optional<MvidPacket>
    {
        if (error) *error = QString::fromLatin1(reason);
        return std::nullopt;
    };
    if (bytes.size() < MvidHeaderBytes || bytes.size() > MvidHeaderBytes + MvidMaxPayloadBytes)
        return fail("MVID datagram length outside 48..1200 bytes");
    const char *data = bytes.constData();
    if (bytes.first(4) != "MV01" || quint8(data[4]) != 1 || quint8(data[5]) != MvidHeaderBytes
        || quint8(data[6]) != 1)
        return fail("MVID magic/version/header/pixel format mismatch");
    MvidPacket packet;
    packet.flags = quint8(data[7]);
    if ((packet.flags & ~3U) != 0 || readBe<quint32>(data + 44) != 0)
        return fail("MVID reserved flags or field are nonzero");
    packet.streamId = readBe<quint32>(data + 8);
    packet.frameId = readBe<quint32>(data + 12);
    packet.timestampTicks = readBe<quint64>(data + 16);
    packet.width = readBe<quint16>(data + 24);
    packet.height = readBe<quint16>(data + 26);
    packet.strideBytes = readBe<quint16>(data + 28);
    const quint16 payloadBytes = readBe<quint16>(data + 30);
    packet.byteOffset = readBe<quint32>(data + 32);
    packet.frameBytes = readBe<quint32>(data + 36);
    packet.timestampFrequencyHz = readBe<quint32>(data + 40);
    if (packet.width == 0 || packet.width > 4096 || packet.height == 0 || packet.height > 4096
        || packet.strideBytes != 2U * packet.width
        || packet.frameBytes != 2U * packet.width * packet.height || packet.frameBytes > MvidMaxFrameBytes)
        return fail("MVID dimensions/stride/frame size mismatch");
    if (payloadBytes == 0 || payloadBytes > MvidMaxPayloadBytes || (payloadBytes & 1U) != 0
        || bytes.size() != MvidHeaderBytes + payloadBytes)
        return fail("MVID payload length mismatch or odd pixel byte count");
    const quint64 end = quint64(packet.byteOffset) + payloadBytes;
    if ((packet.byteOffset & 1U) != 0 || end > packet.frameBytes)
        return fail("MVID offset is unaligned or exceeds frame");
    if (packet.startsFrame() != (packet.byteOffset == 0) || packet.endsFrame() != (end == packet.frameBytes))
        return fail("MVID START/END flags do not match offsets");
    packet.payload = bytes.mid(MvidHeaderBytes);
    return packet;
}

QJsonObject MvidFrame::json() const
{
    return {{"stream_id", double(streamId)}, {"frame_id", double(frameId)},
        {"width", image.width()}, {"height", image.height()}, {"pixel_format", "rgb565be"},
        {"timestamp_ticks", QString::number(timestampTicks)},
        {"timestamp_frequency_hz", double(timestampFrequencyHz)},
        {"device_time_basis", timestampFrequencyHz == 0 ? "unknown" : "device_counter_only"},
        {"first_arrival_ns", QString::number(firstArrivalNs)},
        {"last_arrival_ns", QString::number(lastArrivalNs)},
        {"arrival_time_basis", "host_monotonic"}, {"exposure_time_verified", false},
        {"audio_video_hardware_sync_verified", false}, {"complete", true}};
}

MvidAssembler::MvidAssembler(qint64 frameTimeoutNs, quint32 maxFrameBytes)
    : m_timeoutNs(frameTimeoutNs), m_maxFrameBytes(maxFrameBytes)
{
    if (frameTimeoutNs <= 0 || maxFrameBytes < 2 || maxFrameBytes > MvidMaxFrameBytes)
        throw std::invalid_argument("Invalid MVID assembler limits");
}

void MvidAssembler::releaseFrame()
{
    m_active = false;
    m_pixels = QByteArray();
    m_header = MvidPacket();
    m_nextOffset = 0;
    m_firstArrivalNs = -1;
    m_lastArrivalNs = -1;
}

void MvidAssembler::discardActive(const QString &reason)
{
    if (m_active) ++m_dropped;
    releaseFrame();
    m_lastError = reason;
}

void MvidAssembler::reset()
{
    *this = MvidAssembler(m_timeoutNs, m_maxFrameBytes);
}

void MvidAssembler::endSession()
{
    discardActive(QStringLiteral("MVID receiver session ended"));
}

void MvidAssembler::switchStream(quint32 streamId)
{
    if (m_hasStream)
    {
        m_retiredStreams.push_back(m_streamId);
        if (m_retiredStreams.size() > 16) m_retiredStreams.pop_front();
        discardActive(QStringLiteral("MVID stream changed; partial frame discarded"));
    }
    m_streamId = streamId;
    m_hasStream = true;
    m_hasStartedFrame = false;
}

bool MvidAssembler::sameFrameMetadata(const MvidPacket &packet) const
{
    return packet.streamId == m_header.streamId && packet.frameId == m_header.frameId
        && packet.timestampTicks == m_header.timestampTicks && packet.width == m_header.width
        && packet.height == m_header.height && packet.strideBytes == m_header.strideBytes
        && packet.frameBytes == m_header.frameBytes
        && packet.timestampFrequencyHz == m_header.timestampFrequencyHz;
}

void MvidAssembler::expire(qint64 nowNs)
{
    if (m_active && nowNs >= m_firstArrivalNs && nowNs - m_firstArrivalNs >= m_timeoutNs)
    {
        ++m_timeouts;
        discardActive(QStringLiteral("MVID incomplete frame timed out"));
    }
}

std::optional<MvidFrame> MvidAssembler::ingest(const QByteArray &datagram, qint64 arrivalNs)
{
    ++m_datagrams;
    if (arrivalNs < 0 || (m_lastInputNs >= 0 && arrivalNs < m_lastInputNs))
    {
        ++m_discontinuities;
        discardActive(QStringLiteral("MVID host arrival clock is negative or moved backwards"));
        return std::nullopt;
    }
    m_lastInputNs = arrivalNs;
    expire(arrivalNs);
    QString error;
    const auto decoded = decodeMvidDatagram(datagram, &error);
    if (!decoded)
    {
        ++m_malformed;
        discardActive(error);
        return std::nullopt;
    }
    const auto &packet = *decoded;
    if (packet.frameBytes > m_maxFrameBytes)
    {
        ++m_malformed;
        discardActive(QStringLiteral("MVID frame exceeds configured memory limit"));
        return std::nullopt;
    }
    if (!m_hasStream || packet.streamId != m_streamId)
    {
        if (std::find(m_retiredStreams.begin(), m_retiredStreams.end(), packet.streamId) != m_retiredStreams.end())
        {
            ++m_retiredPackets;
            m_lastError = QStringLiteral("MVID packet belongs to a recently retired stream");
            return std::nullopt;
        }
        if (!packet.startsFrame())
        {
            ++m_orphans;
            m_lastError = QStringLiteral("MVID new stream requires a START packet");
            return std::nullopt;
        }
        switchStream(packet.streamId);
    }
    if (packet.startsFrame())
    {
        if (m_hasStartedFrame && !newerFrame(packet.frameId, m_lastStartedFrame))
        {
            ++m_oldFrames;
            if (m_active && packet.frameId == m_header.frameId)
                discardActive(QStringLiteral("MVID duplicate START invalidated active frame"));
            else
                m_lastError = QStringLiteral("MVID duplicate or old frame rejected");
            return std::nullopt;
        }
        if (m_active)
        {
            ++m_discontinuities;
            discardActive(QStringLiteral("MVID next frame arrived before previous frame completed"));
        }
        m_header = packet;
        m_header.payload.clear();
        m_pixels.resize(packet.frameBytes);
        m_nextOffset = 0;
        m_firstArrivalNs = arrivalNs;
        m_active = true;
        m_lastStartedFrame = packet.frameId;
        m_hasStartedFrame = true;
    }
    if (!m_active)
    {
        ++m_orphans;
        m_lastError = QStringLiteral("MVID packet has no active START frame");
        return std::nullopt;
    }
    if (!sameFrameMetadata(packet) || packet.byteOffset != m_nextOffset)
    {
        ++m_discontinuities;
        discardActive(QStringLiteral("MVID frame metadata or contiguous byte offset changed"));
        return std::nullopt;
    }
    std::copy(packet.payload.cbegin(), packet.payload.cend(), m_pixels.begin() + m_nextOffset);
    m_nextOffset += quint32(packet.payload.size());
    m_lastArrivalNs = arrivalNs;
    if (!packet.endsFrame()) return std::nullopt;
    MvidFrame frame;
    frame.image = rgb565Image(m_pixels, packet.width, packet.height);
    frame.streamId = packet.streamId;
    frame.frameId = packet.frameId;
    frame.timestampTicks = packet.timestampTicks;
    frame.timestampFrequencyHz = packet.timestampFrequencyHz;
    frame.firstArrivalNs = m_firstArrivalNs;
    frame.lastArrivalNs = m_lastArrivalNs;
    if (frame.image.isNull())
    {
        discardActive(QStringLiteral("MVID complete frame image allocation failed"));
        return std::nullopt;
    }
    ++m_completed;
    releaseFrame();
    return frame;
}

QJsonObject MvidAssembler::snapshot() const
{
    return {{"datagrams", QString::number(m_datagrams)}, {"malformed_datagrams", QString::number(m_malformed)},
        {"frames_completed", QString::number(m_completed)}, {"frames_dropped", QString::number(m_dropped)},
        {"orphan_packets", QString::number(m_orphans)}, {"discontinuities", QString::number(m_discontinuities)},
        {"frame_timeouts", QString::number(m_timeouts)}, {"retired_stream_packets", QString::number(m_retiredPackets)},
        {"duplicate_or_old_frames", QString::number(m_oldFrames)}, {"incomplete_frame", m_active},
        {"buffer_bytes", double(m_pixels.size())}, {"max_frame_bytes", double(m_maxFrameBytes)},
        {"frame_timeout_ms", double(m_timeoutNs) / 1e6}, {"last_error", m_lastError},
        {"device_timestamps_used_for_pairing", false}, {"hardware_validated", false}};
}

} // namespace MicArray::Array128
