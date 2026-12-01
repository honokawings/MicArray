#include "ui/coefficientpad.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace MicArray {
namespace {

constexpr double Maximum = 100.0;
constexpr double Step = 0.25;

// A square-root scale gives the frequently used small coefficients more travel.
double coordinate(double coefficient)
{
    return std::sqrt(coefficient / Maximum);
}

} // namespace

CoefficientPad::CoefficientPad(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("coefficientPad"));
    setAccessibleName(QStringLiteral("双点抑制系数"));
    setToolTip(QStringLiteral("左右调整 B1，上下调整 B2。方向键微调，按住 Shift 加速。"));
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::CrossCursor);
    setMinimumSize(170, 135);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    setCoefficients(5, 5);
}

void CoefficientPad::setCoefficients(double b1, double b2)
{
    m_values = {std::clamp(b1, 0.0, Maximum), std::clamp(b2, 0.0, Maximum)};
    setAccessibleDescription(QStringLiteral("B1 %1，B2 %2。左右键调整 B1，上下键调整 B2。")
                                .arg(m_values.x()).arg(m_values.y()));
    update();
}

QRectF CoefficientPad::plotRect() const
{
    return QRectF(rect()).adjusted(30, 18, -17, -26);
}

void CoefficientPad::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF plot = plotRect();
    const auto colors = palette();
    const QColor accent = colors.highlight().color();
    p.setPen(QPen(hasFocus() ? accent : colors.mid().color(), hasFocus() ? 2 : 1));
    p.setBrush(colors.base());
    p.drawRoundedRect(plot, 5, 5);
    const QPointF handle(plot.left() + coordinate(m_values.x()) * plot.width(),
                         plot.bottom() - coordinate(m_values.y()) * plot.height());
    p.setPen(QPen(colors.mid().color(), 0.7, Qt::DotLine));
    for (double coefficient : {5.0, 25.0, 50.0}) {
        const double x = plot.left() + coordinate(coefficient) * plot.width();
        const double y = plot.bottom() - coordinate(coefficient) * plot.height();
        p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
    }
    p.setPen(colors.text().color());
    p.drawText(QRectF(0, plot.top() - 8, 26, 16), Qt::AlignCenter, QStringLiteral("B2"));
    p.drawText(QRectF(plot.right() - 16, plot.bottom() + 3, 30, 20), Qt::AlignCenter, QStringLiteral("B1"));
    p.setPen(QPen(accent, 1));
    p.drawLine(QPointF(plot.left(), handle.y()), handle);
    p.drawLine(QPointF(handle.x(), plot.bottom()), handle);
    p.setBrush(accent);
    p.setPen(QPen(colors.base().color(), 2));
    p.drawEllipse(handle, 7, 7);
}

void CoefficientPad::changeValues(double b1, double b2)
{
    const QPointF previous = m_values;
    setCoefficients(b1, b2);
    if (m_values != previous) {
        emit coefficientsChanged(m_values.x(), m_values.y());
    }
}

void CoefficientPad::moveTo(const QPointF &point)
{
    const QRectF plot = plotRect();
    const auto coefficient = [](double fraction) {
        const double position = std::clamp(fraction, 0.0, 1.0);
        return std::round(position * position * Maximum / Step) * Step;
    };
    changeValues(coefficient((point.x() - plot.left()) / plot.width()),
                 coefficient((plot.bottom() - point.y()) / plot.height()));
}

void CoefficientPad::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        setFocus(Qt::MouseFocusReason);
        moveTo(event->position());
        event->accept();
    }
}

void CoefficientPad::mouseMoveEvent(QMouseEvent *event)
{
    if (event->buttons() & Qt::LeftButton) {
        moveTo(event->position());
    }
}

void CoefficientPad::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        moveTo(event->position());
        emit editingFinished();
    }
}

void CoefficientPad::keyPressEvent(QKeyEvent *event)
{
    const double step = event->modifiers().testFlag(Qt::ShiftModifier) ? 2.5 : Step;
    switch (event->key()) {
    case Qt::Key_Left: changeValues(m_values.x() - step, m_values.y()); break;
    case Qt::Key_Right: changeValues(m_values.x() + step, m_values.y()); break;
    case Qt::Key_Up: changeValues(m_values.x(), m_values.y() + step); break;
    case Qt::Key_Down: changeValues(m_values.x(), m_values.y() - step); break;
    default: QWidget::keyPressEvent(event); return;
    }
    emit editingFinished();
}

} // namespace MicArray
