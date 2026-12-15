#pragma once

#include <QPointF>
#include <QWidget>

namespace MicArray {

class ParameterSlider;

class CoefficientPad : public QWidget
{
    Q_OBJECT

public:
    explicit CoefficientPad(QWidget *parent = nullptr);
    void setCoefficients(double b1, double b2);
    QPointF coefficients() const;
    bool isDragging() const;

signals:
    void coefficientsChanged(double b1, double b2);
    void editingFinished();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    ParameterSlider *m_b1 = nullptr;
    ParameterSlider *m_b2 = nullptr;
};

} // namespace MicArray
