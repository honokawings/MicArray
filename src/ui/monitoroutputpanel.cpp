#include "ui/monitoroutputpanel.h"

#include "media/audioframedecoder.h"
#include "media/noisereductiontypes.h"
#include "ui/parameterslider.h"

#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace MicArray {

MonitorOutputPanel::MonitorOutputPanel(QWidget *parent)
    : QFrame(parent)
    , m_enabled(new QCheckBox(QStringLiteral("监听"), this))
    , m_source(new QComboBox(this))
    , m_gain(new ParameterSlider(Qt::Horizontal, this))
    , m_gainValue(new QLabel(this))
    , m_bufferRow(new QWidget(this))
    , m_buffer(new QSpinBox(m_bufferRow))
{
    setObjectName(QStringLiteral("monitorOutputPanel"));
    setProperty("panel", true);
    setAccessibleName(tr("监听输出"));
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 9, 14, 9);
    layout->setSpacing(4);
    m_enabled->setObjectName(QStringLiteral("monitorEnabledCheck"));
    m_enabled->setAccessibleName(QStringLiteral("播放监听音频"));

    auto *sourceLabel = new QLabel(tr("监听源"), this);
    sourceLabel->setBuddy(m_source);
    auto *sourceHeader = new QHBoxLayout;
    sourceHeader->addWidget(sourceLabel);
    sourceHeader->addStretch();
    sourceHeader->addWidget(m_enabled);
    layout->addLayout(sourceHeader);
    m_source->setObjectName(QStringLiteral("monitorSourceCombo"));
    m_source->setAccessibleName(QStringLiteral("监听源"));
    m_source->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    for (const auto source : {NoiseSignalSource::FirstElement, NoiseSignalSource::EnhancedA,
                              NoiseSignalSource::SuppressionB1, NoiseSignalSource::SuppressionB2,
                              NoiseSignalSource::Denoised}) {
        m_source->addItem(noiseSignalSourceName(source), static_cast<int>(source));
    }
    layout->addWidget(m_source);
    auto *gainHeader = new QHBoxLayout;
    gainHeader->setSpacing(3);
    auto *gainLabel = new QLabel(tr("增益"), this);
    gainLabel->setBuddy(m_gain);
    gainHeader->addWidget(gainLabel);
    m_gainValue->setObjectName(QStringLiteral("monitorGainValue"));
    m_gainValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    gainHeader->addWidget(m_gainValue, 1);
    layout->addLayout(gainHeader);
    m_gain->setObjectName(QStringLiteral("monitorGainSlider"));
    m_gain->setAccessibleName(QStringLiteral("监听增益"));
    // Store hundredths of a decibel to preserve values from the previous editor.
    m_gain->setRange(-6000, 4800);
    m_gain->setSingleStep(50);
    m_gain->setPageStep(300);
    setDefaultGainDb(NoiseReductionSettings{}.monitorGainDb);
    layout->addWidget(m_gain);

    auto *bufferLayout = new QHBoxLayout(m_bufferRow);
    bufferLayout->setContentsMargins(0, 0, 0, 0);
    auto *bufferLabel = new QLabel(tr("缓冲时间"), m_bufferRow);
    bufferLabel->setBuddy(m_buffer);
    bufferLayout->addWidget(bufferLabel);
    m_buffer->setObjectName(QStringLiteral("monitorBufferSpin"));
    m_buffer->setAccessibleName(QStringLiteral("监听缓冲"));
    m_buffer->setRange(50, 1000);
    m_buffer->setSingleStep(50);
    m_buffer->setSuffix(QStringLiteral(" ms"));
    m_buffer->setKeyboardTracking(false);
    bufferLayout->addWidget(m_buffer, 1);
    layout->addWidget(m_bufferRow);
    QWidget::setTabOrder(m_source, m_gain);
    QWidget::setTabOrder(m_gain, m_buffer);

    m_source->installEventFilter(this);
    m_gain->installEventFilter(this);
    m_buffer->installEventFilter(this);
    connect(m_enabled, &QCheckBox::toggled, this, &MonitorOutputPanel::settingsChanged);
    connect(m_source, &QComboBox::currentIndexChanged, this, &MonitorOutputPanel::settingsChanged);
    connect(m_buffer, &QSpinBox::valueChanged, this, &MonitorOutputPanel::settingsChanged);
    connect(m_gain, &ParameterSlider::resetRequested, this, [this] {
        m_gain->setValue(m_defaultGain);
    });
    connect(m_gain, &QSlider::valueChanged, this, [this](int value) {
        updateGainText();
        emit gainChanged(value / 100.0);
        if (!m_gain->isSliderDown()) {
            emit gainEditingFinished();
        }
    });
    connect(m_gain, &QSlider::sliderReleased, this, &MonitorOutputPanel::gainEditingFinished);
    restore(NoiseReductionSettings{});
    setDeveloperMode(false);
}

