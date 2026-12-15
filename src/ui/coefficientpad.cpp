#include "ui/coefficientpad.h"

#include "media/noisereductiontypes.h"
#include "ui/parameterslider.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace MicArray {
namespace {

// Keep the two decimals used by the previous editor, including quarter steps.
constexpr int Scale = 100;

} // namespace

CoefficientPad::CoefficientPad(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("coefficientPad"));
    setAccessibleName(tr("双点抑制系数"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(3);

    const auto addSlider = [this, layout](const QString &name, const QString &title, double defaultValue) {
        auto *slider = new ParameterSlider(Qt::Horizontal, this);
        slider->setObjectName(name + QStringLiteral("SuppressionSlider"));
        slider->setAccessibleName(title);
        slider->setRange(0, qRound(DualSuppressionMaximum * Scale));
        slider->setSingleStep(Scale / 10);
        slider->setPageStep(Scale);
        slider->setToolTip(tr("范围 0–10，调到 0 关闭该点。方向键微调 0.1，双击或按 Ctrl+Home 恢复为 %1。")
                               .arg(defaultValue));
        slider->installEventFilter(this);

        auto *header = new QHBoxLayout;
        auto *label = new QLabel(title, this);
        label->setBuddy(slider);
        auto *readout = new QLabel(this);
        readout->setObjectName(name + QStringLiteral("SuppressionValue"));
        readout->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        header->addWidget(label);
        header->addWidget(readout, 1);
        layout->addLayout(header);
        layout->addWidget(slider);

        connect(slider, &ParameterSlider::resetRequested, this, [slider, defaultValue] {
            slider->setValue(qRound(defaultValue * Scale));
        });
        connect(slider, &QSlider::valueChanged, this, [this, slider, readout](int value) {
            readout->setText(QString::number(double(value) / Scale, 'f', 2));
            slider->setAccessibleDescription(tr("当前 %1。%2").arg(readout->text(), slider->toolTip()));
            const auto values = coefficients();
            emit coefficientsChanged(values.x(), values.y());
            if (!slider->isSliderDown()) {
                emit editingFinished();
            }
        });
        connect(slider, &QSlider::sliderReleased, this, &CoefficientPad::editingFinished);
        return slider;
    };

    const NoiseReductionSettings defaults;
    m_b1 = addSlider(QStringLiteral("b1"), tr("B1 抑制系数"), defaults.dualB1SuppressionCoefficient);
    m_b2 = addSlider(QStringLiteral("b2"), tr("B2 抑制系数"), defaults.dualB2SuppressionCoefficient);
    setFocusProxy(m_b1);
    setCoefficients(defaults.dualB1SuppressionCoefficient, defaults.dualB2SuppressionCoefficient);
}

void CoefficientPad::setCoefficients(double b1, double b2)
{
    // Update both readouts without forwarding partially restored values to the worker.
    const QSignalBlocker blocker(this);
    m_b1->setValue(qRound(b1 * Scale));
    m_b2->setValue(qRound(b2 * Scale));
}

QPointF CoefficientPad::coefficients() const
{
    return {double(m_b1->value()) / Scale, double(m_b2->value()) / Scale};
}

bool CoefficientPad::isDragging() const
{
    return m_b1->isSliderDown() || m_b2->isSliderDown();
}

bool CoefficientPad::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Wheel) {
        event->ignore();
        return true;
    }
    if ((watched == m_b1 || watched == m_b2) && event->type() == QEvent::Hide) {
        static_cast<ParameterSlider *>(watched)->setSliderDown(false);
    }
    return QWidget::eventFilter(watched, event);
}

} // namespace MicArray
