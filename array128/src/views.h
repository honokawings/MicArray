#pragma once

#include "pipeline.h"
#include "fusionmodel.h"

#include <QImage>
#include <QWidget>

namespace MicArray::Array128 {

class ChannelGrid final : public QWidget
{
    Q_OBJECT
public:
    explicit ChannelGrid(QWidget *parent = nullptr);
    void setData(const PipelineSnapshot &snapshot, int selected);
    void setGeometry(const Geometry &geometry);
    void setLayoutMode(int mode); // 0 index, 1 XY, 2 XZ, 3 YZ; true coordinates, no invented spiral.
    void setCalibratedLevels(bool calibrated);
    QPointF channelPosition(int channel) const;
signals:
    void channelSelected(int channel);
protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    bool event(QEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
private:
    int channelAt(const QPointF &point) const;
    double pointRadius() const;
    QString channelDescription(int channel) const;
    std::array<ChannelQuality, Channels> m_quality;
    std::array<double, Channels> m_calibratedRms {};
    Geometry m_geometry;
    mutable std::array<QPointF, Channels> m_positions;
    mutable QSize m_positionSize;
    mutable QSizeF m_spanMeters;
    double m_zoom = 1;
    QPointF m_pan, m_panStart;
    bool m_panning = false;
    int m_layoutMode = 0;
    bool m_calibrated = false, m_calibratedAvailable = false;
    std::array<bool, Channels> m_disabled {};
    int m_selected = 0;
    bool m_hasData = false;
    bool m_fresh = false;
};

class WaveView final : public QWidget
{
public:
    explicit WaveView(QWidget *parent = nullptr);
    void setSamples(const QVector<float> &samples, bool current = true);
    void setSpectrum(bool spectrum) { m_spectrum = spectrum; }
protected:
    void paintEvent(QPaintEvent *) override;
private:
    QVector<float> m_samples;
    bool m_spectrum = false;
    bool m_current = true;
};

class FieldView final : public QWidget
{
    Q_OBJECT
public:
    explicit FieldView(QWidget *parent = nullptr);
    void setImage(const QImage &image);
    void setImageRegistration(bool registered, const QString &status);
    void setResponse(const LocalizationResult &result, double focus);
    void setFusionDetections(const QVector<FusionDetection> &detections);
    void setCameraView(const CameraViewSettings &camera);
    void setTargets(const std::array<ScanDirection, 3> &targets, bool show, int active);
    void setCalibrationPoints(const QVector<VideoCalibrationSample> &points);
    QSize imageSize() const { return m_image.isNull() ? QSize(1280, 720) : m_image.size(); }
signals:
    void pointClicked(const QPointF &normalized);
    void targetMoved(int target, double azimuth, double elevation, bool final);
protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
private:
    QRectF imageRect() const;
    void moveTarget(const QPointF &position, bool final);
    QImage m_image;
    QImage m_heat;
    CameraViewSettings m_camera;
    LocalizationResult m_result;
    QVector<FusionDetection> m_fusion;
    std::array<ScanDirection, 3> m_targets;
    QVector<VideoCalibrationSample> m_calibration;
    bool m_showTargets = false;
    int m_active = 0;
    bool m_dragging = false;
    bool m_imageRegistered = false;
    QString m_registrationStatus = QStringLiteral("未标定；方向叠加已停用");
};

} // namespace MicArray::Array128
