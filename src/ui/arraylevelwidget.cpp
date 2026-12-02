#include "ui/arraylevelwidget.h"

#include "media/audioframedecoder.h"

#include <QHelpEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>

#include <algorithm>
#include <array>
#include <cmath>

namespace MicArray {
namespace {

constexpr int Columns = 8;
constexpr int Rows = 6;
constexpr int Channels = Rows * Columns;
static_assert(Channels == AudioFrameDecoder::ChannelCount);
constexpr float FloorDb = ArrayLevelRange::FloorDbfs;
const std::array<QColor, 6> LevelColors{{
    QColor(68, 60, 155), QColor(56, 116, 242), QColor(37, 201, 239),
    QColor(53, 214, 122), QColor(255, 198, 62), QColor(255, 88, 57)
}};

QColor levelColor(qreal strength)
{
    const qreal position = strength * (LevelColors.size() - 1);
    const size_t index = std::min(static_cast<size_t>(position), LevelColors.size() - 2);
    const auto &low = LevelColors[index];
    const auto &high = LevelColors[index + 1];
    const qreal mix = position - index;
    return QColor::fromRgbF(std::lerp(low.redF(), high.redF(), mix),
                            std::lerp(low.greenF(), high.greenF(), mix),
                            std::lerp(low.blueF(), high.blueF(), mix));
}

void paintGlassDot(QPainter &painter, const QPointF &center, qreal radius, const QColor &tone, qreal strength)
{
    if (strength > 0.0) {
        QColor haloColor = tone;
        haloColor.setAlphaF(0.42 * strength);
        QRadialGradient halo(center, radius * 1.85);
        halo.setColorAt(0.45, haloColor);
        haloColor.setAlpha(0);
        halo.setColorAt(1.0, haloColor);
        painter.setPen(Qt::NoPen);
        painter.setBrush(halo);
        painter.drawEllipse(center, halo.radius(), halo.radius());
    }

    QRadialGradient glass(center, radius * 1.15, center - QPointF(radius * 0.32, radius * 0.42));
    glass.setColorAt(0.0, tone.lighter(136));
    glass.setColorAt(0.48, tone);
    glass.setColorAt(1.0, tone.darker(167));
    painter.setPen(QPen(tone.lighter(132), 0.8));
    painter.setBrush(glass);
    painter.drawEllipse(center, radius, radius);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(235, 250, 255, 66 + qRound(74 * strength)));
    painter.drawEllipse(center - QPointF(radius * 0.29, radius * 0.45),
                        radius * 0.24, radius * 0.12);
}

} // namespace

ArrayLevelWidget::ArrayLevelWidget(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("arrayLevelWidget"));
    setAccessibleName(tr("阵列阵元电平"));
    setAccessibleDescription(tr("原始音频 CH0。方向键选择阵元，回车或空格监听。"));
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

QSize ArrayLevelWidget::sizeHint() const
{
    return {240, 180};
}

QSize ArrayLevelWidget::minimumSizeHint() const
{
    return {108, 78};
}

void ArrayLevelWidget::setLevels(const QVector<float> &levelsDbfs)
{
    if (levelsDbfs.size() != Channels) {
        clearLevels();
        return;
    }
    m_levels = levelsDbfs;
    for (float &value : m_levels) {
        value = std::isfinite(value) ? std::clamp(value, FloorDb, 0.0f) : FloorDb;
    }
    update();
}

void ArrayLevelWidget::clearLevels()
{
    if (!m_levels.isEmpty()) {
        m_levels.clear();
        update();
    }
}

void ArrayLevelWidget::setColorRange(ArrayLevelRange range)
{
    m_colorRange = range;
    update();
}

void ArrayLevelWidget::setSelectedChannel(int channel)
{
    if (channel < 0 || channel >= Channels || channel == m_selectedChannel) {
        return;
    }
    m_selectedChannel = channel;
    setAccessibleDescription(tr("原始音频 CH%1。方向键选择阵元，回车或空格监听。").arg(channel));
    update();
}

bool ArrayLevelWidget::showsReadout() const
{
    return height() >= 110 && width() >= fontMetrics().horizontalAdvance(QStringLiteral("CH47   −120.0 dBFS")) + 20;
}

