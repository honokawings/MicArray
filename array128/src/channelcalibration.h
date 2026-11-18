#pragma once

#include "geometry.h"
#include "protocol.h"

#include <array>

namespace MicArray::Array128 {

struct ChannelCalibrationRequest
{
    std::array<double, 3> source {0, 0, 2};
    int reference = 0;
    double soundSpeed = 343;
    std::array<bool, Channels> disabled {};
    bool operator==(const ChannelCalibrationRequest &) const = default;
};

struct ChannelCalibrationValue
{
    bool accepted = false;
    double gainDb = 0;
    double delaySamples = 0; // Measured electrical delay relative to reference, AFTER removing propagation.
    bool inverted = false;
    double coherence = 0;
    double fit = 0;
    double rmsDb = -120;
    QString reason;
    bool operator==(const ChannelCalibrationValue &) const = default;
};

struct ChannelCalibrationProfile
{
    QString geometryHash;
    QString createdUtc;
    ChannelCalibrationRequest request;
    std::array<ChannelCalibrationValue, Channels> values;
    bool valid = false;
    bool operator==(const ChannelCalibrationProfile &) const = default;
    bool compatible(const Geometry &geometry, const std::array<bool, Channels> &disabled) const;
    double commonDelaySamples() const;
    QJsonObject json() const;
    static bool load(const QByteArray &bytes, ChannelCalibrationProfile *destination, QString *error);
};

struct ChannelCalibrationMeasurement
{
    enum class Stage { Idle, Capturing, Analyzing, Ready, Failed };
    Stage stage = Stage::Idle;
    int frames = 0;
    quint64 token = 0;
    QString message = QStringLiteral("尚未测量；请按准备步骤设置固定宽带声源。");
    ChannelCalibrationProfile result;
    bool busy() const { return stage == Stage::Capturing || stage == Stage::Analyzing; }
};

constexpr int ChannelCalibrationFrames = 2048 * 48; // 2.048 s, bounded to 48 MiB of PCM floats.
QString channelGeometryHash(const Geometry &geometry);
QString validateChannelCalibrationRequest(const Geometry &geometry, const ChannelCalibrationRequest &request);
ChannelCalibrationProfile measureChannelCalibration(const QVector<QVector<float>> &raw,
    const Geometry &geometry, const ChannelCalibrationRequest &request);
QByteArray channelCalibrationTestWav();

class ChannelCalibrationFilter
{
public:
    void configure(const ChannelCalibrationProfile &profile, bool enabled);
    void reset();
    void process(QVector<QVector<float>> *channels);
private:
    struct Tap { int first = 0; std::array<double, 8> weights {}; double gain = 1; };
    std::array<Tap, Channels> m_taps;
    std::array<std::array<float, 40>, Channels> m_history {};
    int m_position = 0;
    bool m_enabled = false;
};

} // namespace MicArray::Array128
