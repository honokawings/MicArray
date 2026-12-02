#pragma once

#include <QSlider>

namespace MicArray {

class ParameterSlider : public QSlider
{
    Q_OBJECT

public:
    using QSlider::QSlider;

signals:
    void resetRequested();

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
};

} // namespace MicArray
