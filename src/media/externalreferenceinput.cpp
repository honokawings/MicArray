#include "media/externalreferenceinput.h"

#include "media/noisereductionworker.h"

#include <QAudioDevice>
#include <QAudioSource>
#include <QMediaDevices>

namespace MicArray {

int externalReferenceDeviceIndex(const QStringList &deviceNames, const QString &preferredName,
                                 const QList<QByteArray> &deviceIds, const QByteArray &preferredId,
                                 bool independent)
{
    if (deviceNames.isEmpty()) {
        return -1;
    }
    if (!preferredId.isEmpty() && (independent || !preferredName.isEmpty())) {
        const int index = static_cast<int>(deviceIds.indexOf(preferredId));
        if (index >= 0 && index < deviceNames.size()) {
            return index;
        }
        if (independent) {
            return -1;
        }
    }
    const auto found = deviceNames.indexOf(preferredName);
    if (independent) {
        // Upgrade an explicit, unambiguous name once. Never substitute the
        // default input (often the built-in array) for an absent B3 receiver.
        if (preferredName.isEmpty() || deviceNames.count(preferredName) != 1
            || deviceIds.value(found).isEmpty()) {
            return -1;
        }
        return static_cast<int>(found);
    }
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

void ExternalReferenceInput::setCapture(bool enabled, const QString &preferredName, int sampleRate,
                                        const QByteArray &preferredId, bool independent)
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
    m_preferredId = preferredId;
    m_independent = independent;
    refreshDevice();
}

void ExternalReferenceInput::refreshDevice()
{
    const auto inputs = QMediaDevices::audioInputs();
    QStringList names;
    QList<QByteArray> ids;
    for (const auto &device : inputs) {
        names.append(device.description());
        ids.append(device.id());
    }
    const int index = externalReferenceDeviceIndex(names, m_preferredName, ids, m_preferredId, m_independent);
    if (m_independent && index >= 0) {
        m_preferredId = ids.at(index);
    }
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
        if (m_independent) {
            emit statusChanged(m_preferredId.isEmpty()
                ? tr("请选择 B3 参考输入，B1、B2 继续工作")
                : tr("已选 B3 未连接，B1、B2 继续工作"));
        } else {
            emit statusChanged(tr("未检测到麦克风，参考输入暂无数据"));
        }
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
        emit statusChanged(tr("麦克风“%1”未提供有效的音频格式，参考输入暂无数据").arg(device.description()));
        return;
    }
    m_source = new QAudioSource(device, format, this);
    m_source->setBufferSize(format.bytesForDuration(50000));
    QIODevice *stream = m_source->start();
    if (!stream || m_source->error() != QAudio::NoError) {
        closeDevice();
        emit statusChanged(tr("无法打开麦克风“%1”，参考输入暂无数据").arg(device.description()));
        return;
    }
    emit statusChanged({});
    connect(stream, &QIODevice::readyRead, m_source, [this, stream, format] {
        emit samplesCaptured(stream->readAll(), format);
    });
    connect(m_source, &QAudioSource::stateChanged, m_source, [this, name = device.description()](QAudio::State state) {
        if (state == QAudio::StoppedState && m_source->error() != QAudio::NoError) {
            emit inputChanged();
            emit statusChanged(tr("麦克风“%1”采集已中断，参考输入暂无数据").arg(name));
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
