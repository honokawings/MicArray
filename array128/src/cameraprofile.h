#pragma once

#include "analysis/localizationtypes.h"

#include <QByteArray>
#include <QSize>

namespace MicArray::Array128 {

struct CameraProfile
{
    CameraViewSettings camera;
    QVector<VideoCalibrationSample> samples;
    QSize referenceSize;
    // A device binding records a four-point pinhole fit, not lens-distortion
    // acceptance or camera/FPGA clock synchronization. Legacy files are unbound.
    QString sourceTransport;
    QByteArray sourceDeviceId;
    // Revalidates the mathematical four-point evidence and the declared
    // pinhole parameters; does not certify physical calibration or timing.
    QString fitValidationError() const;
    QByteArray json() const;
    static bool load(const QByteArray &bytes, CameraProfile *destination, QString *error = nullptr);
};

} // namespace MicArray::Array128
