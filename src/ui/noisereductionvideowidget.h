#pragma once

#include "media/noisereductiontypes.h"
#include "ui/livelocalizationview.h"

#include <QPainterPath>

#include <array>
#include <optional>

class QColor;
class QPainter;

namespace MicArray {

struct ProjectionResult;

enum class NoiseDirectionProjectionMode {
    AngularWideAngle,
    CalibratedPinhole,
};

class NoiseReductionVideoWidget : public LiveLocalizationView
{
    Q_OBJECT

public:
    explicit NoiseReductionVideoWidget(QWidget *parent = nullptr);

    void setCameraView(const CameraViewSettings &camera) override;
    void setControlMapping(const DirectionControlMapping &mapping);
    void setDirectionTargets(const ContinuousDirectionTarget &enhancedA,
                             const ContinuousDirectionTarget &suppressionB1,
                             const ContinuousDirectionTarget &suppressionB2);
    void setCurrentSelection(NoiseDirectionSelection selection);
    void setBeamOutlineScalePercent(int percent);
    void setMarkersVisible(bool visible);
    void setB2MarkerVisible(bool visible);
    bool markersVisible() const { return m_markersVisible; }
    void setProjectionMode(NoiseDirectionProjectionMode mode);
    NoiseDirectionProjectionMode projectionMode() const
    {
        return m_projectionMode;
    }
    ScanDirection unprojectVideoPointForCurrentMode(
        const QPointF &normalizedPoint) const;

signals:
    void videoPointClicked(const QPointF &normalizedPoint);
    void directionDragStarted(NoiseDirectionSelection selection);
    void directionDragged(NoiseDirectionSelection selection,
                          const QPointF &normalizedPoint);
    void directionDragCanceled();
    void directionDragFinished(NoiseDirectionSelection selection,
                               const QPointF &normalizedPoint);

protected:
    void focusOutEvent(QFocusEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    void cancelDirectionDrag();
    void updateMarkerHint();
    ProjectionResult project(const SoundSourceDirection &direction) const;
    QPainterPath beamOutline(const ContinuousDirectionTarget &target) const;
    std::optional<QPointF> targetPoint(
        const ContinuousDirectionTarget &target) const;
    std::optional<QPointF> selectedTargetPoint() const;
    std::optional<QPointF> dragPoint(const QPointF &position);
    std::optional<NoiseDirectionSelection> hitTarget(
        const QPointF &point) const;
    std::optional<QPointF> clampedNormalizedPoint(
        const QPointF &point) const;
    void drawTarget(QPainter &painter,
                    const QString &name,
                    const QColor &color,
                    const ContinuousDirectionTarget &target,
                    NoiseDirectionSelection selection);

    CameraViewSettings m_camera;
    DirectionControlMapping m_mapping;
    ContinuousDirectionTarget m_enhancedA;
    ContinuousDirectionTarget m_suppressionB1;
    ContinuousDirectionTarget m_suppressionB2;
    std::array<QPainterPath, 3> m_beamOutlines;
    int m_beamOutlineScalePercent = BeamOutlineDefaultPercent;
    bool m_beamOutlinesDirty = true;
    NoiseDirectionSelection m_selection =
        NoiseDirectionSelection::EnhancedA;
    std::optional<NoiseDirectionSelection> m_dragSelection;
    QPointF m_pressPosition;
    QPointF m_grabOffset;
    bool m_dragMoved = false;
    NoiseDirectionProjectionMode m_projectionMode =
        NoiseDirectionProjectionMode::AngularWideAngle;
    bool m_markersVisible = true;
    bool m_b2MarkerVisible = true;
};

} // namespace MicArray
