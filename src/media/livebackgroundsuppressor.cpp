#include "media/livebackgroundsuppressor.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace MicArray {
namespace {
constexpr float BinHz = 48000.0f / 4096;
constexpr int PitchBins = 306;
using PitchBand = std::array<float, PitchBins>;

std::pair<float, float> harmonicEvidence(const PitchBand &power)
{
    PitchBand smooth{}, peak{}, valley{};
    for (int i = 1; i < PitchBins - 1; ++i)
        smooth[i] = 0.15f * (power[i - 1] + power[i + 1]) + 0.70f * power[i];
    for (int i = 2; i < PitchBins - 2; ++i) {
        peak[i] = std::max({smooth[i - 1], smooth[i], smooth[i + 1]});
        valley[i] = (smooth[i - 1] + smooth[i] + smooth[i + 1]) / 3;
    }
    auto begin = smooth.begin() + 8;
    auto quantile = begin + 130;
    std::nth_element(begin, quantile, smooth.begin() + 150);
    const float level = std::max(*quantile * 0.015f, 1.e-20f);
    float best = 0, fundamental = 78;
    for (int hz = 78; hz <= 333; hz += 3) {
        float score = 0;
        for (int harmonic = 1; harmonic <= 10; ++harmonic) {
            const float high = peak[std::lround(hz * harmonic / BinHz)];
            const float low = valley[std::lround(hz * (harmonic + 0.5f) / BinHz)];
            const float contrast = (high - low) / (high + low + 1.e-22f);
            score += std::clamp((contrast - 0.26f) / 0.70f, 0.0f, 1.0f)
                     * std::min(1.0f, high / level);
        }
        if (score > best) {
            best = score;
            fundamental = hz;
        }
    }
    return {fundamental, std::clamp((best / 10 - 0.59f) / 0.30f, 0.0f, 1.0f)};
}
} // namespace

LiveBackgroundSuppressor::LiveBackgroundSuppressor()
{
    m_minGain[0] = 1;
    for (int bin = 1; bin < ControlledBins; ++bin) {
        const float taper = std::clamp(std::log2(730 / (bin * BinHz)) / 1.45f, 0.0f, 1.0f);
        m_minGain[bin] = std::pow(10.0f, -9.5f * taper / 20);
    }
    reset();
}

void LiveBackgroundSuppressor::reset()
{
    m_blockHop = m_count = m_write = 0;
    m_gain.fill(1);
    m_anchor.fill(1);
    m_smoothed.fill(0);
}

void LiveBackgroundSuppressor::process(std::span<std::complex<float>> spectrum, float targetPresence)
{
    if (spectrum.size() < PitchBins) return;
    PitchBand power{};
    for (int bin = 0; bin < PitchBins; ++bin) power[bin] = std::norm(spectrum[bin]);
    Band instant{};
    for (int bin = 1; bin < ControlledBins; ++bin) {
        instant[bin] = 0.60f * power[bin] + 0.20f * (power[bin - 1] + power[bin + 1]);
        m_smoothed[bin] = m_count == 0 && m_blockHop == 0 ? instant[bin]
            : 0.62f * m_smoothed[bin] + 0.38f * instant[bin];
        m_blockMin[bin] = m_blockHop == 0 ? m_smoothed[bin]
            : std::min(m_blockMin[bin], m_smoothed[bin]);
    }

    if (++m_blockHop == 8) {
        m_blockHop = 0;
        m_history[m_write] = m_blockMin;
        m_write = (m_write + 1) % HistoryBlocks;
        m_count = std::min(m_count + 1, HistoryBlocks);
        const float position = 0.45f * (m_count - 1);
        const int index = static_cast<int>(position);
        for (int bin = 1; bin < ControlledBins; ++bin) {
            std::array<float, HistoryBlocks> values;
            for (int i = 0; i < m_count; ++i) values[i] = m_history[i][bin];
            std::sort(values.begin(), values.begin() + m_count);
            m_floor[bin] = std::lerp(values[index], values[std::min(index + 1, m_count - 1)],
                                     position - index);
        }
    }
    if (m_count < 3) return;

    const auto [fundamental, confidence] = harmonicEvidence(power);
    Band goal;
    goal.fill(1);
    for (int bin = 1; bin < ControlledBins; ++bin) {
        const float hz = BinHz * bin;
        const float distance = hz - fundamental * std::max(1.0f, std::round(hz / fundamental));
        const float width = 14 + 0.012f * hz;
        const float protection = confidence * std::exp(-0.5f * distance * distance / (width * width));
        const float observed = std::max(m_smoothed[bin], 0.72f * instant[bin]);
        const float minimum = m_minGain[bin];
        goal[bin] = std::max(std::sqrt(std::max(minimum * minimum,
            1.0f - 1.90f * m_floor[bin] / (observed + 1.e-24f))),
            std::lerp(minimum, 1.0f, 0.90f * protection));
    }
    for (int bin = 1; bin < ControlledBins; ++bin) {
        const float next = 0.74f * goal[bin] + 0.13f *
            (goal[bin - 1] + (bin + 1 < ControlledBins ? goal[bin + 1] : 1.0f));
        // Limit syllable-to-syllable gain excursions around a slowly moving background estimate.
        m_anchor[bin] = std::lerp(m_anchor[bin], next, 0.032f);
        const float limited = std::clamp(next, 0.90f * m_anchor[bin],
                                         std::min(1.0f, 1.18f * m_anchor[bin]));
        const float base = std::lerp(m_anchor[bin], limited, 0.24f);
        const float target = std::lerp(base, 1.0f, 0.50f * targetPresence);
        m_gain[bin] = std::lerp(m_gain[bin], target, target > m_gain[bin] ? 0.72f : 0.23f);
        spectrum[bin] *= m_gain[bin];
    }
}

} // namespace MicArray
