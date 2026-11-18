#include "fusionpackagecheck.h"
#include "fusioncontext.h"
#include "fusionmodel.h"

#include <QCryptographicHash>
#include <QColor>
#include <QDir>
#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QSettings>

#include <algorithm>
#include <cmath>

namespace MicArray::Array128
{

QJsonObject verifyFusionPackage(const QString &directory)
{
    QJsonObject report {{"format", "micarray128-fusion-package-check-v1"}, {"passed", false},
        {"verified_utc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"scope", "Package loading/inference/geometry checks only; not real-camera or physical acoustic acceptance"},
        {"settings_modified", false}, {"hardware_started", false}, {"phase", "metadata"}};
    const auto fail = [&](const QString &message)
    {
        report["error"] = message;
        return report;
    };
    const QDir root(directory);
    const QString modelPath = root.absoluteFilePath("fusion/fusion.onnx");
    const QString metadataPath = root.absoluteFilePath("fusion/fusion.json");
    const QString runtimePath = root.absoluteFilePath("onnxruntime.dll");
    QFile metadataFile(metadataPath);
    if (!metadataFile.open(QIODevice::ReadOnly) || metadataFile.size() > 1024 * 1024)
        return fail(QStringLiteral("无法读取包内模型描述"));
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(metadataFile.readAll(), &parseError);
    QString error;
    if (parseError.error != QJsonParseError::NoError || !document.isObject()
        || !FusionModel::validateMetadata(document.object(), &error))
        return fail(error.isEmpty() ? QStringLiteral("包内模型描述格式无效") : error);
    const auto metadata = document.object();
    report["phase"] = "geometry";
    if (!metadata["geometry_channel_mapping_confirmed"].toBool()
        || !metadata["geometry_axis_mapping_confirmed"].toBool())
        return fail(QStringLiteral("完整硬件适配包需要明确确认的通道与坐标方向"));
    QFile geometryFile(root.absoluteFilePath("geometry/geometry.json"));
    if (!geometryFile.open(QIODevice::ReadOnly) || geometryFile.size() > 1024 * 1024)
        return fail(QStringLiteral("缺少包内真实阵列坐标"));
    const auto geometryBytes = geometryFile.readAll();
    const auto geometryHash = QCryptographicHash::hash(geometryBytes, QCryptographicHash::Sha256).toHex();
    if (geometryHash != metadata["geometry_coordinates_source_sha256"].toString().toLatin1().toLower())
        return fail(QStringLiteral("坐标文件 SHA-256 与训练来源不一致"));
    ProcessingSettings settings;
    settings.camera = {0, 0, 90, 60, 0};
    settings.gridColumns = 72; settings.gridRows = 45;
    settings.soundSpeed = 343; settings.maxSources = 4; settings.minimumSourceSeparationDegrees = 4;
    if (!Geometry::load(geometryBytes, &settings.geometry, &error)) return fail(error);
    error = fusionDomainError(metadata, settings);
    if (!error.isEmpty()) return fail(error);
    int rejected = 0;
    for (int ch = 0; ch < 128; ++ch)
    {
        auto changed = settings;
        changed.geometry.microphones[ch].xMeters += .000001;
        if (fusionDomainError(metadata, changed).isEmpty())
            return fail(QStringLiteral("CH%1 坐标扰动未被几何检查拒绝").arg(ch));
        ++rejected;
    }
    auto permuted = settings;
    std::swap(permuted.geometry.microphones[0], permuted.geometry.microphones[127]);
    if (fusionDomainError(metadata, permuted).isEmpty()) return fail(QStringLiteral("通道置换未被几何检查拒绝"));
    report["geometry_guard_rejections"] = ++rejected;
    report["geometry_source_sha256"] = QString::fromLatin1(geometryHash);
    report["geometry_channels"] = settings.geometry.microphones.size();

    // Report the operator's geometry without changing it or silently replacing
    // it with the bundled table. Other DSP parameters need explicit consent via
    // the existing Model Recommendations button in the interactive UI.
    QSettings preferences("MicArray", "MicArray128");
    const auto currentGeometry = preferences.value("geometry").toByteArray();
    report["current_profile_geometry_present"] = !currentGeometry.isEmpty();
    if (!currentGeometry.isEmpty())
    {
        auto current = settings;
        QString currentError;
        const bool valid = Geometry::load(currentGeometry, &current.geometry, &currentError);
        if (valid) currentError = fusionDomainError(metadata, current);
        report["current_profile_geometry_matches"] = valid && currentError.isEmpty();
        report["current_profile_geometry_error"] = currentError;
    }
    report["phase"] = "runtime_and_model";
    FusionModel model;
    if (!model.load(modelPath, metadataPath, runtimePath, &error)) return fail(error);
    report["runtime_version"] = model.runtimeVersion();
    report["runtime_path"] = runtimePath;
    report["model_sha256"] = metadata["model_sha256"];
    report["phase"] = "synthetic_inference";
    QImage image(320, 192, QImage::Format_RGB888);
    image.fill(QColor(40, 80, 120));
    const QVector<float> heat(72 * 45, .25f);
    const auto result = model.infer(image, heat, 72, 45, settings.camera);
    if (!result.valid || result.rawOutput.size() != 1260 * 9
        || !std::all_of(result.rawOutput.cbegin(), result.rawOutput.cend(), [](float value) { return std::isfinite(value); }))
        return fail(result.error.isEmpty() ? QStringLiteral("实际推理输出形状或数值无效") : result.error);
    report["inference_ms"] = result.elapsedMs;
    report["output_values"] = result.rawOutput.size();
    report["phase"] = "complete";
    report["error"] = QString();
    report["passed"] = true;
    return report;
}

}
