#include "ui/noisereductionvideowidget.h"

#include "analysis/arraygeometry.h"
#include "analysis/directionprojection.h"

#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace MicArray {
namespace {

// Clip in normalized video coordinates before stroking dashes near the camera horizon.
bool clipToAxis(double start, double delta, double &enter, double &leave)
{
    if (qFuzzyIsNull(delta)) {
        return start >= 0.0 && start <= 1.0;
    }
    const double a = -start / delta;
    const double b = (1.0 - start) / delta;
    enter = std::max(enter, std::min(a, b));
    leave = std::min(leave, std::max(a, b));
    return enter <= leave;
}

void appendVisibleSegment(QPainterPath &path, const QPointF &start, const QPointF &end)
{
    const QPointF delta = end - start;
    double enter = 0.0;
    double leave = 1.0;
    if (!clipToAxis(start.x(), delta.x(), enter, leave)
        || !clipToAxis(start.y(), delta.y(), enter, leave)) {
        return;
    }
    const QPointF first = enter == 0.0 ? start : start + enter * delta;
    if (path.isEmpty() || path.currentPosition() != first) {
        path.moveTo(first);
    }
    path.lineTo(leave == 1.0 ? end : start + leave * delta);
}

void drawBeamOutline(QPainter &painter, const QPainterPath &path, const QColor &color)
{
    // Match dash lengths in pixels for both strokes, including the contrasting rim.
    QPen rim(QColor(14, 21, 30, 200), 3.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    rim.setDashPattern({6.0 / rim.widthF(), 6.0 / rim.widthF()});
    QPen line(color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    line.setDashPattern({6.0 / line.widthF(), 6.0 / line.widthF()});
    painter.setBrush(Qt::NoBrush);
    painter.setPen(rim);
    painter.drawPath(path);
    painter.setPen(line);
    painter.drawPath(path);
}

} // namespace

NoiseReductionVideoWidget::NoiseReductionVideoWidget(QWidget *parent)
    : LiveLocalizationView(parent)
{
    qRegisterMetaType<NoiseDirectionSelection>(
        "MicArray::NoiseDirectionSelection");
    setObjectName(QStringLiteral("noiseReductionVideoView"));
    setAccessibleName(QStringLiteral("视频预览与声源方向"));
    setMarkersVisible(true);
}

void NoiseReductionVideoWidget::setCameraView(
    const CameraViewSettings &camera)
{
    LiveLocalizationView::setCameraView(camera);
    if (m_camera == camera) {
        return;
    }
    m_camera = camera;
    m_beamOutlinesDirty = true;
    update();
}

void NoiseReductionVideoWidget::setControlMapping(
    const DirectionControlMapping &mapping)
{
    m_mapping = mapping;
    update();
}

void NoiseReductionVideoWidget::setDirectionTargets(
    const ContinuousDirectionTarget &enhancedA,
    const ContinuousDirectionTarget &suppressionB1,
    const ContinuousDirectionTarget &suppressionB2)
{
    if (m_enhancedA == enhancedA && m_suppressionB1 == suppressionB1
        && m_suppressionB2 == suppressionB2) {
        return;
    }
    m_enhancedA = enhancedA;
    m_suppressionB1 = suppressionB1;
    m_suppressionB2 = suppressionB2;
    m_beamOutlinesDirty = true;
    update();
}

void NoiseReductionVideoWidget::setCurrentSelection(
    NoiseDirectionSelection selection)
{
    m_selection = selection;
    update();
}

void NoiseReductionVideoWidget::setBeamOutlineScalePercent(int percent)
{
    const int scale = std::clamp(percent, BeamOutlineMinimumPercent, BeamOutlineMaximumPercent);
    if (scale == m_beamOutlineScalePercent) {
        return;
    }
    m_beamOutlineScalePercent = scale;
    m_beamOutlinesDirty = true;
    updateMarkerHint();
    update();
}

void NoiseReductionVideoWidget::updateMarkerHint()
{
    setPreviewInteractionHint(m_markersVisible
        ? tr("虚线显示比例 %1%（100% 对应 2 kHz 半功率范围）。拖动标记或点击视频设置方向，方向键微调，Shift 加速，Home 回到中心。")
              .arg(m_beamOutlineScalePercent)
        : QString());
}

void NoiseReductionVideoWidget::setMarkersVisible(bool visible)
{
    m_markersVisible = visible;
    updateMarkerHint();
    if (!visible && m_dragSelection) {
        m_dragSelection.reset();
        if (m_dragMoved) {
            emit directionDragCanceled();
        }
    }
    update();
}

void NoiseReductionVideoWidget::setProjectionMode(
    NoiseDirectionProjectionMode mode)
{
    if (m_projectionMode == mode) {
        return;
    }
    m_projectionMode = mode;
    m_beamOutlinesDirty = true;
    update();
}

void NoiseReductionVideoWidget::setB2MarkerVisible(bool visible)
{
    if (m_b2MarkerVisible == visible) {
        return;
    }
    m_b2MarkerVisible = visible;
    if (!visible && m_dragSelection == NoiseDirectionSelection::SuppressionB2) {
        m_dragSelection.reset();
        if (m_dragMoved) {
            emit directionDragCanceled();
        }
    }
    if (!visible && m_selection == NoiseDirectionSelection::SuppressionB2) {
        m_selection = NoiseDirectionSelection::EnhancedA;
    }
    m_beamOutlinesDirty = true;
    update();
}

ScanDirection NoiseReductionVideoWidget::
    unprojectVideoPointForCurrentMode(
        const QPointF &normalizedPoint) const
{
    if (m_projectionMode
        == NoiseDirectionProjectionMode::CalibratedPinhole) {
        return unprojectVideoPoint(normalizedPoint, m_camera);
    }
    return unprojectVideoPointAngular(normalizedPoint, m_camera);
}

void NoiseReductionVideoWidget::keyPressEvent(QKeyEvent *event)
{
    if (calibrationMode() || !m_markersVisible || videoRect().isEmpty()) {
        LiveLocalizationView::keyPressEvent(event);
        return;
    }
    if (event->key() == Qt::Key_Home) {
        emit directionDragFinished(m_selection, {0.5, 0.5});
        return;
    }
    const auto point = selectedTargetPoint();
    if (!point) {
        LiveLocalizationView::keyPressEvent(event);
        return;
    }
    QPointF delta;
    switch (event->key()) {
    case Qt::Key_Left: delta.setX(-1); break;
    case Qt::Key_Right: delta.setX(1); break;
    case Qt::Key_Up: delta.setY(-1); break;
    case Qt::Key_Down: delta.setY(1); break;
    default: LiveLocalizationView::keyPressEvent(event); return;
    }
    const auto next = clampedNormalizedPoint(*point + delta * (event->modifiers().testFlag(Qt::ShiftModifier) ? 12 : 3));
    if (next) {
        emit directionDragFinished(m_selection, *next);
    }
}

void NoiseReductionVideoWidget::mousePressEvent(QMouseEvent *event)
{
    m_dragSelection.reset();
    if (calibrationMode() || !m_markersVisible) {
        LiveLocalizationView::mousePressEvent(event);
        return;
    }
    const auto normalized = normalizedVideoPoint(event->position());
    if (event->button() == Qt::LeftButton && normalized) {
        const auto hit = hitTarget(event->position());
        if (hit.has_value()) {
            m_dragSelection = *hit;
            m_selection = *hit;
            m_pressPosition = event->position();
            m_grabOffset = *selectedTargetPoint() - m_pressPosition;
            m_dragMoved = false;
            emit directionDragStarted(*hit);
            update();
            event->accept();
            return;
        }
        emit videoPointClicked(*normalized);
        event->accept();
        return;
    }
    VideoPreviewWidget::mousePressEvent(event);
}

void NoiseReductionVideoWidget::mouseMoveEvent(QMouseEvent *event)
{
    if (m_dragSelection.has_value()
        && (event->buttons() & Qt::LeftButton)) {
        const auto normalized = dragPoint(event->position());
        if (normalized.has_value()) {
            emit directionDragged(*m_dragSelection, *normalized);
        }
        event->accept();
        return;
    }
    VideoPreviewWidget::mouseMoveEvent(event);
}

void NoiseReductionVideoWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton
        && m_dragSelection.has_value()) {
        const NoiseDirectionSelection selection = *m_dragSelection;
        m_dragSelection.reset();
        const auto normalized = dragPoint(event->position());
        if (normalized.has_value()) {
            emit directionDragFinished(selection, *normalized);
        }
        event->accept();
        return;
    }
    VideoPreviewWidget::mouseReleaseEvent(event);
}

