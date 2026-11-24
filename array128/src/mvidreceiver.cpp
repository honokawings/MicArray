#include "mvidreceiver.h"

#include <QNetworkDatagram>

namespace MicArray::Array128 {

QString MvidReceiverConfig::validate() const
{
    if (bindAddress.isNull() || sourceAddress.isNull() || bindPort == 0 || sourcePort == 0)
        return QStringLiteral("MVID requires explicit bind/source IPv4 addresses and nonzero ports");
    if (bindAddress.protocol() != QAbstractSocket::IPv4Protocol
        || sourceAddress.protocol() != QAbstractSocket::IPv4Protocol
        || sourceAddress == QHostAddress::AnyIPv4 || sourceAddress == QHostAddress::Broadcast
        || sourceAddress.isMulticast() || bindAddress.isMulticast() || bindAddress == QHostAddress::Broadcast)
        return QStringLiteral("MVID source must be a specific IPv4 unicast address");
    if (frameTimeoutMs < 1 || frameTimeoutMs > 60000)
        return QStringLiteral("MVID frame timeout must be 1..60000 ms");
    if (!monotonicNowNs)
        return QStringLiteral("MVID requires an explicit host monotonic clock with the audio time origin");
    return {};
}

QByteArray MvidReceiverConfig::deviceId(quint32 streamId) const
{
    return QStringLiteral("mvid://%1:%2/stream/%3").arg(sourceAddress.toString())
        .arg(sourcePort).arg(streamId).toUtf8();
}

MvidReceiver::MvidReceiver(QObject *parent) : QObject(parent), m_socket(this), m_expiry(this)
{
    qRegisterMetaType<MvidFrame>();
    connect(&m_socket, &QUdpSocket::readyRead, this, &MvidReceiver::drain);
    connect(&m_socket, &QUdpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError)
    {
        const auto error = m_socket.errorString();
        stop();
        notifyError(error);
    });
    m_expiry.setInterval(50);
    connect(&m_expiry, &QTimer::timeout, this, [this]
    {
        if (m_config.monotonicNowNs) m_assembler.expire(m_config.monotonicNowNs());
    });
}

bool MvidReceiver::start(const MvidReceiverConfig &config, QString *error)
{
    if (error) error->clear();
    if (isActive())
    {
        if (error) *error = QStringLiteral("MVID receiver is already active; stop before changing source");
        return false;
    }
    const auto validation = config.validate();
    if (!validation.isEmpty())
    {
        if (error) *error = validation;
        notifyError(validation);
        return false;
    }
    m_config = config;
    m_assembler = MvidAssembler(qint64(config.frameTimeoutMs) * 1000000);
    m_filtered = m_oversized = 0;
    m_error.clear();
    m_lastFrame = {};
    m_lastCompleteNs = -1;
    if (!m_socket.bind(config.bindAddress, config.bindPort, QUdpSocket::DontShareAddress))
    {
        const auto reason = m_socket.errorString();
        if (error) *error = reason;
        notifyError(reason);
        return false;
    }
    m_socket.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 4 * 1024 * 1024);
    m_expiry.start();
    return true;
}

void MvidReceiver::stop()
{
    m_expiry.stop();
    m_socket.close();
    m_assembler.endSession();
    // Keep diagnostic counters/last frame as historical evidence. A subsequent
    // start creates a new assembler/session, so no partial frame can carry over.
}

bool MvidReceiver::isActive() const
{
    return m_socket.state() == QAbstractSocket::BoundState;
}

void MvidReceiver::notifyError(const QString &error)
{
    if (m_error == error) return;
    m_error = error;
    emit errorOccurred(error);
}

void MvidReceiver::drain()
{
    m_drainQueued = false;
    // Bound each event's work so malformed traffic cannot monopolize the UI.
    for (int count = 0; count < 256 && m_socket.hasPendingDatagrams(); ++count)
    {
        const auto pendingSize = m_socket.pendingDatagramSize();
        const auto datagram = m_socket.receiveDatagram(MvidHeaderBytes + MvidMaxPayloadBytes);
        const qint64 arrivalNs = m_config.monotonicNowNs();
        if (!datagram.isValid())
        {
            notifyError(m_socket.errorString());
            break;
        }
        if (datagram.senderAddress() != m_config.sourceAddress || datagram.senderPort() != m_config.sourcePort)
        {
            ++m_filtered;
            continue;
        }
        if (pendingSize > MvidHeaderBytes + MvidMaxPayloadBytes)
        {
            ++m_oversized;
            // Do not parse a truncated UDP datagram as a valid MVID packet.
            m_assembler.ingest(QByteArray(), arrivalNs);
            continue;
        }
        const auto frame = m_assembler.ingest(datagram.data(), arrivalNs);
        if (frame)
        {
            m_lastFrame = frame->json();
            m_lastCompleteNs = frame->lastArrivalNs;
            emit frameReady(*frame);
        }
    }
    if (m_socket.hasPendingDatagrams() && !m_drainQueued)
    {
        m_drainQueued = true;
        QTimer::singleShot(0, this, &MvidReceiver::drain);
    }
}

QJsonObject MvidReceiver::snapshot() const
{
    auto result = m_assembler.snapshot();
    result["active"] = isActive();
    result["bind_address"] = m_config.bindAddress.toString();
    result["bind_port"] = int(m_config.bindPort);
    result["source_address"] = m_config.sourceAddress.toString();
    result["source_port"] = int(m_config.sourcePort);
    result["source_filtered_datagrams"] = QString::number(m_filtered);
    result["oversized_datagrams"] = QString::number(m_oversized);
    result["socket_error"] = m_error;
    result["last_complete_frame"] = m_lastFrame;
    const qint64 nowNs = m_config.monotonicNowNs ? m_config.monotonicNowNs() : -1;
    result["last_frame_is_current"] = isActive() && m_lastCompleteNs >= 0
        && nowNs >= m_lastCompleteNs && nowNs - m_lastCompleteNs < qint64(m_config.frameTimeoutMs) * 1000000;
    result["protocol"] = QStringLiteral("MVID v1 / development protocol, not hardware acceptance");
    return result;
}

} // namespace MicArray::Array128
