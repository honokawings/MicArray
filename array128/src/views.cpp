#include "views.h"
#include "analysis/directionprojection.h"
#include "analysis/radix2fft.h"

#include <QMouseEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QHelpEvent>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace MicArray::Array128 {

ChannelGrid::ChannelGrid(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(480, 256);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setFocusPolicy(Qt::StrongFocus);
    setAccessibleName(QStringLiteral("128 通道电平矩阵"));
    setToolTip(QStringLiteral("DATA/LR 索引排列，不代表物理坐标。点击或方向键选择通道，Home/End 跳至首末通道。× 为已屏蔽通道，保留电平但不参与质量阻断。停止或超时后，灰色数值仅为历史电平。"));
}
void ChannelGrid::setData(const PipelineSnapshot &snapshot, int selected)
{
    m_quality = snapshot.quality; m_selected = std::clamp(selected, 0, Channels - 1); m_hasData = !snapshot.latestHeader.isEmpty();
    m_calibratedRms = snapshot.calibratedRmsDb; m_calibratedAvailable = snapshot.calibratedLevelsAvailable;
    m_disabled = snapshot.disabledProcessingChannels;
    m_fresh = snapshot.listening && snapshot.lastPacketAgeMs >= 0 && snapshot.lastPacketAgeMs < 1500;
    setAccessibleDescription(QStringLiteral("当前通道 %1，%2").arg(m_selected).arg(!m_hasData ? QStringLiteral("等待数据") : m_fresh ? QStringLiteral("实时电平") : QStringLiteral("历史电平")));
    update();
}
void ChannelGrid::setGeometry(const Geometry &geometry) { if (m_geometry == geometry) return; m_geometry = geometry; m_positionSize = {}; m_zoom = 1; m_pan = {}; update(); }
void ChannelGrid::setLayoutMode(int mode) { m_layoutMode = std::clamp(mode, 0, 3); m_positionSize = {}; m_zoom = 1; m_pan = {}; update(); }
void ChannelGrid::setCalibratedLevels(bool calibrated) { m_calibrated = calibrated; update(); }
QPointF ChannelGrid::channelPosition(int channel) const
{
    if (channel < 0 || channel >= Channels) return {-1000, -1000};
    if (!m_layoutMode) return {((channel % 16) + .5) * width() / 16, ((channel / 16) + .5) * (height() - 24) / 8};
    if (!m_geometry.valid()) return {-1000, -1000};
    if (m_positionSize == size()) return m_positions[channel];
    auto projected = [this](const MicrophonePosition &p) { return m_layoutMode == 1 ? QPointF(p.xMeters, p.yMeters)
        : m_layoutMode == 2 ? QPointF(p.xMeters, p.zMeters) : QPointF(p.yMeters, p.zMeters); };
    double lowX = 1e9, highX = -1e9, lowY = 1e9, highY = -1e9;
    for (const auto &p : m_geometry.microphones) {
        const auto v = projected(p); lowX = std::min(lowX, v.x()); highX = std::max(highX, v.x()); lowY = std::min(lowY, v.y()); highY = std::max(highY, v.y());
    }
    m_spanMeters = {highX - lowX, highY - lowY};
    const double scale = m_zoom * std::min(std::max(1, width() - 70) / std::max(highX - lowX, 1e-9), std::max(1, height() - 108) / std::max(highY - lowY, 1e-9));
    for (int ch = 0; ch < Channels; ++ch) {
        const auto p = projected(m_geometry.microphones[ch]);
        m_positions[ch] = QPointF(width() / 2.0 + (p.x() - (lowX + highX) / 2) * scale, height() / 2.0 - 10 - (p.y() - (lowY + highY) / 2) * scale) + m_pan;
    }
    m_positionSize = size(); return m_positions[channel];
}
double ChannelGrid::pointRadius() const
{
    double nearest = 36;
    if (m_geometry.valid()) for (int ch = 0; ch < Channels; ++ch) for (int other = 0; other < ch; ++other) {
        const double distance = QLineF(channelPosition(ch), channelPosition(other)).length();
        if (distance > .1) nearest = std::min(nearest, distance);
    }
    return std::clamp(nearest * .43, 3.0, 16.0);
}
int ChannelGrid::channelAt(const QPointF &point) const
{
    if (!m_layoutMode) {
        const int col = int(point.x() * 16 / width()), row = int(point.y() * 8 / std::max(1, height() - 24));
        return point.x() >= 0 && point.y() >= 0 && col >= 0 && col < 16 && row >= 0 && row < 8 ? row * 16 + col : -1;
    }
    if (!m_geometry.valid()) return -1;
    double nearest = std::max(9.0, pointRadius() + 4); int selected = -1;
    for (int ch = 0; ch < Channels; ++ch) {
        const double distance = QLineF(point, channelPosition(ch)).length();
        if (distance < nearest) { nearest = distance; selected = ch; }
    }
    return selected;
}
QString ChannelGrid::channelDescription(int ch) const
{
    QString text = QStringLiteral("CH%1%2 · 原始 RMS %3 dBFS · 校准后 %4\nDATA%5 / %6%7")
        .arg(ch).arg(m_disabled[ch] ? QStringLiteral("（已屏蔽）") : QString()).arg(m_hasData ? QString::number(m_quality[ch].rmsDb, 'f', 1) : QStringLiteral("—"))
        .arg(m_calibratedAvailable ? QString::number(m_calibratedRms[ch], 'f', 1) + " dBFS" : QStringLiteral("未知"))
        .arg(ch / 2).arg(ch % 2 ? "VDD" : "GND", m_fresh ? QString() : QStringLiteral(" · 历史/未知"));
    if (m_geometry.valid()) {
        const auto &p = m_geometry.microphones[ch]; text += QStringLiteral("\nX %1 / Y %2 / Z %3 mm").arg(p.xMeters * 1000, 0, 'f', 2).arg(p.yMeters * 1000, 0, 'f', 2).arg(p.zMeters * 1000, 0, 'f', 2);
    }
    return text;
}
bool ChannelGrid::event(QEvent *event)
{
    if (event->type() == QEvent::ToolTip) {
        auto *help = static_cast<QHelpEvent *>(event); const int ch = channelAt(help->pos());
        if (ch >= 0) QToolTip::showText(help->globalPos(), channelDescription(ch), this); else QToolTip::hideText();
        return true;
    }
    return QWidget::event(event);
}
void ChannelGrid::wheelEvent(QWheelEvent *event)
{
    if (!m_layoutMode || !m_geometry.valid()) { event->ignore(); return; }
    const double next = std::clamp(m_zoom * std::pow(1.25, event->angleDelta().y() / 120.0), 1.0, 6.0);
    const double ratio = next / m_zoom; const QPointF center(width() / 2.0, height() / 2.0 - 10);
    m_pan = (event->position() - center) * (1 - ratio) + m_pan * ratio; m_zoom = next;
    m_positionSize = {}; update(); event->accept();
}
void ChannelGrid::mouseMoveEvent(QMouseEvent *event)
{
    if (m_panning) { m_pan += event->position() - m_panStart; m_panStart = event->position(); m_positionSize = {}; update(); }
    else QWidget::mouseMoveEvent(event);
}
void ChannelGrid::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::MiddleButton) m_panning = false;
    else QWidget::mouseReleaseEvent(event);
}
void ChannelGrid::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (m_layoutMode && event->button() == Qt::LeftButton) { m_zoom = 1; m_pan = {}; m_positionSize = {}; update(); }
    else QWidget::mouseDoubleClickEvent(event);
}
void ChannelGrid::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), QColor("#101c29"));
    if (m_layoutMode && !m_geometry.valid()) {
        p.setPen(QColor("#a5bacb")); p.drawText(rect(), Qt::AlignCenter, QStringLiteral("未导入真实阵元坐标\n请到“系统配置 → 阵列几何”导入，不使用虚构螺旋布局。")); return;
    }
    const double cw = width() / 16.0, rh = (height() - 24) / 8.0;
    const double radius = m_layoutMode ? pointRadius() : 0;
    if (m_layoutMode) {
        p.setPen(QColor("#426275"));
        p.drawLine(16, height() - 37, width() - 16, height() - 37); p.drawLine(16, height() - 37, 16, 15);
        const QStringList axes {"", "X / Y", "X / Z", "Y / Z"};
        p.drawText(24, 17, QStringLiteral("%1 · %2×%3 mm · %4× · 滚轮缩放 / 双击复位").arg(axes[m_layoutMode])
            .arg(m_spanMeters.width() * 1000, 0, 'f', 0).arg(m_spanMeters.height() * 1000, 0, 'f', 0).arg(m_zoom, 0, 'f', 1));
        QFont font = p.font(); font.setPixelSize(int(std::clamp(radius * 1.0, 8.0, 12.0))); p.setFont(font);
    }
    if (m_layoutMode) { p.save(); p.setClipRect(rect().adjusted(23, 25, -12, -38)); }
    for (int ch = 0; ch < Channels; ++ch) {
        const auto &q = m_quality[ch];
        const bool hasLevel = m_hasData && (!m_calibrated || m_calibratedAvailable);
        const double db = m_calibrated ? m_calibratedRms[ch] : q.rmsDb;
        const double value = std::clamp((db + 90) / 90, 0.0, 1.0);
        QRectF box((ch % 16) * cw + 2, (ch / 16) * rh + 2, cw - 4, rh - 4);
        if (m_layoutMode) { const auto center = channelPosition(ch); box = QRectF(center.x() - radius, center.y() - radius, radius * 2, radius * 2); }
        QColor color = QColor::fromHsvF((1 - value) * 0.60, 0.60, 0.23 + value * 0.55);
        if (!hasLevel || !m_fresh) color = QColor("#283744");
        if (m_fresh && q.clipped) color = QColor("#a44238");
        if (m_disabled[ch]) color = QColor("#283744");
        p.setBrush(color);
        p.setPen(QPen(ch == m_selected ? QColor("#ffe18d") : QColor("#304456"), ch == m_selected ? 2.5 : 0.7));
        if (m_layoutMode) p.drawEllipse(box); else p.drawRoundedRect(box, 4, 4);
        p.setPen(Qt::white);
        if (!m_layoutMode || radius >= 7) p.drawText(box, Qt::AlignCenter, m_layoutMode ? QString::number(ch)
            : QStringLiteral("%1%2\n%3").arg(ch).arg(m_disabled[ch] ? QStringLiteral(" ×") : QString()).arg(hasLevel ? QString::number(db, 'f', 0) : QStringLiteral("—")));
        if (m_layoutMode && m_disabled[ch]) p.drawText(box, Qt::AlignCenter, QStringLiteral("×"));
    }
    if (m_layoutMode) p.restore();
    p.setFont(font()); p.setPen(QColor("#b0c4d4"));
    p.drawText(QRect(4, height() - 22, width() - 8, 22), Qt::AlignVCenter, QStringLiteral("%1 · CH%2 · %3 dBFS · 色阶 −90…0 · × 屏蔽%4")
        .arg(m_calibrated ? QStringLiteral("校准后") : QStringLiteral("原始")).arg(m_selected)
        .arg(m_hasData && (!m_calibrated || m_calibratedAvailable) ? QString::number(m_calibrated ? m_calibratedRms[m_selected] : m_quality[m_selected].rmsDb, 'f', 1) : QStringLiteral("—"))
        .arg(m_fresh ? QString() : QStringLiteral(" · 历史/未知")));
    if (hasFocus()) { p.setBrush(Qt::NoBrush); p.setPen(QPen(QColor("#46bea5"), 2)); p.drawRect(rect().adjusted(1, 1, -1, -1)); }
}
void ChannelGrid::mousePressEvent(QMouseEvent *event)
{
    if (m_layoutMode && event->button() == Qt::MiddleButton) { m_panning = true; m_panStart = event->position(); return; }
    if (event->button() != Qt::LeftButton) return;
    const int channel = channelAt(event->position());
    if (channel >= 0) { setFocus(); m_selected = channel; emit channelSelected(m_selected); update(); }
}

