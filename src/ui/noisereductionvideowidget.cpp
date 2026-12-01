#include "ui/noisereductionvideowidget.h"

#include "analysis/directionprojection.h"

#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <array>
#include <limits>

namespace MicArray {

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
    m_camera = camera;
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
    m_enhancedA = enhancedA;
    m_suppressionB1 = suppressionB1;
    m_suppressionB2 = suppressionB2;
    update();
}

void NoiseReductionVideoWidget::setCurrentSelection(
    NoiseDirectionSelection selection)
{
    m_selection = selection;
    update();
}

void NoiseReductionVideoWidget::setMarkersVisible(bool visible)
{
    m_markersVisible = visible;
    setPreviewInteractionHint(visible
        ? QStringLiteral("拖动标记或点击视频设置方向。方向键微调，Shift 加速，Home 将当前标记移回画面中心。")
        : QString());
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
    m_projectionMode = mode;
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
    drawTarget(painter, QStringLiteral("A"), QColor(70, 225, 125),
               m_enhancedA, NoiseDirectionSelection::EnhancedA);
    drawTarget(painter, QStringLiteral("B1"), QColor(255, 165, 55),
               m_suppressionB1, NoiseDirectionSelection::SuppressionB1);
    drawTarget(painter, QStringLiteral("B2"), QColor(225, 75, 205),
               m_suppressionB2, NoiseDirectionSelection::SuppressionB2);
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
    const ProjectionResult projected =
        m_projectionMode
                == NoiseDirectionProjectionMode::CalibratedPinhole
            ? projectDirection(direction, m_camera)
            : projectDirectionAngular(direction, m_camera);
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
    const QRectF bounds = QRectF(rect()).adjusted(2, 2, -2, -2);
    const QSizeF labelSize = painter.fontMetrics().size(Qt::TextSingleLine, name) + QSize(12, 4);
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
