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
    painter.fillRect(rect(), QColor(12, 18, 26));
    const QRectF plot = rect().adjusted(49, 10, -38, -24);
    const QColor labelColor(174, 193, 211);
    const QPen grid(QColor(53, 72, 91), 1);
    painter.setPen(grid);
    painter.drawRect(plot);
    for (int division = 0; division <= 2; ++division) {
        const double y = plot.top() + plot.height() * division / 2.0;
        painter.setPen(labelColor);
        painter.drawText(QRectF(1, y - 9, 42, 18), Qt::AlignRight | Qt::AlignVCenter,
                         division == 0 ? QStringLiteral("dBFS")
                                       : QString::number(-division * 60));
        if (division == 1) {
            painter.setPen(grid);
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        }
    }
    for (int division = 0; division <= 4; ++division) {
        const double x = plot.left() + plot.width() * division / 4.0;
        if (division > 0 && division < 4) {
            painter.setPen(grid);
            painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        }
        painter.setPen(labelColor);
        const double khz = m_sampleRate * division / 8000.0;
        const QString tick = division == 4
            ? QStringLiteral("%1 kHz").arg(khz, 0, 'g', 3)
            : QString::number(khz, 'g', 3);
        painter.drawText(QRectF(x - 34, plot.bottom() + 3, 68, 18),
                         Qt::AlignHCenter | Qt::AlignTop, tick);
    }
    if (m_spectrumDbfs.size() < 2) {
        painter.setPen(QColor(125, 140, 155));
        painter.drawText(plot, Qt::AlignCenter, QStringLiteral("等待音频数据"));
        return;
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