void ChannelGrid::keyPressEvent(QKeyEvent *event)
{
    int channel = m_selected;
    if (m_layoutMode && m_geometry.valid() && (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right || event->key() == Qt::Key_Up || event->key() == Qt::Key_Down)) {
        const QPointF direction = event->key() == Qt::Key_Left ? QPointF(-1, 0) : event->key() == Qt::Key_Right ? QPointF(1, 0)
            : event->key() == Qt::Key_Up ? QPointF(0, -1) : QPointF(0, 1);
        double best = 1e30;
        for (int ch = 0; ch < Channels; ++ch) {
            const auto delta = channelPosition(ch) - channelPosition(m_selected);
            const double forward = QPointF::dotProduct(delta, direction), side = delta.x() * direction.y() - delta.y() * direction.x();
            const double score = forward * forward + side * side * 4;
            if (forward > .1 && score < best) { channel = ch; best = score; }
        }
        m_selected = channel; emit channelSelected(channel); update(); return;
    }
    switch (event->key()) {
    case Qt::Key_Left: --channel; break;
    case Qt::Key_Right: ++channel; break;
    case Qt::Key_Up: channel -= 16; break;
    case Qt::Key_Down: channel += 16; break;
    case Qt::Key_Home: channel = 0; break;
    case Qt::Key_End: channel = Channels - 1; break;
    default: QWidget::keyPressEvent(event); return;
    }
    m_selected = std::clamp(channel, 0, Channels - 1); emit channelSelected(m_selected); update();
}

