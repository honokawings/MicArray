#include "media/livedirectionalbeamformer.h"
#include "media/livespeechpostfilter.h"

#include "analysis/arraygeometry.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <memory>

namespace MicArray {
namespace {
using C = std::complex<float>;
inline C product(C a, C b)
{
    return {a.real() * b.real() - a.imag() * b.imag(), a.imag() * b.real() + a.real() * b.imag()};
}
inline C conjugateProduct(C a, C b)
{
    return {a.real() * b.real() + a.imag() * b.imag(), a.real() * b.imag() - a.imag() * b.real()};
}
// Estimate the dominant direction from speech-band snapshots before applying adaptive weights.
constexpr int FirstProbe = 48;
constexpr int ProbeStep = 9;
constexpr int ProbeCount = 20;
constexpr int Directions = 13 * 9;
using ProbeBank = std::array<std::array<std::array<C, 48>, Directions>, ProbeCount>;

const ProbeBank &probeBank()
{
    static const auto bank = [] {
        auto result = std::make_unique<ProbeBank>();
        const auto geometry = createDefaultArrayGeometry();
        int index = 0;
        for (int az = -72; az <= 72; az += 12) {
            for (int el = -60; el <= 60; el += 15, ++index) {
                const auto u = directionFromAngles(az, el);
                for (int ch = 0; ch < 48; ++ch) {
                    const auto &mic = geometry[ch];
                    const double tau = (mic.xMeters * u.x() + mic.yMeters * u.y()
                                         + mic.zMeters * u.z()) / BeamSoundSpeedMetresPerSecond;
                    for (int k = 0; k < ProbeCount; ++k) {
                        const double hz = (FirstProbe + k * ProbeStep) * (48000.0 / 4096);
                        (*result)[k][index][ch] = std::polar(.25f, float(2 * std::numbers::pi * hz * tau));
                    }
                }
            }
        }
        return result;
    }();
    return *bank;
}

constexpr int rowStart(int i) { return i * (i + 1) / 2; }
}

void LiveDirectionalBeamformer::configure(int firstBin, int lastBin)
{
    if (lastBin >= firstBin) (void)probeBank();
    m_first = firstBin;
    m_bands.resize(lastBin >= firstBin ? lastBin - firstBin + 1 : 0);
    m_markers = {};
    updateSteering();
    reset();
}

bool LiveDirectionalBeamformer::setDirection(double azimuth, double elevation)
{
    if (!std::isfinite(azimuth) || !std::isfinite(elevation)
        || (m_azimuth == azimuth && m_elevation == elevation)) {
        return false;
    }
    m_azimuth = azimuth;
    m_elevation = elevation;
    updateSteering();
    for (int i = 0; i < 2; ++i) {
        auto &marker = m_markers[i];
        if (!marker.valid) continue;
        marker.valid = false;
        focusSide(i, marker.azimuth, marker.elevation, marker.strength);
    }
    // Old spatial and delay statistics refer to a different coordinate system.
    // Keep the overlap-add and the playback level continuous through the change.
    const float gain = m_gain, envelope = m_envelope;
    reset();
    m_gain = gain;
    m_envelope = envelope;
    return true;
}

void LiveDirectionalBeamformer::updateSteering()
{
    if (m_bands.empty()) return;
    // Keep spatial selectivity at low frequencies, regularize more above the speech fundamentals.
    for (size_t i = 0; i < m_bands.size(); ++i) {
        const float position = std::clamp((float(m_first + i) - 40.f) / 120.f, 0.f, 1.f);
        m_bands[i].loadingFraction = std::lerp(.00035f, .016f, position);
    }
    const auto geometry = createDefaultArrayGeometry();
    const auto direction = directionFromAngles(m_azimuth, m_elevation);
    for (int ch = 0; ch < geometry.size(); ++ch) {
        const auto &mic = geometry[ch];
        const double tau = (mic.xMeters * direction.x() + mic.yMeters * direction.y()
                            + mic.zMeters * direction.z()) / BeamSoundSpeedMetresPerSecond;
        const double radiansPerBin = 2 * std::numbers::pi * SampleRate * tau / FftSize;
        for (size_t i = 0; i < m_bands.size(); ++i) {
            m_bands[i].steer[ch] = std::polar(0.25f, static_cast<float>((m_first + i) * radiansPerBin));
        }
    }
}

void LiveDirectionalBeamformer::reset()
{
    for (Band &band : m_bands) {
        band.covariance.fill({});
        band.weights.fill({});
        std::fill_n(band.weights.begin(), Groups, 1.0f / Groups);
        band.past = {};
        band.pastOffAxis = {};
        band.sidePast = {};
        band.recentOutput = band.recentArray = 0.f;
        band.targetCross.fill({});
        band.targetEvidence = band.targetPower = 0.f;
    }
    m_directionScores.fill(0.f);
    m_interferenceDirection = -1;
    m_targetDirectionScore = 0.0f;
    m_interference = 0.0f;
    m_targetBlend = 0.0f;
    m_gain = 1.0f;
    m_envelope = 0.0f;
}

void LiveDirectionalBeamformer::setInterferenceDirection(int index)
{
    m_interferenceDirection = index;
    const auto u = directionFromAngles(-72 + index / ElevationDirections * 12,
                                       -60 + index % ElevationDirections * 15);
    const auto geometry = createDefaultArrayGeometry();
    for (size_t i = 0; i < m_bands.size(); ++i) {
        Band &band = m_bands[i];
        const double scale = 2 * std::numbers::pi * (m_first + i) * (double(SampleRate) / FftSize)
            / BeamSoundSpeedMetresPerSecond;
        // Remove the nominal A response from the independent directional observation.
        band.targetLeak = {};
        for (int ch = 0; ch < 48; ++ch) {
            const auto &mic = geometry[ch];
            const double phase = scale * (mic.xMeters * u.x() + mic.yMeters * u.y());
            band.offAxisSteer[ch] = std::polar(1.0f / 48, static_cast<float>(phase));
            band.targetLeak += 4.f * conjugateProduct(band.steer[ch], band.offAxisSteer[ch]);
        }
        band.pastOffAxis = {};
        clearBasis(band, SpatialDimensions);
    }
}

void LiveDirectionalBeamformer::setClarity(bool enabled)
{
    if (enabled == m_clarity) return;
    m_clarity = enabled;
    m_markers = {};
    // The temporal bases differ. Keep the playback envelope, but never reuse incompatible weights.
    const float gain = m_gain, envelope = m_envelope;
    reset();
    m_gain = gain;
    m_envelope = envelope;
}

void LiveDirectionalBeamformer::clearBasis(Band &band, int first)
{
    // Covariance is stored as a packed lower triangle. Leave the other directions warm.
    for (int j = first; j < first + MarkerDimensions; ++j) {
        band.weights[j] = {};
        std::fill_n(band.covariance.begin() + rowStart(j), j + 1, C{});
        for (int i = j + 1; i < Dimensions; ++i) band.covariance[rowStart(i) + j] = {};
    }
}

void LiveDirectionalBeamformer::focusSide(int side, double azimuth, double elevation, float strength)
{
    if (!m_clarity || side < 0 || side >= 2) return;
    if (!std::isfinite(azimuth) || !std::isfinite(elevation) || !std::isfinite(strength)) {
        azimuth = elevation = strength = 0;
    }
    strength = std::clamp(strength, 0.f, 2.f);
    auto &marker = m_markers[side];
    if (marker.valid && marker.azimuth == azimuth && marker.elevation == elevation) {
        // The basis is independent of the slider. Retain covariance, the
        // causal delay taps and the current weights during a continuous drag.
        if ((marker.strength > 0.f) == (strength > 0.f)) {
            marker.strength = strength;
            return;
        }
    }
    marker = {azimuth, elevation, strength, true};
    const auto u = directionFromAngles(azimuth, elevation);
    const auto geometry = createDefaultArrayGeometry();
    for (size_t i = 0; i < m_bands.size(); ++i) {
        Band &band = m_bands[i];
        const double scale = 2 * std::numbers::pi * (m_first + i) * (double(SampleRate) / FftSize)
            / BeamSoundSpeedMetresPerSecond;
        band.projection[side] = {};
        for (int ch = 0; ch < 48; ++ch) {
            const auto &mic = geometry[ch];
            const double phase = scale * (mic.xMeters * u.x() + mic.yMeters * u.y() + mic.zMeters * u.z());
            band.side[side][ch] = std::polar(1.f / 48.f, static_cast<float>(phase));
            band.projection[side] += 4.f * conjugateProduct(band.steer[ch], band.side[side][ch]);
        }
        band.sidePast[side] = {};
        clearBasis(band, AutomaticDimensions + MarkerDimensions * side);
    }
}

void LiveDirectionalBeamformer::solve(Band &band, float deepRejection)
{
    const int count = m_clarity ? Dimensions : AutomaticDimensions;
    std::array<C, MatrixSize> lower;
    std::copy_n(band.covariance.begin(), rowStart(count), lower.begin());
    float trace = 0.0f;
    for (int i = 0; i < count; ++i) trace += lower[rowStart(i) + i].real();
    // Keep normalized marker observations. Scaling a marker by g in the
    // loaded solve is equivalent to loading its unscaled taps by 1/g^2.
    // The trace still corresponds to the scaled observations. Zero taps
    // are cleared in focusSide and excluded from the observations.
    std::array<float, 2> scaleSquared{};
    if (m_clarity) {
        for (int j = 0; j < 2; ++j) {
            const float g = m_markers[j].strength;
            if (g <= 0.f) continue;
            scaleSquared[j] = std::max(1.e-8f, g*g);
            const int start = AutomaticDimensions + j * MarkerDimensions;
            for (int i = start; i < start + MarkerDimensions; ++i)
                trace += (scaleSquared[j] - 1.f) * lower[rowStart(i)+i].real();
        }
    }
    if (!(trace > 1.e-13f)) return;
    const float loading = std::max(1.e-14f, trace * ((m_clarity ? band.loadingFraction : .004f) / count));
    for (int j = 0; j < 2; ++j) {
        if (scaleSquared[j] <= 0.f) continue;
        const int start = AutomaticDimensions + j * MarkerDimensions;
        const float extra = loading * (1.f / scaleSquared[j] - 1.f);
        for (int i = start; i < start + MarkerDimensions; ++i)
            lower[rowStart(i)+i] += extra;
    }
    std::array<float, Dimensions> inverseDiagonal;
    for (int i = 0; i < count; ++i) {
        C *row = lower.data() + rowStart(i);
        for (int j = 0; j < i; ++j) {
            C value = row[j];
            const C *other = lower.data() + rowStart(j);
            for (int k = 0; k < j; ++k) value -= conjugateProduct(other[k], row[k]);
            row[j] = value * inverseDiagonal[j];
        }
        float diagonal = row[i].real() + loading;
        for (int k = 0; k < i; ++k) diagonal -= std::norm(row[k]);
        if (!(diagonal > 0) || !std::isfinite(diagonal)) return;
        inverseDiagonal[i] = 1.0f / std::sqrt(diagonal);
    }

    // Blend the measured relative transfer with the nominal steering vector.
    // When evidence is absent, keep the original unity response. The lower
    // triangle stores conj(x_i)*x_j, hence the conjugated right-hand side.
    std::array<C, Groups> target{};
    const float scale = .65f * (1.f - deepRejection) * band.targetEvidence
        / ((band.targetEvidence + 8.f) * (band.targetPower + 1.e-12f));
    for (int i = 0; i < Groups; ++i) target[i] = C(1.f) + scale * band.targetCross[i];
    std::array<C, Dimensions> v;
    for (int i = 0; i < count; ++i) {
        C value = i < Groups ? std::conj(target[i]) : C{};
        for (int j = 0; j < i; ++j) value -= product(lower[rowStart(i) + j], v[j]);
        v[i] = value * inverseDiagonal[i];
    }
    for (int i = count - 1; i >= 0; --i) {
        C value = v[i];
        for (int j = i + 1; j < count; ++j) value -= conjugateProduct(lower[rowStart(j) + i], v[j]);
        v[i] = value * inverseDiagonal[i];
    }
    float response = 0.0f;
    for (int i = 0; i < Groups; ++i) response += (v[i] * target[i]).real();
    if (!(response > 0) || !std::isfinite(response)) return;
    for (int i = 0; i < count; ++i) {
        band.weights[i] = band.weights[i] * 0.30f + v[i] * (0.70f / response);
    }
}

std::complex<float> LiveDirectionalBeamformer::process(int bin, const Complex *input, int hopPhase,
                                                       LiveSpeechPostfilter *postfilter, float selected, Complex *commonLevel,
                                                       float deepRejection)
{
    Band &band = m_bands[bin - m_first];
    std::array<C, Dimensions> x{};
    C mean{};
    for (int row = 0; row < 6; ++row) {
        for (int col = 0; col < 8; ++col) {
            const int ch = row * 8 + col;
            x[(row / 2) * 4 + col / 2] += product(input[ch], band.steer[ch]);
        }
    }
    for (int i = 0; i < Groups; ++i) mean += x[i];
    mean /= Groups;
    const int slot = hopPhase % 6;
    for (int i = 1; i < Groups; ++i) {
        x[Groups + i - 1] = band.past[(slot + (m_clarity ? 5 : 4)) % 6][i-1];
        x[2 * Groups + i - 2] = band.past[(slot + (m_clarity ? 3 : 1)) % 6][i-1];
        band.past[slot][i-1] = x[i] - mean;
    }
    if (m_interferenceDirection >= 0) {
        C reference{};
        for (int ch = 0; ch < 48; ++ch) reference += product(input[ch], band.offAxisSteer[ch]);
        reference -= product(band.targetLeak, mean);
        x[SpatialDimensions] = reference;
        x[SpatialDimensions + 1] = band.pastOffAxis[(slot + 5) % 6];
        x[SpatialDimensions + 2] = band.pastOffAxis[(slot + 3) % 6];
        x[SpatialDimensions + 3] = band.pastOffAxis[slot];
        band.pastOffAxis[slot] = reference;
    }
    if (m_clarity) {
        for (int j = 0; j < 2; ++j) {
            if (!m_markers[j].valid || m_markers[j].strength == 0.f) continue;
            C blocked{};
            for (int ch = 0; ch < 48; ++ch) blocked += product(input[ch], band.side[j][ch]);
            // The ideal A plane wave is removed before a selected direction can cancel anything.
            blocked -= product(band.projection[j], mean);
            auto &history = band.sidePast[j];
            const int start = AutomaticDimensions + MarkerDimensions * j;
            x[start] = blocked;
            x[start + 1] = history[(slot + 5) % 6];
            x[start + 2] = history[(slot + 3) % 6];
            x[start + 3] = history[slot];
            history[slot] = blocked;
        }
    }
    float arrayPower = 0.f;
    if (postfilter || m_clarity) {
        for (int i = 0; i < Groups; ++i) arrayPower += std::norm(x[i]) / Groups;
    }
    if (postfilter) {
        const bool hasInterferer = m_interferenceDirection >= 0;
        const C other = hasInterferer ? x[SpatialDimensions] : C{};
        // Project out the estimated interferer; ill-conditioned directions naturally have low contrast.
        const C target = hasInterferer
            ? (1.f - std::norm(band.targetLeak)) * mean - std::conj(band.targetLeak) * other : mean;
        postfilter->observe(bin, std::norm(target), std::norm(other), arrayPower);
    }
    if (m_clarity && m_interferenceDirection >= 0 && bin > 17 && bin < 600) {
        // Estimate deviations from the ideal A plane wave using array evidence,
        // before applying either the adaptive weights or the post-filter. Weight
        // by amplitude so a single loud transient cannot dominate the estimate.
        float total = 0.f;
        for (int j = 0; j < 48; ++j) total += std::norm(input[j]);
        total = total / 48.f + 1.e-15f;
        const float power = std::norm(mean);
        const float blocked = std::norm(x[SpatialDimensions]);
        const float onAxis = std::clamp((power / total - .16f) / .25f, 0.f, 1.f);
        const float isolated = std::clamp((.34f - blocked / total) / .22f, 0.f, 1.f);
        const float evidence = onAxis * isolated * std::clamp((bin - 17.f) / 43.f, 0.f, 1.f);
        constexpr float decay = .997f;
        const float scale = evidence / std::sqrt(total);
        band.targetEvidence = band.targetEvidence * decay + evidence;
        band.targetPower = band.targetPower * decay + scale * power;
        for (int j = 0; j < Groups; ++j) {
            band.targetCross[j] = band.targetCross[j] * decay
                + scale * conjugateProduct(mean, x[j] - mean);
        }
    }
    const int count = m_clarity ? Dimensions : AutomaticDimensions;
    C output{};
    for (int i = 0; i < count; ++i) output += product(x[i], band.weights[i]);
    float weight = 1.f;
    if (m_clarity) {
        // Robust covariance: avoid learning a deep null from an isolated burst at A.
        const float power = std::norm(output);
        band.recentOutput += .018f * (power - band.recentOutput);
        band.recentArray += .018f * (arrayPower - band.recentArray);
        constexpr float epsilon = 1.e-16f;
        const float reliability = (band.recentOutput + epsilon) / (power + .10f * band.recentOutput + epsilon);
        const float inputRatio = (band.recentArray + epsilon) / (arrayPower + .06f * band.recentArray + epsilon);
        weight = std::clamp(reliability * std::pow(inputRatio, -.12f), .04f, 10.f);
    }
    // A persistent competitor benefits from a longer covariance average across syllables.
    const float step = 0.0174f - 0.0134f * m_interference;
    for (int i = 0; i < count; ++i) {
        C *row = band.covariance.data() + rowStart(i);
        for (int j = 0; j <= i; ++j) {
            row[j] += (weight * conjugateProduct(x[i], x[j]) - row[j]) * step;
        }
    }
    if (bin % 6 == slot) solve(band, deepRejection);
    // Bound the extra raw-A contribution in a bin where the spatial filter achieved a deep null.
    const float correction = std::abs(mean - output);
    const float limit = std::min(1.f, .30f * std::abs(output) / std::max(correction, 1.e-12f));
    const float risk = std::clamp((m_interference - .10f) / .65f, 0.f, 1.f);
    const float automaticBlend = m_targetBlend * (1.f - risk * (1.f - limit));
    // Keep the common listening reference independent of the selected nuisance.
    if (commonLevel) *commonLevel = output + (mean-output) * automaticBlend;
    float blend = selected >= 1.f ? automaticBlend : std::lerp(1.f, automaticBlend, selected);
    if (m_clarity) {
        // Do not reintroduce a loud competitor into a bin already cleaned by the array.
        const float back = std::min(.70f * (1.f - selected), 2.60f * std::abs(output) / (1.e-12f + correction) + .002f);
        blend = std::lerp(automaticBlend, 1.f, std::max(0.f, back));
    }
    return output + (mean - output) * blend;
}

void LiveDirectionalBeamformer::updateTargetPresence(const Complex *spectra)
{
    if (m_first > FirstProbe || m_first + static_cast<int>(m_bands.size())
        <= FirstProbe + (ProbeCount - 1) * ProbeStep) {
        return;
    }
    static_assert(DirectionCount == Directions);
    const auto &bank = probeBank();
    std::array<float, Directions + 1> scores{};
    for (int k = 0; k < ProbeCount; ++k) {
        const int bin = FirstProbe + k * ProbeStep;
        const auto *snapshot = spectra + bin * 48;
        std::array<float, Directions + 1> power;
        float largest = 1.e-16f;
        for (int d = 0; d <= Directions; ++d) {
            const auto &steer = d == Directions ? m_bands[bin - m_first].steer : bank[k][d];
            Complex beam{};
            for (int ch = 0; ch < 48; ++ch) beam += product(steer[ch], snapshot[ch]);
            power[d] = std::norm(beam);
            largest = std::max(largest, power[d]);
        }
        for (int d = 0; d <= Directions; ++d) scores[d] += power[d] / largest;
    }
    const float best = *std::max_element(scores.begin(), scores.end());
    const float ratio = scores.back() / std::max(best, 1.e-6f);
    for (int d = 0; d < Directions; ++d) {
        m_directionScores[d] += .045f * (scores[d] - m_directionScores[d]);
    }
    const int direction = static_cast<int>(std::max_element(m_directionScores.begin(), m_directionScores.end())
                                - m_directionScores.begin());
    m_targetDirectionScore += .045f * (scores.back() - m_targetDirectionScore);
    const float persistentRatio = m_targetDirectionScore / std::max(1.e-6f, m_directionScores[direction]);
    const float persistentEvidence = std::clamp((.82f - persistentRatio) / .28f, 0.f, 1.f);
    if (persistentEvidence > .5f && ratio < .45f && m_directionScores[direction] > 4.f
        && (m_interferenceDirection < 0 || m_directionScores[direction] >
                1.22f * m_directionScores[m_interferenceDirection])) {
        setInterferenceDirection(direction);
    }
    // Require persistent off-axis evidence before limiting the return to unfiltered A.
    const float offAxis = persistentEvidence * std::clamp((.56f - ratio) / .26f, 0.f, 1.f);
    m_interference += (offAxis > m_interference ? .24f : .0055f) * (offAxis - m_interference);
    const float target = std::clamp((ratio - .54f) / .32f, 0.f, 1.f);
    // Fast opening protects syllable onsets; gradual closing avoids chopping word endings.
    const float speed = target > m_targetBlend ? .65f : .14f;
    m_targetBlend += speed * (target - m_targetBlend);
}

void LiveDirectionalBeamformer::level(float *samples, int count, const float *reference)
{
    if (!count) return;
    float sum = 0, peak = 0;
    for (int i = 0; i < count; ++i) {
        sum += reference[i] * reference[i];
        peak = std::max({peak, std::abs(reference[i]), std::abs(samples[i])});
    }
    const float rms = std::sqrt(sum / count);
    const float seconds = float(count) / SampleRate;
    const float envelopeTime = rms > m_envelope ? 0.16f : 2.0f;
    m_envelope += (rms - m_envelope) * -std::expm1(-seconds / envelopeTime);
    // Bounded listening gain. Avoid learning a new level in digital silence.
    const float desired = m_envelope > 1.e-6f
        ? std::clamp(0.055f / m_envelope, 0.2f, 630.0f) : m_gain;
    const float ceiling = 0.89f / std::max(peak, 1.e-9f);
    const float end = std::min(ceiling, m_gain + (desired - m_gain)
        * -std::expm1(-seconds / (desired < m_gain ? 0.12f : 0.65f)));
    const float start = std::min(m_gain, ceiling);
    for (int i = 0; i < count; ++i) samples[i] *= start + (end - start) * (i + 1) / count;
    m_gain = end;
}
} // namespace MicArray
