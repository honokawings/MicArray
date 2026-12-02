#include "ui/coefficientpad.h"

#include "media/noisereductiontypes.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace MicArray {
namespace {

constexpr double Step = 0.25;
constexpr int HandleRadius = 7;
constexpr int LabelGap = 3;

} // namespace

CoefficientPad::CoefficientPad(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("coefficientPad"));
    setAccessibleName(QStringLiteral("双点抑制系数"));
    setToolTip(QStringLiteral("B1、B2 范围均为 0–10。左右调整 B1，上下调整 B2。方向键微调，按住 Shift 加速。"));
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    QSizePolicy policy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    policy.setHeightForWidth(true);
    setSizePolicy(policy);
    resize(sizeHint());
    setCoefficients(5, 5);
}

void CoefficientPad::setCoefficients(double b1, double b2)
{
    m_values = {std::clamp(b1, 0.0, DualSuppressionMaximum), std::clamp(b2, 0.0, DualSuppressionMaximum)};
    setAccessibleDescription(QStringLiteral("B1 %1，B2 %2。左右键调整 B1，上下键调整 B2。")
                                .arg(m_values.x()).arg(m_values.y()));
    update();
}

QSize CoefficientPad::sizeHint() const
{
    return {192, heightForWidth(192)};
}

QSize CoefficientPad::minimumSizeHint() const
{
    return {112, heightForWidth(112)};
}

int CoefficientPad::heightForWidth(int width) const
{
    return width + 2 * (fontMetrics().height() + LabelGap);
}

QRectF CoefficientPad::plotRect() const
{
    return QRectF(1, fontMetrics().height() + LabelGap + 1, width() - 2, width() - 2);
}

QRectF CoefficientPad::travelRect() const
{
    // Keep the full handle and its outline inside the square at both extremes.
    constexpr int inset = HandleRadius + 1;
    return plotRect().adjusted(inset, inset, -inset, -inset);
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
    const QRectF travel = travelRect();
    const QPointF handle(travel.left() + m_values.x() * travel.width() / DualSuppressionMaximum,
                         travel.bottom() - m_values.y() * travel.height() / DualSuppressionMaximum);
    p.setPen(QPen(colors.mid().color(), 0.7, Qt::DotLine));
    for (double fraction : {0.25, 0.5, 0.75}) {
        const double x = travel.left() + fraction * travel.width();
        const double y = travel.bottom() - fraction * travel.height();
        p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
    }
    p.setPen(colors.text().color());
    const int labelHeight = fontMetrics().height();
    p.drawText(QRectF(plot.left(), plot.top() - labelHeight - LabelGap, plot.width(), labelHeight),
               Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("B2  %1").arg(m_values.y(), 0, 'f', 2));
    p.drawText(QRectF(plot.left(), plot.bottom() + LabelGap, plot.width(), labelHeight),
               Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("B1  %1").arg(m_values.x(), 0, 'f', 2));
    p.setPen(QPen(accent, 1));
    p.drawLine(QPointF(plot.left(), handle.y()), handle);
    p.drawLine(QPointF(handle.x(), plot.bottom()), handle);
    p.setBrush(accent);
    p.setPen(QPen(colors.base().color(), 2));
    p.drawEllipse(handle, HandleRadius, HandleRadius);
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
    const QRectF travel = travelRect();
    const auto coefficient = [](double fraction) {
        const double position = std::clamp(fraction, 0.0, 1.0);
        return std::round(position * DualSuppressionMaximum / Step) * Step;
    };
    changeValues(coefficient((point.x() - travel.left()) / travel.width()),
                 coefficient((travel.bottom() - point.y()) / travel.height()));
}

void CoefficientPad::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        m_dragging = plotRect().contains(event->position());
        if (m_dragging) {
            setFocus(Qt::MouseFocusReason);
            moveTo(event->position());
            event->accept();
            return;
        }
    }
    QWidget::mousePressEvent(event);
}

void CoefficientPad::mouseMoveEvent(QMouseEvent *event)
{
    if (m_dragging && event->buttons().testFlag(Qt::LeftButton)) {
        moveTo(event->position());
    } else {
        setCursor(plotRect().contains(event->position()) ? Qt::CrossCursor : Qt::ArrowCursor);
    }
}

void CoefficientPad::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_dragging) {
        m_dragging = false;
        moveTo(event->position());
        emit editingFinished();
    } else {
        QWidget::mouseReleaseEvent(event);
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