WaveView::WaveView(QWidget *parent) : QWidget(parent) { setMinimumHeight(80); }
void WaveView::setSamples(const QVector<float> &samples, bool current) { m_samples = samples; m_current = current; update(); }
void WaveView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), QColor("#101c29"));
    p.setPen(QColor("#283b4d"));
    for (int i = 1; i < 8; ++i) p.drawLine(i * width() / 8, 0, i * width() / 8, height());
    p.drawLine(0, height() / 2, width(), height() / 2);
    if (m_samples.size() < 2) { p.setPen(Qt::gray); p.drawText(rect(), Qt::AlignCenter, QStringLiteral("等待音频")); return; }
    QVector<float> values = m_samples;
    if (m_spectrum) {
        constexpr int n = 2048;
        QVector<std::complex<double>> spectrum(n);
        for (int i = 0; i < std::min(n, int(values.size())); ++i)
            spectrum[i] = values[i] * (0.5 - 0.5 * std::cos(6.283185307179586 * i / (n - 1)));
        Radix2Fft::transform(&spectrum, false);
        values.resize(n / 2);
        for (int i = 0; i < n / 2; ++i)
            values[i] = float(20 * std::log10(std::max(std::abs(spectrum[i]) * 4 / n, 1e-6)));
    }
    double scale = 0.01;
    for (float v : values) scale = std::max(scale, std::abs(double(v)));
    QPainterPath path;
    for (int i = 0; i < values.size(); ++i) {
        const double x = double(i) / (values.size() - 1) * width();
        const double y = m_spectrum ? height() * (1 - std::clamp((values[i] + 120) / 120.0, 0.0, 1.0))
                                    : height() * (0.5 - values[i] / scale * 0.44);
        if (!i) path.moveTo(x, y); else path.lineTo(x, y);
    }
    p.setPen(QPen(QColor("#5de0c1"), 1.2)); p.drawPath(path);
    p.setPen(QColor("#8da9be"));
    const QString title = m_spectrum ? QStringLiteral("幅度谱 0–24 kHz / dBFS") : QStringLiteral("通道波形 · 自动缩放（不改变信号）");
    p.drawText(8, 16, title + (m_current ? QString() : QStringLiteral(" · 历史快照")));
}

