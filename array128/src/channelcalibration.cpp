#include "channelcalibration.h"
#include "localizationfft.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace MicArray::Array128 {
namespace {
constexpr double Pi = 3.14159265358979323846;
constexpr int N = 2048, First = 13, Last = 256, Bins = Last - First + 1;
using Complex = std::complex<double>;
struct Spectrum
{
    std::array<double, Bins> power {};
    std::array<Complex, Bins> cross {};
};
double distance(const MicrophonePosition &p, const std::array<double, 3> &source)
{
    return std::sqrt(std::pow(p.xMeters - source[0], 2) + std::pow(p.yMeters - source[1], 2) + std::pow(p.zMeters - source[2], 2));
}
struct Fit { double delay = 0, quality = 0, coherence = 0; bool inverted = false; int bins = 0; };
Fit phaseFit(const Spectrum &channel, const Spectrum &reference, double propagation)
{
    std::array<Complex, Bins> vectors {};
    std::array<double, Bins> weights {};
    const double maxCh = *std::max_element(channel.power.begin(), channel.power.end());
    const double maxRef = *std::max_element(reference.power.begin(), reference.power.end());
    Fit fit; double sumWeight = 0;
    for (int k = 0; k < Bins; ++k) {
        if (channel.power[k] < maxCh * .001 || reference.power[k] < maxRef * .001 || std::abs(channel.cross[k]) < 1e-20) continue;
        const double coherence = std::clamp(std::norm(channel.cross[k]) / std::max(channel.power[k] * reference.power[k], 1e-30), 0.0, 1.0);
        fit.coherence += coherence; ++fit.bins;
        weights[k] = coherence;
        vectors[k] = channel.cross[k] / std::abs(channel.cross[k]) * std::polar(1.0, 2 * Pi * (First + k) * propagation / N);
        sumWeight += coherence;
    }
    if (fit.bins) fit.coherence /= fit.bins;
    if (fit.bins < 48 || sumWeight < 1e-9) return fit;
    auto response = [&](double delay) {
        double result = 0;
        for (int k = 0; k < Bins; ++k) if (weights[k])
            result += weights[k] * (vectors[k] * std::polar(1.0, 2 * Pi * (First + k) * delay / N)).real();
        return result / sumWeight;
    };
    double signedPeak = 0;
    for (int step = -64; step <= 64; ++step) {
        const double delay = step / 8.0, value = response(delay);
        if (std::abs(value) > fit.quality) { fit.quality = std::abs(value); fit.delay = delay; signedPeak = value; }
    }
    const double sign = signedPeak < 0 ? -1 : 1;
    const double left = sign * response(fit.delay - .125), middle = sign * response(fit.delay), right = sign * response(fit.delay + .125);
    const double curvature = left - 2 * middle + right;
    if (curvature < -1e-12) fit.delay += std::clamp(.5 * (left - right) / curvature, -1.0, 1.0) * .125;
    fit.inverted = sign < 0; fit.quality = std::abs(response(fit.delay));
    return fit;
}
}

QString channelGeometryHash(const Geometry &geometry)
{
    auto value = geometry.json(); value.remove("name");
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(value).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
}

QString validateChannelCalibrationRequest(const Geometry &geometry, const ChannelCalibrationRequest &request)
{
    if (!geometry.valid()) return QStringLiteral("请先导入真实 128 阵元坐标");
    if (request.reference < 0 || request.reference >= Channels || request.disabled[request.reference]) return QStringLiteral("参考通道必须启用，范围 CH0–127");
    if (!std::isfinite(request.soundSpeed) || request.soundSpeed < 300 || request.soundSpeed > 380) return QStringLiteral("声速必须在 300–380 m/s");
    for (double position : request.source) if (!std::isfinite(position) || std::abs(position) > 20) return QStringLiteral("声源坐标必须有限且在 ±20 m 内");
    if (std::count(request.disabled.begin(), request.disabled.end(), false) < 16) return QStringLiteral("至少需要 16 个未屏蔽通道");
    for (const auto &p : geometry.microphones) if (distance(p, request.source) < .5) return QStringLiteral("扬声器应距离每个阵元至少 0.5 m，建议放在中心正前方 2 m");
    return {};
}

