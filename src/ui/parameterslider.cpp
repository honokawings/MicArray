#include "ui/parameterslider.h"

#include <QKeyEvent>
#include <QMouseEvent>

namespace MicArray {

void ParameterSlider::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Home && event->modifiers() == Qt::ControlModifier) {
        emit resetRequested();
        event->accept();
        return;
    }
    QSlider::keyPressEvent(event);
}

void ParameterSlider::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        emit resetRequested();
        event->accept();
        return;
    }
    QSlider::mouseDoubleClickEvent(event);
}

} // namespace MicArray
