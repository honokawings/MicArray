#pragma once

#include "analysis/localizationtypes.h"

#include <QVector3D>

namespace MicArray {

inline constexpr double BeamSoundSpeedMetresPerSecond = 343.0;

QVector<MicrophonePosition> createDefaultArrayGeometry();
// Closed 2 kHz half-power contour, in x/y direction cosines relative to the steered direction.
const QVector<QPointF> &referenceBeamHalfPowerOffsets();
QVector3D directionFromAngles(double azimuthDegrees, double elevationDegrees);
SoundSourceDirection anglesFromDirection(const QVector3D &direction);

} // namespace MicArray