ChannelCalibrationProfile measureChannelCalibration(const QVector<QVector<float>> &raw,
    const Geometry &geometry, const ChannelCalibrationRequest &request)
{
    ChannelCalibrationProfile result; result.request = request; result.geometryHash = channelGeometryHash(geometry);
    result.createdUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    if (!validateChannelCalibrationRequest(geometry, request).isEmpty() || raw.size() != Channels) return result;
    for (const auto &channel : raw) if (channel.size() != ChannelCalibrationFrames) return result;
    std::vector<std::array<Spectrum, Channels>> spectra(2);
    std::array<bool, Channels> invalid {};
    std::array<double, Channels> square {}, mean {};
    std::array<QVector<Complex>, Channels> fft;
    for (auto &channel : fft) channel.resize(N);
    double windowPower = 0;
    std::array<double, N> window;
    for (int i = 0; i < N; ++i) { window[i] = .5 - .5 * std::cos(2 * Pi * i / N); windowPower += window[i] * window[i]; }
    // Two independent time halves: averaging must not hide a moving source or changing gain.
    for (int frame = 0; frame < 48; ++frame) {
        for (int ch = 0; ch < Channels; ++ch) {
            if (request.disabled[ch]) continue;
            double dc = 0;
            for (int i = 0; i < N; ++i) {
                const double value = raw[ch][frame * N + i];
                if (!std::isfinite(value) || std::abs(value) >= 8388607.0 / 8388608) invalid[ch] = true;
                const double safe = std::isfinite(value) ? value : 0;
                dc += safe; square[ch] += safe * safe; mean[ch] += safe;
            }
            dc /= N;
            for (int i = 0; i < N; ++i) fft[ch][i] = (std::isfinite(raw[ch][frame * N + i]) ? raw[ch][frame * N + i] - dc : 0) * window[i];
            LocalizationFft::transform(&fft[ch], false);
        }
        for (int ch = 0; ch < Channels; ++ch) if (!request.disabled[ch]) for (int k = 0; k < Bins; ++k) {
            auto &spectrum = spectra[frame / 24][ch];
            spectrum.power[k] += std::norm(fft[ch][First + k]);
            spectrum.cross[k] += fft[ch][First + k] * std::conj(fft[request.reference][First + k]);
        }
    }
    QVector<double> sensitivities;
    std::array<double, Channels> sensitivity {};
    const double referenceDistance = distance(geometry.microphones[request.reference], request.source);
    for (int ch = 0; ch < Channels; ++ch) {
        auto &value = result.values[ch];
        if (request.disabled[ch]) { value.reason = QStringLiteral("已屏蔽，未测量"); continue; }
        const double acPower = std::max(0.0, square[ch] / ChannelCalibrationFrames - std::pow(mean[ch] / ChannelCalibrationFrames, 2));
        value.rmsDb = 10 * std::log10(std::max(acPower, 1e-12));
        if (invalid[ch] || invalid[request.reference]) { value.reason = QStringLiteral("通道或参考削顶/非有限样本"); continue; }
        if (value.rmsDb < -65 || square[request.reference] / ChannelCalibrationFrames < 1e-7) { value.reason = QStringLiteral("信号过低，请提高测试音音量"); continue; }
        const double radius = distance(geometry.microphones[ch], request.source);
        const double propagation = (radius - referenceDistance) * SampleRate / request.soundSpeed;
        const auto first = phaseFit(spectra[0][ch], spectra[0][request.reference], propagation);
        const auto second = phaseFit(spectra[1][ch], spectra[1][request.reference], propagation);
        value.coherence = std::min(first.coherence, second.coherence); value.fit = std::min(first.quality, second.quality);
        value.delaySamples = (first.delay + second.delay) / 2; value.inverted = first.inverted;
        double energy[2] {};
        for (int half = 0; half < 2; ++half) for (double power : spectra[half][ch].power) energy[half] += power;
        sensitivity[ch] = std::sqrt((energy[0] + energy[1]) / (48 * windowPower * N / 2)) * radius;
        if (first.bins < 48 || second.bins < 48) value.reason = QStringLiteral("有效带宽不足，不能用单频校准初相");
        else if (value.coherence < .8) value.reason = QStringLiteral("相干性不足：检查噪声、反射或参考通道");
        else if (value.fit < .97 || std::abs(value.delaySamples) > 7.8) value.reason = QStringLiteral("无法用 ±8 样点时延/极性解释相位，请排查硬件或声源位置");
        else if (first.inverted != second.inverted || std::abs(first.delay - second.delay) > .25
            || std::abs(10 * std::log10(std::max(energy[0], 1e-30) / std::max(energy[1], 1e-30))) > 1.5)
            value.reason = QStringLiteral("两段测量不稳定：请固定声源并关闭自动音量");
        else { value.accepted = true; value.reason = QStringLiteral("通过"); sensitivities.append(sensitivity[ch]); }
    }
    if (sensitivities.isEmpty()) return result;
    std::sort(sensitivities.begin(), sensitivities.end());
    const double target = sensitivities[sensitivities.size() / 2];
    result.valid = true;
    for (int ch = 0; ch < Channels; ++ch) if (!request.disabled[ch]) {
        auto &value = result.values[ch];
        if (value.accepted) {
            value.gainDb = 20 * std::log10(target / sensitivity[ch]);
            if (std::abs(value.gainDb) > 12) { value.accepted = false; value.reason = QStringLiteral("所需增益超过 ±12 dB，请排查通道"); }
        }
        result.valid &= value.accepted;
    }
    return result;
}

