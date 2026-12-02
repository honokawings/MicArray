#include "media/externalreferenceinput.h"

#include "media/noisereductionworker.h"

#include <QAudioDevice>
#include <QAudioSource>
#include <QMediaDevices>

namespace MicArray {

int externalReferenceDeviceIndex(const QStringList &deviceNames, const QString &preferredName)
{
    if (deviceNames.isEmpty()) {
        return -1;
    }
    const auto found = deviceNames.indexOf(preferredName);
    return preferredName.isEmpty() || found < 0 ? 0 : static_cast<int>(found);
}

ExternalReferenceInput::ExternalReferenceInput(NoiseReductionWorker *worker)
    : QObject(worker)
{
    connect(worker, &NoiseReductionWorker::externalReferenceCaptureRequested,
            this, &ExternalReferenceInput::setCapture);
    connect(this, &ExternalReferenceInput::inputChanged, worker, &NoiseReductionWorker::externalReferenceInputChanged);
    connect(this, &ExternalReferenceInput::samplesCaptured, worker, &NoiseReductionWorker::appendExternalReferencePcm);
    connect(this, &ExternalReferenceInput::statusChanged, worker, &NoiseReductionWorker::externalReferenceStatusChanged);
}

void ExternalReferenceInput::setCapture(bool enabled, const QString &preferredName, int sampleRate)
{
    if (!enabled) {
        closeDevice();
        delete m_devices;
        m_devices = nullptr;
        emit statusChanged({});
        return;
    }
    if (!m_devices) {
        // Created here after the processing worker has moved to its own thread.
        m_devices = new QMediaDevices(this);
        connect(m_devices, &QMediaDevices::audioInputsChanged, m_devices, [this] { refreshDevice(); });
    }
    if (m_sampleRate != sampleRate) {
        closeDevice();
    }
    m_sampleRate = sampleRate;
    m_preferredName = preferredName;
    refreshDevice();
}

void ExternalReferenceInput::refreshDevice()
{
    const auto inputs = QMediaDevices::audioInputs();
    QStringList names;
    for (const auto &device : inputs) {
        names.append(device.description());
    }
    const int index = externalReferenceDeviceIndex(names, m_preferredName);
    if (index >= 0 && m_source && inputs.at(index).id() == m_deviceId && m_source->state() != QAudio::StoppedState) {
        return;
    }
    const QByteArray nextId = index < 0 ? QByteArray() : inputs.at(index).id();
    closeDevice();
    // Pausing releases the microphone. Resuming on the same device keeps the pending FFT window intact.
    if (m_deviceId != nextId) {
        m_deviceId = nextId;
        emit inputChanged();
    }
    if (index < 0) {
        emit statusChanged(tr("未检测到麦克风，B2 暂时静音"));
        return;
    }
    const auto &device = inputs.at(index);
    QAudioFormat format;
    format.setSampleRate(m_sampleRate);
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);
    if (!device.isFormatSupported(format)) {
        format = device.preferredFormat();
        QAudioFormat atArrayRate = format;
        atArrayRate.setSampleRate(m_sampleRate);
        if (device.isFormatSupported(atArrayRate)) {
            format = atArrayRate;
        }
    }
    if (!format.isValid()) {
        emit statusChanged(tr("麦克风“%1”未提供有效的音频格式，B2 暂时静音").arg(device.description()));
        return;
    }
    m_source = new QAudioSource(device, format, this);
    m_source->setBufferSize(format.bytesForDuration(50000));
    QIODevice *stream = m_source->start();
    if (!stream || m_source->error() != QAudio::NoError) {
        closeDevice();
        emit statusChanged(tr("无法打开麦克风“%1”，B2 暂时静音").arg(device.description()));
        return;
    }
    emit statusChanged({});
    connect(stream, &QIODevice::readyRead, m_source, [this, stream, format] {
        emit samplesCaptured(stream->readAll(), format);
    });
    connect(m_source, &QAudioSource::stateChanged, m_source, [this, name = device.description()](QAudio::State state) {
        if (state == QAudio::StoppedState && m_source->error() != QAudio::NoError) {
            emit inputChanged();
            emit statusChanged(tr("麦克风“%1”采集已中断，B2 暂时静音").arg(name));
        }
    });
}

void ExternalReferenceInput::closeDevice()
{
    if (m_source) {
        m_source->blockSignals(true);
        m_source->stop();
        delete m_source;
        m_source = nullptr;
    }
}

} // namespace MicArray
