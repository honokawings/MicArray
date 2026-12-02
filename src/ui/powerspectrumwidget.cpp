#include "ui/powerspectrumwidget.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>

namespace MicArray {

PowerSpectrumWidget::PowerSpectrumWidget(QWidget *parent)
    : QWidget(parent)
{
    setMinimumHeight(150);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void PowerSpectrumWidget::setSpectrum(
    const QString &sourceName,
    const QVector<float> &spectrumDbfs,
    int sampleRate)
{
    m_sourceName = sourceName;
    m_spectrumDbfs = spectrumDbfs;
    for (float &value : m_spectrumDbfs) {
        value = std::clamp(value, -120.0f, 0.0f);
    }
    m_sampleRate = std::clamp(sampleRate, 8000, 192000);
    update();
}

void PowerSpectrumWidget::clear()
{
    m_sourceName.clear();
    m_spectrumDbfs.clear();
    update();
}

void PowerSpectrumWidget::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor(53, 72, 91), 1));
    painter.setBrush(QColor(12, 18, 26));
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
    if (m_spectrumDbfs.size() < 2) {
        painter.setPen(QColor(159, 179, 200));
        painter.drawText(rect().adjusted(4, 2, -4, -2), Qt::AlignCenter, tr("等待音频数据"));
        return;
    }
    painter.setBrush(Qt::NoBrush);
    const int leftMargin = width() < 320 ? 41 : 49;
    const QRectF plot = rect().adjusted(leftMargin, 12, -34, -25);
    if (plot.isEmpty()) {
        return;
    }
    const QColor labelColor(174, 193, 211);
    const QPen grid(QColor(53, 72, 91), 1);
    painter.setPen(grid);
    painter.drawRect(plot);
    for (int division = 0; division <= 2; ++division) {
        const double y = plot.top() + plot.height() * division / 2.0;
        painter.setPen(labelColor);
        painter.drawText(QRectF(1, y - 9, leftMargin - 7, 18), Qt::AlignRight | Qt::AlignVCenter,
                         division == 0 ? QStringLiteral("dBFS")
                                       : QString::number(-division * 60));
        if (division == 1) {
            painter.setPen(grid);
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        }
    }
    const int frequencyDivisions = plot.width() < 130 ? 1 : plot.width() < 260 ? 2 : 4;
    for (int division = 0; division <= frequencyDivisions; ++division) {
        const double x = plot.left() + plot.width() * division / frequencyDivisions;
        if (division > 0 && division < frequencyDivisions) {
            painter.setPen(grid);
            painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        }
        painter.setPen(labelColor);
        const double khz = (m_sampleRate / 2000.0) * division / frequencyDivisions;
        const QString tick = division == frequencyDivisions
            ? QStringLiteral("%1 kHz").arg(khz, 0, 'g', 3)
            : QString::number(khz, 'g', 3);
        painter.drawText(QRectF(x - 34, plot.bottom() + 3, 68, 18),
                         Qt::AlignHCenter | Qt::AlignTop, tick);
    }
    QPainterPath curve;
    for (int index = 0; index < m_spectrumDbfs.size(); ++index) {
        const double x =
            plot.left()
            + static_cast<double>(index)
                / static_cast<double>(m_spectrumDbfs.size() - 1)
                * plot.width();
        const double normalized =
            (std::clamp(static_cast<double>(m_spectrumDbfs.at(index)),
                        -120.0,
                        0.0)
             + 120.0) / 120.0;
        const double y = plot.bottom() - normalized * plot.height();
        if (index == 0) {
            curve.moveTo(x, y);
        } else {
            curve.lineTo(x, y);
        }
    }
    painter.setPen(QPen(QColor(45, 210, 190), 1.6));
    painter.drawPath(curve);
}

} // namespace MicArray