bool ChannelCalibrationProfile::compatible(const Geometry &geometry, const std::array<bool, Channels> &disabled) const
{
    if (!valid || !geometry.valid() || geometryHash != channelGeometryHash(geometry) || !validateChannelCalibrationRequest(geometry, request).isEmpty()) return false;
    for (int ch = 0; ch < Channels; ++ch) {
        const auto &value = values[ch];
        if (!disabled[ch] && !value.accepted) return false;
        if (value.accepted && (!std::isfinite(value.gainDb) || std::abs(value.gainDb) > 12
            || !std::isfinite(value.delaySamples) || std::abs(value.delaySamples) > 7.8)) return false;
    }
    return true;
}

double ChannelCalibrationProfile::commonDelaySamples() const
{
    double maximum = 0;
    for (const auto &value : values) if (value.accepted) maximum = std::max(maximum, value.delaySamples);
    return std::ceil(maximum) + 4;
}

QJsonObject ChannelCalibrationProfile::json() const
{
    QJsonArray rows, source;
    for (double p : request.source) source.append(p);
    for (int ch = 0; ch < Channels; ++ch) {
        const auto &v = values[ch]; rows.append(QJsonObject{{"channel", ch}, {"accepted", v.accepted}, {"gain_db", v.gainDb},
            {"electrical_delay_samples", v.delaySamples}, {"inverted", v.inverted}, {"coherence", v.coherence},
            {"phase_fit", v.fit}, {"raw_ac_rms_dbfs", v.rmsDb}, {"reason", v.reason}});
    }
    return {{"format", "micarray128-channel-calibration-v1"}, {"sample_rate", SampleRate}, {"geometry_sha256", geometryHash},
        {"created_utc", createdUtc}, {"valid", valid}, {"reference_channel", request.reference}, {"source_m", source},
        {"sound_speed_m_s", request.soundSpeed}, {"frames", ChannelCalibrationFrames}, {"channels", rows},
        {"method", "broadband-300-6000Hz-spherical-spreading-gain-delay-polarity"}, {"common_delay_samples", commonDelaySamples()},
        {"scope", "Host DSP only; raw UDP, raw channel monitoring/recording and FPGA unchanged. Relative calibration, not SPL or arbitrary frequency-response equalization."}};
}

bool ChannelCalibrationProfile::load(const QByteArray &bytes, ChannelCalibrationProfile *destination, QString *error)
{
    auto fail = [&] { if (error) *error = QStringLiteral("校准文件格式、质量标记或参数不合法，原配置未更改"); return false; };
    if (bytes.size() > 1024 * 1024) return fail();
    const auto o = QJsonDocument::fromJson(bytes).object();
    if (o["format"] != "micarray128-channel-calibration-v1" || o["sample_rate"] != SampleRate || !o["valid"].isBool() || !o["valid"].toBool()
        || o["method"] != "broadband-300-6000Hz-spherical-spreading-gain-delay-polarity") return fail();
    ChannelCalibrationProfile candidate; candidate.valid = true; candidate.geometryHash = o["geometry_sha256"].toString(); candidate.createdUtc = o["created_utc"].toString();
    const auto hash = QByteArray::fromHex(candidate.geometryHash.toLatin1());
    if (hash.size() != 32 || QString::fromLatin1(hash.toHex()) != candidate.geometryHash) return fail();
    auto number = [](const QJsonValue &v, double low, double high) { return v.isDouble() && std::isfinite(v.toDouble()) && v.toDouble() >= low && v.toDouble() <= high; };
    if (!number(o["reference_channel"], 0, 127) || std::floor(o["reference_channel"].toDouble()) != o["reference_channel"].toDouble()
        || !number(o["sound_speed_m_s"], 300, 380)) return fail();
    candidate.request.reference = o["reference_channel"].toInt(); candidate.request.soundSpeed = o["sound_speed_m_s"].toDouble();
    const auto source = o["source_m"].toArray(); if (source.size() != 3) return fail();
    for (int axis = 0; axis < 3; ++axis) { if (!number(source[axis], -20, 20)) return fail(); candidate.request.source[axis] = source[axis].toDouble(); }
    const auto rows = o["channels"].toArray(); if (rows.size() != Channels) return fail();
    QSet<int> seen; int accepted = 0;
    for (const auto &row : rows) {
        const auto r = row.toObject();
        if (!number(r["channel"], 0, 127) || r["channel"].toDouble() != std::floor(r["channel"].toDouble())) return fail();
        const int ch = r["channel"].toInt(); if (seen.contains(ch)) return fail(); seen.insert(ch);
        if (!r["accepted"].isBool() || !r["inverted"].isBool() || !number(r["gain_db"], -12, 12)
            || !number(r["electrical_delay_samples"], -7.8, 7.8) || !number(r["coherence"], 0, 1)
            || !number(r["phase_fit"], 0, 1) || !number(r["raw_ac_rms_dbfs"], -120, 6)) return fail();
        auto &v = candidate.values[ch]; v = {r["accepted"].toBool(), r["gain_db"].toDouble(), r["electrical_delay_samples"].toDouble(),
            r["inverted"].toBool(), r["coherence"].toDouble(), r["phase_fit"].toDouble(), r["raw_ac_rms_dbfs"].toDouble(), r["reason"].toString()};
        candidate.request.disabled[ch] = !v.accepted;
        if (v.accepted && (v.coherence < .8 || v.fit < .97 || v.rmsDb < -65)) return fail();
        accepted += v.accepted;
    }
    if (accepted < 16 || !candidate.values[candidate.request.reference].accepted) return fail();
    *destination = candidate; if (error) error->clear(); return true;
}