QRectF ArrayLevelWidget::gridRect() const
{
    const qreal margin = std::clamp(std::min(width(), height()) * 0.053, 4.0, 13.0);
    const qreal footer = showsReadout() ? fontMetrics().height() + 3 : 0;
    const QRectF available = QRectF(rect()).adjusted(margin, margin, -margin, -margin - footer);
    const qreal pitch = std::clamp(std::min(available.width() / Columns, available.height() / Rows), 0.0, 46.0);
    QRectF grid(0, 0, Columns * pitch, Rows * pitch);
    grid.moveCenter(available.center());
    return grid;
}

int ArrayLevelWidget::channelAt(const QPointF &point) const
{
    const QRectF grid = gridRect();
    if (grid.isEmpty() || !grid.contains(point)) {
        return -1;
    }
    const int col = int((point.x() - grid.left()) * Columns / grid.width());
    const int row = int((point.y() - grid.top()) * Rows / grid.height());
    return col < Columns && row < Rows ? row * Columns + col : -1;
}

QString ArrayLevelWidget::levelText(int channel) const
{
    if (m_levels.isEmpty()) {
        return tr("— dBFS");
    }
    const float db = m_levels.at(channel);
    if (db <= FloorDb) {
        return tr("≤ −120 dBFS");
    }
    return tr("%1 dBFS").arg(locale().toString(db, 'f', 1));
}

void ArrayLevelWidget::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const bool dark = palette().color(QPalette::Base).lightness() < 128;
    QLinearGradient field(rect().topLeft(), rect().bottomRight());
    field.setColorAt(0.0, dark ? QColor(20, 36, 48) : QColor(26, 43, 55));
    field.setColorAt(1.0, QColor(12, 18, 26));
    painter.setPen(QPen(QColor(53, 72, 91), 1));
    painter.setBrush(field);
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);

    const QRectF grid = gridRect();
    const qreal pitch = grid.width() / Columns;
    if (pitch <= 0) {
        return;
    }
    const qreal radius = std::min(pitch * 0.218, 9.0);
    for (int channel = 0; channel < Channels; ++channel) {
        const QPointF center(grid.left() + (channel % Columns + 0.5) * pitch,
                             grid.top() + (channel / Columns + 0.5) * pitch);
        if (channel == m_selectedChannel || channel == m_hoverChannel) {
            const bool selected = channel == m_selectedChannel;
            const qreal halfSide = std::min(radius + 4, pitch * 0.43);
            const QRectF frame(center.x() - halfSide, center.y() - halfSide, halfSide * 2, halfSide * 2);
            const QColor ink = selected ? QColor(183, 246, 239) : QColor(149, 174, 187);
            painter.setBrush(QColor(153, 234, 226, selected ? 21 : 10));
            painter.setPen(QPen(ink, selected && hasFocus() ? 2.0 : 1.1));
            painter.drawRoundedRect(frame, 3, 3);
        }
        const float db = m_levels.isEmpty() ? FloorDb : m_levels.at(channel);
        const qreal strength = std::clamp((db - m_colorRange.minimumDbfs)
            / (m_colorRange.maximumDbfs - m_colorRange.minimumDbfs), 0.0f, 1.0f);
        paintGlassDot(painter, center, radius, db > FloorDb ? levelColor(strength) : QColor(42, 61, 75), strength);
    }
    if (showsReadout()) {
        const int margin = 10;
        const QRect footer(margin, height() - fontMetrics().height() - 4, width() - 2 * margin, fontMetrics().height());
        painter.setPen(QColor(177, 201, 212));
        painter.drawText(footer, Qt::AlignLeft | Qt::AlignVCenter, tr("CH%1").arg(m_selectedChannel));
        painter.setPen(QColor(202, 222, 228));
        painter.drawText(footer, Qt::AlignRight | Qt::AlignVCenter, levelText(m_selectedChannel));
        const QRect legend = footer.adjusted(fontMetrics().horizontalAdvance(QStringLiteral("CH47")) + 10, 0,
            -fontMetrics().horizontalAdvance(QStringLiteral("≤ −120.0 dBFS")) - 10, 0);
        const QString low = QString::number(m_colorRange.minimumDbfs);
        const QString high = QString::number(m_colorRange.maximumDbfs);
        const int left = legend.left() + fontMetrics().horizontalAdvance(low) + 4;
        const int right = legend.right() - fontMetrics().horizontalAdvance(high) - 4;
        if (right - left >= 24) {
            painter.setPen(QColor(177, 201, 212));
            painter.drawText(legend, Qt::AlignLeft | Qt::AlignVCenter, low);
            painter.drawText(legend, Qt::AlignRight | Qt::AlignVCenter, high);
            QLinearGradient gradient(left, 0, right, 0);
            for (size_t i = 0; i < LevelColors.size(); ++i) {
                gradient.setColorAt(qreal(i) / (LevelColors.size() - 1), LevelColors[i]);
            }
            painter.setBrush(gradient);
            painter.setPen(Qt::NoPen);
            painter.drawRoundedRect(QRectF(left, footer.center().y() - 2, right - left, 4), 2, 2);
        }
    }
}

