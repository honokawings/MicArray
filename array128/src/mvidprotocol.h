#pragma once

#include <QByteArray>
#include <QImage>
#include <QJsonObject>
#include <QMetaType>
#include <QString>
#include <deque>
#include <optional>

namespace MicArray::Array128 {

inline constexpr int MvidHeaderBytes = 48;
inline constexpr int MvidMaxPayloadBytes = 1152;
inline constexpr quint32 MvidMaxFrameBytes = 32U * 1024U * 1024U;

// Device ticks are opaque. They are neither UTC nor exposure timestamps and
// are never mixed with the host monotonic clock by this decoder.
struct MvidPacket
{
    quint8 flags = 0;
    quint32 streamId = 0;
    quint32 frameId = 0;
    quint64 timestampTicks = 0;
    quint16 width = 0;
    quint16 height = 0;
    quint16 strideBytes = 0;
    quint32 byteOffset = 0;
    quint32 frameBytes = 0;
    quint32 timestampFrequencyHz = 0;
    QByteArray payload;
    bool startsFrame() const { return (flags & 1) != 0; }
    bool endsFrame() const { return (flags & 2) != 0; }
};

std::optional<MvidPacket> decodeMvidDatagram(const QByteArray &bytes, QString *error = nullptr);

struct MvidFrame
{
    QImage image;
    quint32 streamId = 0;
    quint32 frameId = 0;
    quint64 timestampTicks = 0;
    quint32 timestampFrequencyHz = 0;
    qint64 firstArrivalNs = -1;
    qint64 lastArrivalNs = -1;
    QJsonObject json() const;
};

// Single active frame. Loss/reordering/overlap drops that frame, never fills
// holes or presents a partial image. Frame IDs use serial-number arithmetic;
// forward gaps are allowed but older/duplicate STARTs are rejected. A bounded
// history rejects packets from the 16 most recently retired stream IDs.
class MvidAssembler
{
public:
    explicit MvidAssembler(qint64 frameTimeoutNs = 500000000,
                           quint32 maxFrameBytes = MvidMaxFrameBytes);
    std::optional<MvidFrame> ingest(const QByteArray &datagram, qint64 arrivalNs);
    void expire(qint64 nowNs);
    void endSession();
    void reset();
    bool hasIncompleteFrame() const { return m_active; }
    QJsonObject snapshot() const;
private:
    void discardActive(const QString &reason);
    void releaseFrame();
    void switchStream(quint32 streamId);
    bool sameFrameMetadata(const MvidPacket &packet) const;

    qint64 m_timeoutNs;
    quint32 m_maxFrameBytes;
    bool m_active = false;
    bool m_hasStream = false;
    bool m_hasStartedFrame = false;
    quint32 m_streamId = 0;
    quint32 m_lastStartedFrame = 0;
    std::deque<quint32> m_retiredStreams;
    MvidPacket m_header;
    QByteArray m_pixels;
    quint32 m_nextOffset = 0;
    qint64 m_firstArrivalNs = -1;
    qint64 m_lastArrivalNs = -1;
    qint64 m_lastInputNs = -1;
    quint64 m_datagrams = 0;
    quint64 m_malformed = 0;
    quint64 m_completed = 0;
    quint64 m_dropped = 0;
    quint64 m_orphans = 0;
    quint64 m_discontinuities = 0;
    quint64 m_timeouts = 0;
    quint64 m_retiredPackets = 0;
    quint64 m_oldFrames = 0;
    QString m_lastError;
};

} // namespace MicArray::Array128

Q_DECLARE_METATYPE(MicArray::Array128::MvidFrame)
