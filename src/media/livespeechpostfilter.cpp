#include "media/livespeechpostfilter.h"

#include <algorithm>
#include <cmath>

namespace MicArray {
namespace {
constexpr float BinHz = 48000.0f / 4096;
constexpr float Epsilon = 1.e-20f;
float unit(float v) { return std::clamp(v, 0.0f, 1.0f); }
float ratioDb(float a, float b) { return 10.f * std::log10((a + Epsilon) / (b + Epsilon)); }
float amplitude(float db) { return std::pow(10.f, db * 0.05f); }

// Scratch storage belongs to the caller; no heap allocation in the audio thread.
float quantile(std::span<float> values, float fraction)
{
    const float position = fraction * (values.size() - 1);
    const auto i = static_cast<size_t>(position);
    auto it = values.begin() + i;
    std::nth_element(values.begin(), it, values.end());
    const float lower = *it;
    if (i + 1 == values.size() || position == i) return lower;
    return std::lerp(lower, *std::min_element(it + 1, values.end()), position - i);
}
}

float LiveSpeechPostfilter::Floor::update(float power, std::int64_t frame)
{
    if (frame == 0) estimate = power;
    current = frame % 6 == 0 ? power : std::min(current, power);
    if (frame % 6 == 5) {
        minima[(frame / 6) % minima.size()] = current;
        auto sorted = minima;
        const auto count = std::min<std::int64_t>(minima.size(), frame / 6 + 1);
        estimate = quantile(std::span(sorted).first(count), 0.45f);
    }
    return std::max(estimate, Epsilon);
}

LiveSpeechPostfilter::LiveSpeechPostfilter()
{
    for (int b = 0; b < Bands; ++b)
        m_hz[b] = b < 22 ? 100.f + 45.f * b : 1075.f * std::pow(8240.f / 1075.f, (b - 22) / 45.f);
    for (int k = 0; k < Bins; ++k) {
        const float hz = k * BinHz;
        const int hi = std::clamp(int(std::lower_bound(m_hz.begin(), m_hz.end(), hz) - m_hz.begin()), 1, Bands - 1);
        const float upper = unit((hz - m_hz[hi - 1]) / (m_hz[hi] - m_hz[hi - 1]));
        m_map[k] = {hi - 1, hi, upper};
        m_bandWeight[hi - 1] += 1 - upper;
        m_bandWeight[hi] += upper;
    }
}

void LiveSpeechPostfilter::setEnhanced(bool enabled)
{
    if (enabled != (m_competitor >= 0)) m_competitor = enabled ? 0.f : -1.f;
}

void LiveSpeechPostfilter::reset()
{
    m_bins.fill({});
    m_bands.fill({});
    m_observed.fill({});
    m_speechHold = m_makeupDb = 0;
    if (m_competitor >= 0) m_competitor = 0;
    m_frame = 0;
}

void LiveSpeechPostfilter::observe(int bin, float target, float interferer, float arrayPower)
{
    if (bin >= 0 && bin < Bins) m_observed[bin] = {0, target, interferer, arrayPower};
}

void LiveSpeechPostfilter::apply(std::span<std::complex<float>> spectrum)
{
    if (spectrum.size() < Bins) return;
    std::array<Observation, Bands> obs{};
    std::array<float, Bins> power{}, noiseGain{}, gains{};
    BandValues rawMask{}, presence{}, floorSnr{}, steeringDb{}, stationary{};
    for (int k = 0; k < Bins; ++k) {
        power[k] = std::norm(spectrum[k]);
        const auto [lo, hi, t] = m_map[k];
        const auto x = m_observed[k];
        const auto add = [&](int b, float v) {
            obs[b].output += v * power[k]; obs[b].target += v * x.target;
            obs[b].other += v * x.other; obs[b].array += v * x.array;
        };
        add(lo, 1 - t); add(hi, t);
    }
    BandValues speechEvidence{}, speechSupport{};
    size_t evidenceCount = 0, supportCount = 0;
    for (int b = 0; b < Bands; ++b) {
        auto &state = m_bands[b];
        auto &z = state.smooth;
        const float weight = 1 / m_bandWeight[b];
        const float a = m_frame ? .49f : 1.f;
        z.output = std::lerp(z.output, obs[b].output * weight, m_frame ? .52f : 1.f);
        z.target = std::lerp(z.target, obs[b].target * weight, a);
        z.other = std::lerp(z.other, obs[b].other * weight, a);
        z.array = std::lerp(z.array, obs[b].array * weight, a);
        const float transfer = ratioDb(z.output, z.array);
        const float contrast = ratioDb(z.target, std::max(z.other, z.array * .04f));
        state.averageTransfer = std::lerp(state.averageTransfer, transfer, m_frame ? .014f : 1.f);
        state.averageContrast = std::lerp(state.averageContrast, contrast, m_frame ? .014f : 1.f);
        const float offset = transfer - state.averageTransfer;
        const float directionalChange = contrast - state.averageContrast;
        floorSnr[b] = ratioDb(z.output, state.floor.update(z.output, m_frame));
        const float departure = std::clamp(offset, -15.f, 15.f);
        const float contrastTerm = std::clamp(directionalChange, -10.f, 10.f);
        presence[b] = .37f * std::clamp(transfer + 14, -15.f, 14.f) + .63f * departure
                    + .20f * contrastTerm + .44f * std::clamp(floorSnr[b] - 1, -5.f, 11.f);
        if (m_hz[b] >= 350 && m_hz[b] < 3600) speechEvidence[evidenceCount++] = presence[b];
        if (m_hz[b] > 320 && m_hz[b] < 3500)
            speechSupport[supportCount++] = .5f * std::clamp(transfer + 15, -15.f, 14.f)
                + .72f * std::clamp(offset, -12.f, 12.f) + .16f * contrastTerm;
    }
    const float context = quantile(std::span(speechEvidence).first(evidenceCount), .70f);
    const float support = unit((quantile(std::span(speechSupport).first(supportCount), .74f) + 2.6f) / 6.5f);
    m_speechHold = std::lerp(m_speechHold, support, support > m_speechHold ? .55f : .065f);
    for (int b = 0; b < Bands; ++b) {
        const float v = unit(.5f + (.86f * presence[b] + .14f * context - 1.f) / 12.f);
        rawMask[b] = -17.f * (1 - v*v*(3 - 2*v));
    }
    for (int b = 0; b < Bands; ++b) {
        const float db = .74f * rawMask[b] + .13f * (rawMask[std::max(0, b-1)] + rawMask[std::min(Bands-1, b+1)]);
        float &gain = m_bands[b].gainDb;
        if (m_frame >= 16) gain = std::lerp(gain, db, db > gain ? .80f : .18f);
        steeringDb[b] = gain;
    }

    // Narrow-bin floor suppresses broadband hiss even while other bands carry a vowel.
    for (int k = 0; k < Bins; ++k) {
        const float value = .64f*power[k] + .18f*(power[std::max(0,k-1)] + power[std::min(Bins-1,k+1)]);
        auto &bin = m_bins[k];
        bin.smooth = std::lerp(bin.smooth, value, m_frame ? .45f : 1.f);
        const float noise = bin.floor.update(bin.smooth, m_frame);
        noiseGain[k] = std::sqrt(std::max(.45f*.45f, 1 - 1.60f * noise / std::max({Epsilon, bin.smooth, .80f*value})));
        const auto [lo, hi, t] = m_map[k];
        stationary[lo] += (1-t) * noiseGain[k] / m_bandWeight[lo];
        stationary[hi] += t * noiseGain[k] / m_bandWeight[hi];
    }
    std::array<float, Bins> voiceGains{};
    size_t voiceCount = 0;
    for (int k = 0; k < Bins; ++k) {
        const auto [lo, hi, t] = m_map[k];
        float &g = m_bins[k].stationaryGain;
        const float goal = .65f*noiseGain[k] + .35f*std::lerp(stationary[lo], stationary[hi], t);
        if (m_frame >= 25) g = std::lerp(g, goal, goal > g ? .70f : .22f);
        const float directional = amplitude(std::lerp(steeringDb[lo], steeringDb[hi], t));
        gains[k] = std::max(.12f + .15f*m_speechHold, (.17f + .83f*directional) * g);
        if (k*BinHz > 320 && k*BinHz < 3800) voiceGains[voiceCount++] = gains[k];
    }
    const float cut = -20.f * std::log10(quantile(std::span(voiceGains).first(voiceCount), .64f));
    const float target = 1.2f + m_speechHold * std::clamp(.85f*cut, 0.f, 7.5f);
    m_makeupDb = std::lerp(m_makeupDb, target, target > m_makeupDb ? .28f : .10f);
    const float makeup = amplitude(m_makeupDb);
    // A loud off-axis voice can clear the noise floor, especially in the
    // low bands where the array has little directional discrimination.
    // Compare target-blocked and interferer-blocked energy in the speech
    // band before changing the balance. No blocker means no correction.
    BandValues correctionDb{};
    if (m_competitor >= 0) {
        float targetPower = 0.f, otherPower = 0.f;
        BandValues local{};
        for (int b = 0; b < Bands; ++b) {
            const auto &z = m_bands[b].smooth;
            const float hz = m_hz[b];
            if (hz >= 550.f && hz <= 3000.f) {
                targetPower += z.target * m_bandWeight[b];
                otherPower += z.other * m_bandWeight[b];
            }
            const float weak = unit((-6.f - ratioDb(z.target, z.array)) / 13.f);
            const float aligned = unit((ratioDb(z.target, z.other) + 3.f) / 10.f);
            const float body = unit((800.f - hz) / 450.f);
            const float presenceBand = unit((hz - 350.f) / 750.f) * unit((5000.f - hz) / 2200.f);
            local[b] = 1.8f + 2.4f*presenceBand - 3.4f*body - 4.7f*weak + 1.5f*aligned;
        }
        const float competition = unit((ratioDb(otherPower, targetPower) - 2.5f) / 8.f);
        m_competitor = std::lerp(m_competitor, competition, competition > m_competitor ? .15f : .043f);
        for (int b = 0; b < Bands; ++b) {
            correctionDb[b] = .56f*local[b]
                + .22f*(local[std::max(0,b-1)] + local[std::min(Bands-1,b+1)]);
        }
    }

    for (int k = 0; k < Bins; ++k) {
        const auto [lo, hi, t] = m_map[k];
        const float hz = k * BinHz;
        const float voice = unit((hz - 200)/250) * unit((5500 - hz)/1900);
        const float edge = std::max(unit((230 - hz)/130), unit((hz - 3600)/2100));
        const float steady = std::lerp(unit((4-floorSnr[lo])/5), unit((4-floorSnr[hi])/5), t);
        float total = std::max(.26f+.34f*voice, gains[k]*makeup) * amplitude(-3.5f*steady*edge);
        if (m_competitor > 0.f) {
            const float balance = std::lerp(correctionDb[lo], correctionDb[hi], t);
            // Soften gain swings instead of cascading a second strong mask.
            const float adjustment = std::clamp(balance - 0.42f * ratioDb(total*total,1.f), -6.0f, 4.0f);
            total *= amplitude(m_competitor * adjustment);
        }
        spectrum[k] *= total;
    }
    ++m_frame;
}
} // namespace MicArray
