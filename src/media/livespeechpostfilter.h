#pragma once

#include <array>
#include <complex>
#include <cstdint>
#include <span>

namespace MicArray {

// Uses the existing 48 kHz / 4096-point directional spectrum, one update per 1024 samples.
class LiveSpeechPostfilter
{
public:
    LiveSpeechPostfilter();
    void reset();
    void setEnhanced(bool enabled);
    void observe(int bin, float target, float interferer, float arrayPower);
    void apply(std::span<std::complex<float>> spectrum);

private:
    static constexpr int Bins = 701;
    static constexpr int Bands = 68;
    using BandValues = std::array<float, Bands>;

    struct Floor {
        std::array<float, 20> minima{};
        float current = 0, estimate = 0;
        float update(float power, std::int64_t frame);
    };
    struct Observation { float output = 0, target = 0, other = 0, array = 0; };
    struct BandState {
        Floor floor;
        Observation smooth;
        float averageTransfer = 0, averageContrast = 0, gainDb = 0;
    };
    struct BinState {
        Floor floor;
        float smooth = 0, stationaryGain = 1;
    };
    struct Mapping { int lo, hi; float upper; };

    std::array<Mapping, Bins> m_map{};
    BandValues m_bandWeight{}, m_hz{};
    std::array<Observation, Bins> m_observed{};
    std::array<BandState, Bands> m_bands{};
    std::array<BinState, Bins> m_bins{};
    // Negative selects the unchanged legacy postfilter.
    float m_competitor = -1.f;
    std::int64_t m_frame = 0;
    float m_speechHold = 0, m_makeupDb = 0;
};

} // namespace MicArray
