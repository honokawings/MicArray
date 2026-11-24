#include "cameraprofile.h"

#include "analysis/cameraviewcalibrator.h"
#include "analysis/directionprojection.h"

#include <QCache>
#include <QDataStream>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cmath>

namespace MicArray::Array128 {

QString CameraProfile::fitValidationError() const
{
    if (samples.size() != 4) return QStringLiteral("缺少完整四点视角拟合证据。");
    // Public profile fields can change after a successful import. Cache by all
    // numerical evidence (not an untrusted "validated" flag), so a changed
    // field invalidates the result while refresh() avoids refitting every tick.
    QByteArray key;
    QDataStream stream(&key, QIODevice::WriteOnly);
    stream << referenceSize << camera.centerAzimuthDegrees << camera.centerElevationDegrees
        << camera.horizontalFovDegrees << camera.verticalFovDegrees << camera.rollDegrees
        << qint64(samples.size());
    for (const auto &point : samples)
        stream << point.direction.azimuthDegrees << point.direction.elevationDegrees
            << point.normalizedVideoPoint << point.confidence << point.angularDeviationDegrees;
    thread_local QCache<QByteArray, QString> cache(32);
    if (const auto *previous = cache.object(key)) return *previous;
    const auto evaluate = [this]() -> QString {
        const auto finiteBetween = [](double value, double low, double high) {
            return std::isfinite(value) && value >= low && value <= high;
        };
        if (!camera.isValid() || !finiteBetween(camera.centerAzimuthDegrees, -89, 89)
            || !finiteBetween(camera.centerElevationDegrees, -89, 89)
            || !finiteBetween(camera.horizontalFovDegrees, 5, 170)
            || !finiteBetween(camera.verticalFovDegrees, 5, 170)
            || !finiteBetween(camera.rollDegrees, -89, 89)
            || referenceSize.width() < 1 || referenceSize.width() > 32768
            || referenceSize.height() < 1 || referenceSize.height() > 32768 || samples.size() != 4)
            return QStringLiteral("四点拟合的视角、参考尺寸或样本数量无效。");
        for (const auto &point : samples) {
            if (!finiteBetween(point.direction.azimuthDegrees, -90, 90)
                || !finiteBetween(point.direction.elevationDegrees, -90, 90)
                || !finiteBetween(point.normalizedVideoPoint.x(), 0, 1)
                || !finiteBetween(point.normalizedVideoPoint.y(), 0, 1)
                || !finiteBetween(point.confidence, 0, 1) || point.confidence <= 0
                || !finiteBetween(point.angularDeviationDegrees, 0, 3))
                return QStringLiteral("四点拟合含非有限、零可信度或方向波动超过 3° 的样本。");
        }
        const auto fit = fitCameraView(samples, camera, referenceSize);
        if (!fit.valid) return QStringLiteral("四点拟合证据无效：") + fit.error;
        // The optimizer may find a valid camera even when the file's declared
        // camera was edited. Validate the camera that will actually be used,
        // using the existing fitter's RMS <=25 px / max <=50 px gates.
        double squared = 0;
        double maximum = 0;
        for (const auto &point : samples) {
            SoundSourceDirection direction;
            direction.azimuthDegrees = point.direction.azimuthDegrees;
            direction.elevationDegrees = point.direction.elevationDegrees;
            const auto projection = projectDirection(direction, camera);
            if (!projection.valid || !projection.inFront)
                return QStringLiteral("文件视角无法投影四点拟合证据。");
            const double dx = (projection.normalizedPoint.x() - point.normalizedVideoPoint.x()) * referenceSize.width();
            const double dy = (projection.normalizedPoint.y() - point.normalizedVideoPoint.y()) * referenceSize.height();
            const double residual = std::hypot(dx, dy);
            if (!std::isfinite(residual)) return QStringLiteral("文件视角重投影产生非有限误差。");
            squared += residual * residual;
            maximum = std::max(maximum, residual);
        }
        const double rms = std::sqrt(squared / samples.size());
        if (rms > 25.0 || maximum > 50.0)
            return QStringLiteral("文件视角与四点证据不一致：RMS %1 px / 最大 %2 px。").arg(rms, 0, 'f', 2).arg(maximum, 0, 'f', 2);
        return {};
    };
    const auto error = evaluate();
    cache.insert(key, new QString(error));
    return error;
}

QByteArray CameraProfile::json() const
{
    QJsonArray values {camera.centerAzimuthDegrees, camera.centerElevationDegrees,
        camera.horizontalFovDegrees, camera.verticalFovDegrees, camera.rollDegrees};
    QJsonArray points;
    for (const auto &p : samples) points.append(QJsonArray {p.direction.azimuthDegrees, p.direction.elevationDegrees,
        p.normalizedVideoPoint.x(), p.normalizedVideoPoint.y(), p.confidence, p.angularDeviationDegrees});
    const QJsonValue binding = sourceTransport.isEmpty() && sourceDeviceId.isEmpty() ? QJsonValue(QJsonValue::Null)
        : QJsonValue(QJsonObject {{"transport", sourceTransport}, {"device_id_base64", QString::fromLatin1(sourceDeviceId.toBase64())},
            {"method", "four_point_pinhole_fit"}});
    return QJsonDocument(QJsonObject {{"format", "m128-camera-v3"}, {"projection", "pinhole"},
        {"values", values}, {"samples", points}, {"reference_size", QJsonArray {referenceSize.width(), referenceSize.height()}},
        {"source_binding", binding}, {"distortion_validated", false}, {"hardware_synchronized", false}}).toJson();
}

bool CameraProfile::load(const QByteArray &bytes, CameraProfile *destination, QString *error)
{
    auto fail = [&](const QString &message) { if (error) *error = message; return false; };
    const auto object = QJsonDocument::fromJson(bytes).object();
    const bool legacy = object["format"] == "m128-camera-v1";
    const bool boundFormat = object["format"] == "m128-camera-v3";
    if (!legacy && ((!boundFormat && object["format"] != "m128-camera-v2") || object["projection"] != "pinhole"))
        return fail(QStringLiteral("校准文件格式或投影模型不匹配"));
    auto validNumber = [](const QJsonValue &value, double low, double high) {
        return value.isDouble() && std::isfinite(value.toDouble()) && value.toDouble() >= low && value.toDouble() <= high;
    };
    const auto values = object["values"].toArray();
    if (values.size() != 5) return fail(QStringLiteral("校准文件需要五项视角参数"));
    for (int i = 0; i < 5; ++i) if (!validNumber(values[i], i == 2 || i == 3 ? 5 : -89, i == 2 || i == 3 ? 170 : 89))
        return fail(QStringLiteral("视角参数非数值或超出允许范围"));
    CameraProfile candidate;
    candidate.camera = {values[0].toDouble(), values[1].toDouble(), values[2].toDouble(), values[3].toDouble(), values[4].toDouble()};
    if (!legacy) {
        const auto size = object["reference_size"].toArray();
        if (size.size() != 2 || !validNumber(size[0], 1, 32768) || !validNumber(size[1], 1, 32768)
            || size[0].toDouble() != size[0].toInt() || size[1].toDouble() != size[1].toInt())
            return fail(QStringLiteral("校准参考图像尺寸无效"));
        candidate.referenceSize = {size[0].toInt(), size[1].toInt()};
        if (!object["samples"].isArray() || object["samples"].toArray().size() > 4)
            return fail(QStringLiteral("校准样本必须是至多四点的数组"));
        for (const auto &sample : object["samples"].toArray()) {
            const auto p = sample.toArray();
            if (p.size() != 6 || !validNumber(p[0], -90, 90) || !validNumber(p[1], -90, 90)
                || !validNumber(p[2], 0, 1) || !validNumber(p[3], 0, 1) || !validNumber(p[4], 0, 1) || !validNumber(p[5], 0, 180))
                return fail(QStringLiteral("校准点的方向、像素位置或质量参数无效"));
            candidate.samples.append({{p[0].toDouble(), p[1].toDouble()}, {p[2].toDouble(), p[3].toDouble()}, p[4].toDouble(), p[5].toDouble()});
        }
    }
    if (boundFormat) {
        const auto binding = object["source_binding"];
        if (!binding.isNull() && !binding.isObject()) return fail(QStringLiteral("相机来源绑定必须是对象或 null"));
        if (binding.isObject()) {
            const auto source = binding.toObject();
            const auto encoded = source["device_id_base64"].toString().toLatin1();
            const auto id = QByteArray::fromBase64(encoded, QByteArray::AbortOnBase64DecodingErrors);
            if ((source["transport"] != "qt_camera" && source["transport"] != "fpga_dvp_bridge") || source["method"] != "four_point_pinhole_fit"
                || id.isEmpty() || id.size() > 4096 || id.toBase64() != encoded || candidate.samples.size() != 4)
                return fail(QStringLiteral("相机来源绑定缺少有效设备身份或同源四点拟合证据"));
            candidate.sourceTransport = source["transport"].toString();
            candidate.sourceDeviceId = id;
            if (const auto validation = candidate.fitValidationError(); !validation.isEmpty()) return fail(validation);
        }
    }
    if (destination) *destination = candidate;
    if (error) error->clear();
    return true;
}

} // namespace MicArray::Array128
