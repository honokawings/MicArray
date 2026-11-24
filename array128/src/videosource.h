#pragma once

#include "cameraprofile.h"

#include <QJsonObject>

namespace MicArray::Array128 {

// An adapter contract. M128 UDP carries audio only. The independent MVID v1
// receiver is a development interface, not evidence of deployed FPGA support.
struct VideoSourceContract
{
    QString transport = QStringLiteral("fpga_dvp_bridge");
    QByteArray deviceId;
    QSize frameSize;
    bool bridgeConfigured = false;

    QString captureError() const;
    QString fusionError(const CameraProfile &profile) const;
    QJsonObject json(const CameraProfile &profile) const;
};

} // namespace MicArray::Array128