void ChannelCalibrationFilter::configure(const ChannelCalibrationProfile &profile, bool enabled)
{
    m_enabled = enabled && profile.valid; reset();
    for (const auto &value : profile.values) if (value.accepted && (!std::isfinite(value.gainDb) || std::abs(value.gainDb) > 12
        || !std::isfinite(value.delaySamples) || std::abs(value.delaySamples) > 7.8)) m_enabled = false;
    if (!m_enabled) return;
    const double base = profile.commonDelaySamples();
    for (int ch = 0; ch < Channels; ++ch) {
        auto &tap = m_taps[ch]; const auto &value = profile.values[ch];
        const double delay = base - (value.accepted ? value.delaySamples : 0);
        tap.first = int(std::floor(delay)) - 3;
        tap.gain = value.accepted ? std::pow(10, value.gainDb / 20) * (value.inverted ? -1 : 1) : 1;
        double sum = 0;
        for (int k = 0; k < 8; ++k) {
            const double x = delay - (tap.first + k);
            tap.weights[k] = std::abs(x) < 1e-10 ? 1 : std::abs(x) >= 4 ? 0 : std::sin(Pi * x) / (Pi * x) * (.5 + .5 * std::cos(Pi * x / 4));
            sum += tap.weights[k];
        }
        for (double &weight : tap.weights) weight /= sum;
    }
}
void ChannelCalibrationFilter::reset() { m_history = {}; m_position = 0; }
void ChannelCalibrationFilter::process(QVector<QVector<float>> *channels)
{
    if (!m_enabled || channels->size() != Channels) return;
    const int size = channels->front().size(); for (const auto &channel : *channels) if (channel.size() != size) return;
    for (int i = 0; i < size; ++i) {
        for (int ch = 0; ch < Channels; ++ch) {
            const auto &tap = m_taps[ch]; auto &history = m_history[ch]; history[m_position] = (*channels)[ch][i];
            double sample = 0;
            for (int k = 0; k < 8; ++k) sample += tap.weights[k] * history[(m_position - tap.first - k + 80) % 40];
            (*channels)[ch][i] = float(sample * tap.gain);
        }
        m_position = (m_position + 1) % 40;
    }
}

QByteArray channelCalibrationTestWav()
{
    constexpr int count = SampleRate * 6;
    QByteArray bytes(44 + count * 2, '\0');
    memcpy(bytes.data(), "RIFF", 4); qToLittleEndian<quint32>(bytes.size() - 8, bytes.data() + 4); memcpy(bytes.data() + 8, "WAVEfmt ", 8);
    qToLittleEndian<quint32>(16, bytes.data() + 16); qToLittleEndian<quint16>(1, bytes.data() + 20); qToLittleEndian<quint16>(1, bytes.data() + 22);
    qToLittleEndian<quint32>(SampleRate, bytes.data() + 24); qToLittleEndian<quint32>(SampleRate * 2, bytes.data() + 28);
    qToLittleEndian<quint16>(2, bytes.data() + 32); qToLittleEndian<quint16>(16, bytes.data() + 34); memcpy(bytes.data() + 36, "data", 4);
    qToLittleEndian<quint32>(count * 2, bytes.data() + 40);
    quint32 random = 0x128cafe;
    for (int i = 0; i < count; ++i) {
        random ^= random << 13; random ^= random >> 17; random ^= random << 5;
        const double fade = std::clamp(std::min(i, count - 1 - i) / (SampleRate * .2), 0.0, 1.0);
        const double sample = (random / 4294967295.0 * 2 - 1) * .12 * fade;
        qToLittleEndian<qint16>(qint16(std::lround(sample * 32767)), bytes.data() + 44 + i * 2);
    }
    return bytes;
}

} // namespace MicArray::Array128