std::optional<QPointF> NoiseReductionVideoWidget::selectedTargetPoint() const
{
    switch (m_selection) {
    case NoiseDirectionSelection::EnhancedA: return targetPoint(m_enhancedA);
    case NoiseDirectionSelection::SuppressionB1: return targetPoint(m_suppressionB1);
    case NoiseDirectionSelection::SuppressionB2: return targetPoint(m_suppressionB2);
    }
    return std::nullopt;
}

std::optional<QPointF> NoiseReductionVideoWidget::dragPoint(const QPointF &position)
{
    if (!m_dragMoved && (position - m_pressPosition).manhattanLength() < QApplication::startDragDistance()) {
        return std::nullopt;
    }
    m_dragMoved = true;
    return clampedNormalizedPoint(position + m_grabOffset);
}

void NoiseReductionVideoWidget::paintEvent(QPaintEvent *event)
{
    LiveLocalizationView::paintEvent(event);
    if (calibrationMode() || !m_markersVisible || !m_mapping.isValid()) {
        return;
    }
    const QRectF target = videoRect();
    if (target.isEmpty()) {
        return;
    }
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setClipRect(target);
    struct Marker {
        QString name;
        QColor color;
        const ContinuousDirectionTarget &direction;
        NoiseDirectionSelection selection;
    };
    const std::array<Marker, 3> markers {{
        {QStringLiteral("A"), QColor(70, 225, 125), m_enhancedA, NoiseDirectionSelection::EnhancedA},
        {QStringLiteral("B1"), QColor(255, 165, 55), m_suppressionB1, NoiseDirectionSelection::SuppressionB1},
        {QStringLiteral("B2"), QColor(225, 75, 205), m_suppressionB2, NoiseDirectionSelection::SuppressionB2}
    }};
    std::array<size_t, 3> order{0, 1, 2};
    const auto end = m_b2MarkerVisible ? order.end() : order.end() - 1;
    const auto selected = std::find_if(order.begin(), end, [&](size_t i) {
        return markers[i].selection == m_selection;
    });
    if (selected != end) {
        std::rotate(selected, selected + 1, end);
    }
    QTransform toVideo;
    toVideo.translate(target.left(), target.top());
    toVideo.scale(target.width(), target.height());
    for (auto it = order.begin(); it != end; ++it) {
        const size_t i = *it;
        if (m_beamOutlinesDirty) {
            m_beamOutlines[i] = beamOutline(markers[i].direction);
        }
        drawBeamOutline(painter, toVideo.map(m_beamOutlines[i]), markers[i].color);
    }
    m_beamOutlinesDirty = false;
    for (auto it = order.begin(); it != end; ++it) {
        const auto &marker = markers[*it];
        drawTarget(painter, marker.name, marker.color, marker.direction, marker.selection);
    }
}