void MonitorOutputPanel::setDefaultGainDb(double gainDb)
{
    m_defaultGain = qRound(gainDb * 100.0);
    m_gain->setToolTip(tr("双击或按 Ctrl+Home 恢复为 %1 dB。方向键调整 0.5 dB，Page Up 和 Page Down 调整 3 dB。")
                           .arg(gainDb));
    updateGainText();
}

void MonitorOutputPanel::setExternalReferenceEnabled(bool enabled)
{
    const auto b2 = NoiseSignalSource::SuppressionB2;
    m_source->setItemText(m_source->findData(static_cast<int>(b2)), noiseSignalSourceName(b2, enabled));
}

void MonitorOutputPanel::updateGainText()
{
    const int value = m_gain->value();
    const int decimals = value % 100 == 0 ? 0 : value % 10 == 0 ? 1 : 2;
    m_gainValue->setText(tr("%1 dB").arg(value / 100.0, 0, 'f', decimals));
    m_gain->setAccessibleDescription(tr("当前 %1。%2").arg(m_gainValue->text(), m_gain->toolTip()));
}

void MonitorOutputPanel::restore(const NoiseReductionSettings &settings)
{
    const QSignalBlocker blocker(this);
    m_rawChannel = settings.rawMonitorChannel;
    m_enabled->setChecked(settings.monitorEnabled);
    m_source->setCurrentIndex(m_source->findData(static_cast<int>(settings.monitorSource)));
    m_gain->setValue(qRound(settings.monitorGainDb * 100.0));
    m_buffer->setValue(settings.monitorBufferMilliseconds);
}

void MonitorOutputPanel::applyTo(NoiseReductionSettings &settings) const
{
    settings.monitorEnabled = m_enabled->isChecked();
    settings.monitorSource = static_cast<NoiseSignalSource>(m_source->currentData().toInt());
    settings.rawMonitorChannel = m_rawChannel;
    if (qRound(settings.monitorGainDb * 100.0) != m_gain->value()) {
        settings.monitorGainDb = m_gain->value() / 100.0;
    }
    settings.firstPlotSource = settings.monitorSource;
    settings.secondPlotSource = settings.monitorSource;
    if (!m_bufferRow->isHidden()) {
        settings.monitorBufferMilliseconds = m_buffer->value();
    }
}

void MonitorOutputPanel::selectRawChannel(int channel)
{
    if (channel < 0 || channel >= AudioFrameDecoder::ChannelCount) {
        return;
    }
    const int raw = m_source->findData(static_cast<int>(NoiseSignalSource::FirstElement));
    if (m_source->currentIndex() == raw && m_rawChannel == channel) {
        return;
    }
    m_rawChannel = channel;
    if (m_source->currentIndex() == raw) {
        emit settingsChanged();
    } else {
        m_source->setCurrentIndex(raw);
    }
}

void MonitorOutputPanel::setDeveloperMode(bool enabled)
{
    if (!enabled && m_buffer->hasFocus()) {
        m_gain->setFocus(Qt::OtherFocusReason);
    }
    m_bufferRow->setVisible(enabled);
}

bool MonitorOutputPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Wheel) {
        event->ignore();
        return true;
    }
    return QFrame::eventFilter(watched, event);
}

} // namespace MicArray
