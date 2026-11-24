#pragma once

#include "mvidprotocol.h"

#include <QHostAddress>
#include <QObject>
#include <QTimer>
#include <QUdpSocket>
#include <functional>

namespace MicArray::Array128 {

struct MvidReceiverConfig
{
    QHostAddress bindAddress;
    quint16 bindPort = 0;
    QHostAddress sourceAddress;
    quint16 sourcePort = 0;
    int frameTimeoutMs = 500;
    // Must use the same epoch as audio (Pipeline::monotonicNowNs on that
    // pipeline instance). A wall clock or separate elapsed timer is not valid
    // for audio/video pairing. The callback must outlive the active receiver.
    std::function<qint64()> monotonicNowNs;
    QString validate() const;
    QByteArray deviceId(quint32 streamId) const;
};

// Owns its socket/timer in the caller's Qt thread. No hardware commands, camera
// register writes, network configuration or inferred source addresses.
class MvidReceiver final : public QObject
{
    Q_OBJECT
public:
    explicit MvidReceiver(QObject *parent = nullptr);
    bool start(const MvidReceiverConfig &config, QString *error = nullptr);
    void stop();
    bool isActive() const;
    QJsonObject snapshot() const;
signals:
    void frameReady(const MicArray::Array128::MvidFrame &frame);
    void errorOccurred(const QString &error);
private:
    void drain();
    void notifyError(const QString &error);
    MvidReceiverConfig m_config;
    QUdpSocket m_socket;
    QTimer m_expiry;
    MvidAssembler m_assembler;
    quint64 m_filtered = 0;
    quint64 m_oversized = 0;
    bool m_drainQueued = false;
    QString m_error;
    QJsonObject m_lastFrame;
    qint64 m_lastCompleteNs = -1;
};

} // namespace MicArray::Array128