ProjectionResult NoiseReductionVideoWidget::project(const SoundSourceDirection &direction) const
{
    return m_projectionMode == NoiseDirectionProjectionMode::CalibratedPinhole
        ? projectDirection(direction, m_camera) : projectDirectionAngular(direction, m_camera);
}

QPainterPath NoiseReductionVideoWidget::beamOutline(const ContinuousDirectionTarget &target) const
{
    QPainterPath path;
    const auto center = directionFromAngles(target.azimuthDegrees, target.elevationDegrees);
    const double scale = m_beamOutlineScalePercent / 100.0;
    std::optional<QPointF> previous;
    for (const QPointF &offset : referenceBeamHalfPowerOffsets()) {
        const double x = center.x() + scale * offset.x();
        const double y = center.y() + scale * offset.y();
        const double zSquared = 1.0 - x * x - y * y;
        if (zSquared < 0.0) {
            previous.reset();
            continue;
        }
        const double z = std::copysign(std::sqrt(zSquared), center.z());
        const auto projected = project(anglesFromDirection(QVector3D(x, y, z)));
        if (!projected.valid || !projected.inFront) {
            previous.reset();
            continue;
        }
        if (previous) {
            appendVisibleSegment(path, *previous, projected.normalizedPoint);
        }
        previous = projected.normalizedPoint;
    }
    return path;
}

