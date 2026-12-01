#include "analysis/arraygeometry.h"

#include <QtMath>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace MicArray {
namespace {

constexpr int ArrayColumns = 8;
constexpr int ArrayRows = 6;
constexpr double ElementSpacingMetres = 0.05;
constexpr double ReferenceFrequencyHz = 2000.0;
constexpr double ReferenceWavelength = BeamSoundSpeedMetresPerSecond / ReferenceFrequencyHz;

// Magnitude of the normalized, equally weighted row response inside its first null.
double linearArrayResponse(int count, double directionCosineOffset)
{
    const double phase = std::numbers::pi * ElementSpacingMetres * directionCosineOffset / ReferenceWavelength;
    return std::abs(phase) < 1.0e-10 ? 1.0 : std::sin(count * phase) / (count * std::sin(phase));
}

} // namespace

QVector<MicrophonePosition> createDefaultArrayGeometry()
{
    QVector<MicrophonePosition> microphones;
    microphones.reserve(ArrayRows * ArrayColumns);
    for (int channel = 0; channel < ArrayRows * ArrayColumns; ++channel) {
        const int row = channel / ArrayColumns;
        const int column = channel % ArrayColumns;
        microphones.append({(column - (ArrayColumns - 1) / 2.0) * ElementSpacingMetres,
                            ((ArrayRows - 1) / 2.0 - row) * ElementSpacingMetres,
                            0.0});
    }
    return microphones;
}

const QVector<QPointF> &referenceBeamHalfPowerOffsets()
{
    static const auto offsets = [] {
        constexpr int bearings = 96;
        QVector<QPointF> contour;
        contour.reserve(bearings + 1);
        for (int index = 0; index < bearings; ++index) {
            const double bearing = 2.0 * std::numbers::pi * index / bearings;
            const QPointF axis(std::cos(bearing), std::sin(bearing));
            // Stop at the first null on either axis, excluding all sidelobes.
            const double projectedCount = std::max(ArrayColumns * std::abs(axis.x()),
                                                   ArrayRows * std::abs(axis.y()));
            double outer = ReferenceWavelength / (ElementSpacingMetres * projectedCount);
            double inner = 0.0;
            for (int step = 0; step < 30; ++step) {
                const double radius = (inner + outer) / 2.0;
                const double amplitude = linearArrayResponse(ArrayColumns, radius * axis.x())
                    * linearArrayResponse(ArrayRows, radius * axis.y());
                if (amplitude * amplitude > 0.5) {
                    inner = radius;
                } else {
                    outer = radius;
                }
            }
            contour.append(axis * ((inner + outer) / 2.0));
        }
        contour.append(contour.first());
        return contour;
    }();
    return offsets;
}

QVector3D directionFromAngles(double azimuthDegrees, double elevationDegrees)
{
    const double azimuth = qDegreesToRadians(azimuthDegrees);
    const double elevation = qDegreesToRadians(elevationDegrees);
    return QVector3D(static_cast<float>(std::sin(azimuth) * std::cos(elevation)),
                     static_cast<float>(std::sin(elevation)),
                     static_cast<float>(std::cos(azimuth) * std::cos(elevation)));
}

SoundSourceDirection anglesFromDirection(const QVector3D &direction)
{
    SoundSourceDirection result;
    const QVector3D normalized = direction.normalized();
    result.azimuthDegrees = qRadiansToDegrees(std::atan2(static_cast<double>(normalized.x()),
                                                         static_cast<double>(normalized.z())));
    result.elevationDegrees = qRadiansToDegrees(
        std::atan2(static_cast<double>(normalized.y()),
                   std::hypot(static_cast<double>(normalized.x()),
                              static_cast<double>(normalized.z()))));
    return result;
}

} // namespace MicArray
