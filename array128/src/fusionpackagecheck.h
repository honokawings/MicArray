#pragma once

#include <QJsonObject>
#include <QString>

namespace MicArray::Array128
{

// Read-only, hardware-free verification using the same model loader, inference
// and geometry gate as the interactive application. Never changes preferences.
QJsonObject verifyFusionPackage(const QString &directory);

}