bool ArrayLevelWidget::event(QEvent *event)
{
    if (event->type() == QEvent::ToolTip) {
        const auto *help = static_cast<QHelpEvent *>(event);
        const int channel = channelAt(help->pos());
        if (channel >= 0) {
            const QString text = tr("第 %1 行，第 %2 列 · CH%3\n%4 RMS")
                                     .arg(channel / Columns + 1).arg(channel % Columns + 1)
                                     .arg(channel).arg(levelText(channel));
            const QRectF grid = gridRect();
            const qreal pitch = grid.width() / Columns;
            const QRectF cell(grid.left() + (channel % Columns) * pitch,
                              grid.top() + (channel / Columns) * pitch, pitch, pitch);
            QToolTip::showText(help->globalPos(), text, this, cell.toAlignedRect());
        } else {
            QToolTip::hideText();
            event->ignore();
        }
        return true;
    }
    if (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut) {
        update();
    }
    return QWidget::event(event);
}

void ArrayLevelWidget::chooseChannel(int channel)
{
    setSelectedChannel(channel);
    emit channelSelected(channel);
}

void ArrayLevelWidget::mouseMoveEvent(QMouseEvent *event)
{
    const int hover = channelAt(event->position());
    if (hover != m_hoverChannel) {
        m_hoverChannel = hover;
        setCursor(hover >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        update();
    }
}

void ArrayLevelWidget::leaveEvent(QEvent *event)
{
    m_hoverChannel = -1;
    unsetCursor();
    update();
    QWidget::leaveEvent(event);
}

void ArrayLevelWidget::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        m_pressedChannel = channelAt(event->position());
        if (m_pressedChannel >= 0) {
            setFocus(Qt::MouseFocusReason);
            event->accept();
            return;
        }
    }
    QWidget::mousePressEvent(event);
}

void ArrayLevelWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        const int channel = channelAt(event->position());
        if (channel >= 0 && channel == m_pressedChannel) {
            chooseChannel(channel);
            m_pressedChannel = -1;
            event->accept();
            return;
        }
        m_pressedChannel = -1;
    }
    QWidget::mouseReleaseEvent(event);
}

void ArrayLevelWidget::keyPressEvent(QKeyEvent *event)
{
    const int col = m_selectedChannel % Columns;
    const int row = m_selectedChannel / Columns;
    int next = m_selectedChannel;
    switch (event->key()) {
    case Qt::Key_Left: next = row * Columns + std::max(col - 1, 0); break;
    case Qt::Key_Right: next = row * Columns + std::min(col + 1, Columns - 1); break;
    case Qt::Key_Up: next = std::max(row - 1, 0) * Columns + col; break;
    case Qt::Key_Down: next = std::min(row + 1, Rows - 1) * Columns + col; break;
    case Qt::Key_Home: next = 0; break;
    case Qt::Key_End: next = Channels - 1; break;
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
        chooseChannel(next);
        return;
    default:
        QWidget::keyPressEvent(event);
        return;
    }
    if (next != m_selectedChannel) {
        chooseChannel(next);
    }
}

} // namespace MicArray
