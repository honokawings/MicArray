#pragma once

#include <QAudioFormat>
#include <QObject>
#include <QStringList>

class QAudioSource;
class QMediaDevices;

namespace MicArray {

class NoiseReductionWorker;

int externalReferenceDeviceIndex(const QStringList &deviceNames, const QString &preferredName,
                                 const QList<QByteArray> &deviceIds = {}, const QByteArray &preferredId = {},
                                 bool independent = false);

class ExternalReferenceInput final : public QObject
{
    Q_OBJECT

public:
    explicit ExternalReferenceInput(NoiseReductionWorker *worker);

signals:
    void inputChanged();
    void samplesCaptured(const QByteArray &pcm, const QAudioFormat &format);
    void statusChanged(const QString &message);

private:
    void setCapture(bool enabled, const QString &preferredName, int sampleRate,
                    const QByteArray &preferredId, bool independent);
    void refreshDevice();
    void closeDevice();

    QMediaDevices *m_devices = nullptr;
    QAudioSource *m_source = nullptr;
    QString m_preferredName;
    QByteArray m_preferredId;
    bool m_independent = false;
    QByteArray m_deviceId;
    int m_sampleRate = 0;
};

} // namespace MicArray
