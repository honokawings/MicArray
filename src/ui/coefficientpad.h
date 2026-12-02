#pragma once

#include <QPointF>
#include <QWidget>

namespace MicArray {

class CoefficientPad : public QWidget
{
    Q_OBJECT

public:
    explicit CoefficientPad(QWidget *parent = nullptr);
    void setCoefficients(double b1, double b2);
    QPointF coefficients() const { return m_values; }
    QRectF plotRect() const;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
    int heightForWidth(int width) const override;

signals:
    void coefficientsChanged(double b1, double b2);
    void editingFinished();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    QRectF travelRect() const;
    void moveTo(const QPointF &point);
    void changeValues(double b1, double b2);
    QPointF m_values;
    bool m_dragging = false;
};

} // namespace MicArray
