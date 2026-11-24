#include "videosource.h"

#include <QJsonArray>

namespace MicArray::Array128 {

QString VideoSourceContract::captureError() const
{
    if (transport == "fpga_dvp_bridge")
        return bridgeConfigured ? QString() : QStringLiteral("MVID v1 开发接入：请显式填写视频监听/来源地址和端口。M128 UDP 仅含音频；协议支持尚未实板验证。");
    if (transport != "qt_camera") return QStringLiteral("未知视频接入方式，拒绝采集和融合。");
    if (deviceId.isEmpty()) return QStringLiteral("未选择有效本机摄像头；它只是独立兼容输入，不代表 DVP 摄像头已接入。");
    return {};
}

QString VideoSourceContract::fusionError(const CameraProfile &profile) const
{
    if (const auto error = captureError(); !error.isEmpty()) return error;
    if (!frameSize.isValid()) return QStringLiteral("等待当前摄像头有效视频帧。");
    if (deviceId.isEmpty()) return QStringLiteral("等待完整视频帧与有效来源身份。");
    if (!profile.camera.isValid()) return QStringLiteral("针孔视角参数无效。");
    if (profile.sourceTransport.isEmpty() || profile.sourceDeviceId.isEmpty())
        return QStringLiteral("当前视频源未绑定四点视角拟合；旧版校准和商品视场角不能用于启用融合。");
    if (profile.sourceTransport != transport || profile.sourceDeviceId != deviceId)
        return QStringLiteral("校准属于其他视频源；更换摄像头后必须重新采集四点或载入同源 v3 校准。");
    if (profile.referenceSize != frameSize)
        return QStringLiteral("当前视频尺寸与校准不一致；请核对裁切/分辨率并重新拟合。");
    if (const auto error = profile.fitValidationError(); !error.isEmpty()) return error;
    return {};
}

QJsonObject VideoSourceContract::json(const CameraProfile &profile) const
{
    return {{"transport", transport}, {"device_id_base64", deviceId.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(QString::fromLatin1(deviceId.toBase64()))},
        {"mvid_development_protocol", transport == "fpga_dvp_bridge"}, {"hardware_video_validated", false},
        {"frame_size", frameSize.isValid() ? QJsonValue(QJsonArray {frameSize.width(), frameSize.height()}) : QJsonValue(QJsonValue::Null)},
        {"capture_error", captureError()}, {"calibration_gate", fusionError(profile)},
        {"calibration_scope", "four_point_pinhole_fit_only"}, {"distortion_validated", false},
        {"timestamp_basis", "host_arrival_monotonic_approximation"}, {"hardware_synchronized", false},
        {"measured_video_latency_ms", QJsonValue(QJsonValue::Null)}, {"measured_clock_offset_ms", QJsonValue(QJsonValue::Null)},
        {"selected_camera_declaration", "OV5640 / 120 degree undistorted (seller claim; not calibration)"}};
}

} // namespace MicArray::Array128
