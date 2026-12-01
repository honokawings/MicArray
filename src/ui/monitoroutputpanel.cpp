#include "ui/monitoroutputpanel.h"

#include "media/noisereductiontypes.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

namespace MicArray {

MonitorOutputPanel::MonitorOutputPanel(QWidget *parent)
    : QFrame(parent)
    , m_enabled(new QCheckBox(QStringLiteral("监听"), this))
    , m_parameters(new QToolButton(this))
    , m_source(new QComboBox(this))
    , m_gain(new QDoubleSpinBox(this))
    , m_buffer(new QSpinBox(this))
    , m_form(new QFormLayout)
{
    setObjectName(QStringLiteral("monitorOutputPanel"));
    setProperty("panel", true);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    auto *layout = new QVBoxLayout(this);
    layout->setAlignment(Qt::AlignTop);
    layout->setContentsMargins(14, 8, 14, 8);
    layout->setSpacing(6);
    auto *header = new QHBoxLayout;
    auto *title = new QLabel(QStringLiteral("监听输出"), this);
    QFont titleFont = title->font();
    titleFont.setBold(true);
    title->setFont(titleFont);
    header->addWidget(title);
    header->addStretch();
    m_enabled->setObjectName(QStringLiteral("monitorEnabledCheck"));
    m_enabled->setAccessibleName(QStringLiteral("播放监听音频"));
    header->addWidget(m_enabled);
    m_parameters->setObjectName(QStringLiteral("monitorParametersButton"));
    m_parameters->setText(QStringLiteral("参数"));
    m_parameters->setAccessibleName(QStringLiteral("监听输出参数"));
    m_parameters->setToolTip(QStringLiteral("展开监听输出参数"));
    m_parameters->setCheckable(true);
    m_parameters->setAutoRaise(true);
    m_parameters->setFocusPolicy(Qt::StrongFocus);
    m_parameters->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_parameters->setArrowType(Qt::RightArrow);
    header->addWidget(m_parameters);
    layout->addLayout(header);

    m_source->setObjectName(QStringLiteral("monitorSourceCombo"));
    m_source->setAccessibleName(QStringLiteral("监听源"));
    for (const auto source : {NoiseSignalSource::FirstElement, NoiseSignalSource::EnhancedA,
                              NoiseSignalSource::SuppressionB1, NoiseSignalSource::SuppressionB2,
                              NoiseSignalSource::Denoised}) {
        m_source->addItem(noiseSignalSourceName(source), static_cast<int>(source));
    }
    m_gain->setObjectName(QStringLiteral("monitorGainSpin"));
    m_gain->setAccessibleName(QStringLiteral("监听增益"));
    m_gain->setRange(-60.0, 48.0);
    m_gain->setSuffix(QStringLiteral(" dB"));
    m_gain->setKeyboardTracking(false);
    m_buffer->setObjectName(QStringLiteral("monitorBufferSpin"));
    m_buffer->setAccessibleName(QStringLiteral("监听缓冲"));
    m_buffer->setRange(50, 1000);
    m_buffer->setSingleStep(50);
    m_buffer->setSuffix(QStringLiteral(" ms"));
    m_buffer->setKeyboardTracking(false);
    m_form->setContentsMargins(0, 0, 0, 0);
    m_form->setHorizontalSpacing(8);
    m_form->setVerticalSpacing(6);
    m_form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    m_form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_form->addRow(QStringLiteral("监听源"), m_source);
    m_form->addRow(QStringLiteral("增益"), m_gain);
    m_form->addRow(QStringLiteral("缓冲"), m_buffer);
    m_form->setRowVisible(m_gain, false);
    m_form->setRowVisible(m_buffer, false);
    layout->addLayout(m_form);

    m_source->installEventFilter(this);
    m_gain->installEventFilter(this);
    m_buffer->installEventFilter(this);
    connect(m_enabled, &QCheckBox::toggled, this, &MonitorOutputPanel::settingsChanged);
    connect(m_source, &QComboBox::currentIndexChanged, this, &MonitorOutputPanel::settingsChanged);
    connect(m_gain, &QDoubleSpinBox::valueChanged, this, &MonitorOutputPanel::settingsChanged);
    connect(m_buffer, &QSpinBox::valueChanged, this, &MonitorOutputPanel::settingsChanged);
    connect(m_parameters, &QToolButton::toggled, this, [this](bool expanded) {
        m_form->setRowVisible(m_gain, expanded);
        m_form->setRowVisible(m_buffer, expanded);
        m_parameters->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
        m_parameters->setToolTip(expanded ? QStringLiteral("收起监听输出参数")
                                          : QStringLiteral("展开监听输出参数"));
        emit parametersExpandedChanged(expanded);
    });
    restore(NoiseReductionSettings{});
    setDeveloperMode(false);
}

void MonitorOutputPanel::restore(const NoiseReductionSettings &settings)
{
    const QSignalBlocker blocker(this);
    m_enabled->setChecked(settings.monitorEnabled);
    m_source->setCurrentIndex(m_source->findData(static_cast<int>(settings.monitorSource)));
    m_gain->setValue(settings.monitorGainDb);
    m_buffer->setValue(settings.monitorBufferMilliseconds);
}

void MonitorOutputPanel::applyTo(NoiseReductionSettings &settings) const
{
    settings.monitorEnabled = m_enabled->isChecked();
    settings.monitorSource = static_cast<NoiseSignalSource>(m_source->currentData().toInt());
    settings.firstPlotSource = settings.monitorSource;
    settings.secondPlotSource = settings.monitorSource;
    if (m_parameters->isEnabled() && m_parameters->isChecked()) {
        settings.monitorGainDb = m_gain->value();
        settings.monitorBufferMilliseconds = m_buffer->value();
    }
}

void MonitorOutputPanel::setDeveloperMode(bool enabled)
{
    if (!enabled) {
        if (m_parameters->hasFocus() || m_gain->hasFocus() || m_buffer->hasFocus()) {
            m_source->setFocus(Qt::OtherFocusReason);
        }
        m_parameters->setChecked(false);
    }
    m_parameters->setEnabled(enabled);
    m_parameters->setVisible(enabled);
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