std::optional<QPointF> NoiseReductionVideoWidget::targetPoint(
    const ContinuousDirectionTarget &target) const
{
    const QRectF rectangle = videoRect();
    if (rectangle.isEmpty()) {
        return std::nullopt;
    }
    SoundSourceDirection direction;
    direction.azimuthDegrees = target.azimuthDegrees;
    direction.elevationDegrees = target.elevationDegrees;
    const ProjectionResult projected = project(direction);
    if (!projected.valid || !projected.inFront) {
        return std::nullopt;
    }
    const QPointF normalized =
        projected.inView
            ? projected.normalizedPoint : projected.edgePoint;
    return QPointF(
        rectangle.left() + normalized.x() * rectangle.width(),
        rectangle.top() + normalized.y() * rectangle.height());
}

std::optional<NoiseDirectionSelection>
NoiseReductionVideoWidget::hitTarget(const QPointF &point) const
{
    if (!m_markersVisible || !m_mapping.isValid()) {
        return std::nullopt;
    }
    const std::array<std::pair<NoiseDirectionSelection,
                               const ContinuousDirectionTarget *>, 3>
        targets {{
            {NoiseDirectionSelection::EnhancedA, &m_enhancedA},
            {NoiseDirectionSelection::SuppressionB1, &m_suppressionB1},
            {NoiseDirectionSelection::SuppressionB2, &m_suppressionB2},
        }};
    constexpr double HitRadiusSquared = 16.0 * 16.0;
    double closestDistance = std::numeric_limits<double>::max();
    std::optional<NoiseDirectionSelection> closest;
    for (const auto &[selection, target] : targets) {
        if (selection == NoiseDirectionSelection::SuppressionB2 && !m_b2MarkerVisible) {
            continue;
        }
        const auto marker = targetPoint(*target);
        if (!marker.has_value()) {
            continue;
        }
        const double dx = marker->x() - point.x();
        const double dy = marker->y() - point.y();
        const double distance = dx * dx + dy * dy;
        if (distance > HitRadiusSquared) {
            continue;
        }
        if (distance < closestDistance - 1.0e-6
            || (qAbs(distance - closestDistance) <= 1.0e-6
                && selection == m_selection)) {
            closestDistance = distance;
            closest = selection;
        }
    }
    return closest;
}

std::optional<QPointF>
NoiseReductionVideoWidget::clampedNormalizedPoint(
    const QPointF &point) const
{
    const QRectF rectangle = videoRect();
    if (rectangle.isEmpty()) {
        return std::nullopt;
    }
    const QPointF clamped(
        std::clamp(point.x(), rectangle.left(), rectangle.right()),
        std::clamp(point.y(), rectangle.top(), rectangle.bottom()));
    return normalizedVideoPoint(clamped);
}

void NoiseReductionVideoWidget::drawTarget(
    QPainter &painter,
    const QString &name,
    const QColor &color,
    const ContinuousDirectionTarget &target,
    NoiseDirectionSelection selection)
{
    const auto projectedPoint = targetPoint(target);
    if (!projectedPoint.has_value()) {
        return;
    }
    const QPointF point = *projectedPoint;
    painter.setPen(QPen(Qt::white,
                        selection == m_selection ? 3.0 : 1.5));
    painter.setBrush(QColor(color.red(), color.green(), color.blue(), 210));
    painter.drawEllipse(point, 9, 9);
    painter.setPen(QPen(color, 2));
    painter.drawLine(point + QPointF(-14, 0), point + QPointF(14, 0));
    painter.drawLine(point + QPointF(0, -14), point + QPointF(0, 14));
    const QRectF bounds = videoRect().adjusted(2, 2, -2, -2);
    const QSizeF labelSize = painter.fontMetrics().size(Qt::TextSingleLine, name) + QSize(12, 4);
    if (bounds.width() < labelSize.width() || bounds.height() < labelSize.height()) {
        return;
    }
    QRectF label(QPointF(point.x() + 11, point.y() - labelSize.height() - 7), labelSize);
    if (label.right() > bounds.right()) {
        label.moveRight(point.x() - 11);
    }
    if (label.top() < bounds.top()) {
        label.moveTop(point.y() + 7);
    }
    label.moveLeft(qBound(bounds.left(), label.left(), bounds.right() - label.width()));
    label.moveTop(qBound(bounds.top(), label.top(), bounds.bottom() - label.height()));
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(12, 24, 38, 215));
    painter.drawRoundedRect(label, 4, 4);
    painter.setPen(Qt::white);
    painter.drawText(label, Qt::AlignCenter, name);
}

} // namespace MicArray
