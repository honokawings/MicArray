#include "ui/parameterslider.h"

#include <QMouseEvent>

namespace MicArray {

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