FieldView::FieldView(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(400, 260); setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setFocusPolicy(Qt::StrongFocus);
}
void FieldView::setImage(const QImage &image) { m_image = image; update(); }
void FieldView::setImageRegistration(bool registered, const QString &status)
{
    if (m_imageRegistered == registered && m_registrationStatus == status) return;
    m_imageRegistered = registered; m_registrationStatus = status;
    if (!registered) m_dragging = false;
    setAccessibleDescription(status); update();
}
void FieldView::setFusionDetections(const QVector<FusionDetection> &detections) { m_fusion = detections; update(); }
void FieldView::setCameraView(const CameraViewSettings &camera) { m_camera = camera; update(); }
void FieldView::setTargets(const std::array<ScanDirection, 3> &targets, bool show, int active)
{
    m_targets = targets; m_showTargets = show; m_active = std::clamp(active, 0, 2); update();
}
void FieldView::setCalibrationPoints(const QVector<VideoCalibrationSample> &points) { m_calibration = points; update(); }
void FieldView::setResponse(const LocalizationResult &result, double focus)
{
    m_result = result;
    if (result.heat.size() != result.columns * result.rows || result.heat.isEmpty()) { m_heat = {}; update(); return; }
    m_heat = QImage(result.columns, result.rows, QImage::Format_ARGB32_Premultiplied);
    const bool trusted = result.trusted || std::any_of(result.sources.cbegin(), result.sources.cend(), [](const auto &source) { return source.trusted; });
    for (int y = 0; y < result.rows; ++y) for (int x = 0; x < result.columns; ++x) {
        const double value = std::pow(std::clamp(double(result.heat[y * result.columns + x]), 0.0, 1.0), focus);
        const double mapped = trusted ? value : value * 0.38;
        QColor color = QColor::fromHsvF((1 - mapped) * 0.67, 0.90, 1.0, 0.05 + value * (trusted ? 0.50 : 0.23));
        m_heat.setPixelColor(x, y, color);
    }
    update();
}
QRectF FieldView::imageRect() const
{
    QSizeF size = imageSize(); size.scale(this->size(), Qt::KeepAspectRatio);
    return QRectF((width() - size.width()) / 2, (height() - size.height()) / 2, size.width(), size.height());
}
void FieldView::paintEvent(QPaintEvent *)
{
    QPainter p(this); p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    p.fillRect(rect(), QColor("#0b1520"));
    const QRectF box = imageRect();
    if (!m_image.isNull()) p.drawImage(box, m_image);
    else {
        p.setPen(QColor("#243d50"));
        for (int i = 0; i <= 8; ++i) {
            p.drawLine(QPointF(box.left() + box.width() * i / 8, box.top()), QPointF(box.left() + box.width() * i / 8, box.bottom()));
            p.drawLine(QPointF(box.left(), box.top() + box.height() * i / 8), QPointF(box.right(), box.top() + box.height() * i / 8));
        }
        p.setPen(QColor("#9eb8cc")); p.drawText(box.adjusted(8, 8, -8, -8), Qt::AlignTop | Qt::AlignLeft, QStringLiteral("无视频 · 方向网格\n可显式接收 MVID / 本机视频或导入图像"));
    }
    const bool overlayAllowed = m_image.isNull() || m_imageRegistered;
    if (overlayAllowed && !m_heat.isNull()) p.drawImage(box, m_heat);
    auto point = [&](const ScanDirection &d) {
        SoundSourceDirection s; s.azimuthDegrees = d.azimuthDegrees; s.elevationDegrees = d.elevationDegrees;
        const auto projection = projectDirection(s, m_camera);
        if (!projection.inView) return QPointF(-1000, -1000);
        return QPointF(box.x() + projection.normalizedPoint.x() * box.width(), box.y() + projection.normalizedPoint.y() * box.height());
    };
    auto drawSource = [&](const ScanDirection &direction, const QString &name) {
        const QPointF center = point(direction);
        p.setPen(QPen(QColor("#ffe69b"), 2)); p.drawEllipse(center, 13, 13);
        p.drawLine(center + QPointF(-22, 0), center + QPointF(22, 0));
        p.drawLine(center + QPointF(0, -22), center + QPointF(0, 22));
        p.drawText(center + QPointF(16, -16), name);
    };
    if (overlayAllowed && m_result.sources.isEmpty() && m_result.trusted) drawSource(m_result.direction, "S1");
    for (int i = 0; overlayAllowed && i < m_result.sources.size(); ++i)
        if (m_result.sources[i].trusted) drawSource(m_result.sources[i].direction, QStringLiteral("S%1").arg(i + 1));
    p.save(); p.setClipRect(box); p.setBrush(Qt::NoBrush);
    for (int i = 0; overlayAllowed && i < m_fusion.size(); ++i) {
        const auto &detection = m_fusion[i];
        const QRectF bounds(box.x() + detection.box.x() * box.width(), box.y() + detection.box.y() * box.height(),
            detection.box.width() * box.width(), detection.box.height() * box.height());
        const QPointF source(box.x() + detection.sourcePoint.x() * box.width(), box.y() + detection.sourcePoint.y() * box.height());
        p.setPen(QPen(QColor("#6ef6fb"), 2, Qt::DashLine)); p.drawRect(bounds);
        p.setPen(QPen(QColor("#6ef6fb"), 2)); p.drawEllipse(source, 5, 5);
        p.drawText(source + QPointF(8, 18), QStringLiteral("Y%1 · 仿真模型").arg(i + 1));
    }
    p.restore();
    if (overlayAllowed && m_showTargets) {
        const QColor colors[] {QColor("#75efb8"), QColor("#ffb660"), QColor("#dba3ff")};
        const QStringList names {"A", "B1", "B2"};
        for (int i = 0; i < 3; ++i) {
            const QPointF center = point(m_targets[i]);
            p.setPen(QPen(colors[i], i == m_active ? 3 : 2)); p.setBrush(QColor(0, 0, 0, 130));
            p.drawEllipse(center, 17, 17); p.drawText(QRectF(center.x() - 16, center.y() - 12, 32, 24), Qt::AlignCenter, names[i]);
        }
    }
    p.setPen(QPen(QColor("#f8ce75"), 2));
    for (int i = 0; i < m_calibration.size(); ++i) {
        const auto n = m_calibration[i].normalizedVideoPoint;
        QPointF center(box.left() + box.width() * n.x(), box.top() + box.height() * n.y());
        p.drawEllipse(center, 6, 6); p.drawText(center + QPointF(8, -8), QString::number(i + 1));
    }
    if (!m_image.isNull()) {
        const QRectF banner(box.left(), box.top(), box.width(), 48);
        p.fillRect(banner, QColor(25, 26, 30, 225)); p.setPen(QColor("#ffe29b"));
        p.drawText(banner.adjusted(8, 3, -8, -3), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, m_registrationStatus);
    }
    if (hasFocus()) { p.setBrush(Qt::NoBrush); p.setPen(QPen(QColor("#46bea5"), 2)); p.drawRect(rect().adjusted(1, 1, -1, -1)); }
}
void FieldView::moveTarget(const QPointF &position, bool final)
{
    if (!m_image.isNull() && !m_imageRegistered) return;
    const auto box = imageRect();
    const QPointF normalized(std::clamp((position.x() - box.x()) / box.width(), 0.0, 1.0),
        std::clamp((position.y() - box.y()) / box.height(), 0.0, 1.0));
    const auto direction = unprojectVideoPoint(normalized, m_camera);
    m_targets[m_active] = direction;
    emit targetMoved(m_active, direction.azimuthDegrees, direction.elevationDegrees, final); update();
}
void FieldView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !imageRect().contains(event->position())) return;
    setFocus();
    if (m_showTargets && !m_image.isNull() && !m_imageRegistered) return;
    if (m_showTargets) {
        // A click on an existing marker selects that marker, not the previously
        // selected target. Empty-space clicks still reposition the active one.
        const auto box = imageRect(); double nearest = 23; const int previouslyActive = m_active;
        for (int offset = 0; offset < 3; ++offset) {
            const int target = (previouslyActive + offset) % 3;
            SoundSourceDirection direction; direction.azimuthDegrees = m_targets[target].azimuthDegrees; direction.elevationDegrees = m_targets[target].elevationDegrees;
            const auto projection = projectDirection(direction, m_camera);
            if (!projection.inView) continue;
            const QPointF center(box.x() + box.width() * projection.normalizedPoint.x(), box.y() + box.height() * projection.normalizedPoint.y());
            const double distance = QLineF(center, event->position()).length();
            if (distance < nearest) { nearest = distance; m_active = target; }
        }
        m_dragging = true; moveTarget(event->position(), false);
    }
    else {
        const auto box = imageRect();
        emit pointClicked(QPointF((event->position().x() - box.x()) / box.width(), (event->position().y() - box.y()) / box.height()));
    }
}
void FieldView::mouseMoveEvent(QMouseEvent *event) { if (m_dragging) moveTarget(event->position(), false); }
void FieldView::mouseReleaseEvent(QMouseEvent *event)
{
    if (m_dragging && event->button() == Qt::LeftButton) { m_dragging = false; moveTarget(event->position(), true); }
}

void FieldView::keyPressEvent(QKeyEvent *event)
{
    if (!m_showTargets || (!m_image.isNull() && !m_imageRegistered)) { QWidget::keyPressEvent(event); return; }
    auto direction = m_targets[m_active];
    const double step = event->modifiers().testFlag(Qt::ShiftModifier) ? 1.0 : .1;
    switch (event->key()) {
    case Qt::Key_Left: direction.azimuthDegrees -= step; break;
    case Qt::Key_Right: direction.azimuthDegrees += step; break;
    case Qt::Key_Up: direction.elevationDegrees += step; break;
    case Qt::Key_Down: direction.elevationDegrees -= step; break;
    default: QWidget::keyPressEvent(event); return;
    }
    direction.azimuthDegrees = std::clamp(direction.azimuthDegrees, -89.0, 89.0);
    direction.elevationDegrees = std::clamp(direction.elevationDegrees, -89.0, 89.0);
    m_targets[m_active] = direction;
    emit targetMoved(m_active, direction.azimuthDegrees, direction.elevationDegrees, true); update();
}

} // namespace MicArray::Array128
