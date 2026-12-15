#pragma once

#include <array>
#include <complex>
#include <span>

namespace MicArray {

// Low-frequency postfilter for the 48 kHz, 4096-point live directional spectrum.
class LiveBackgroundSuppressor
{
public:
    LiveBackgroundSuppressor();
    void reset();
    void process(std::span<std::complex<float>> spectrum, float targetPresence = 0);

private:
    static constexpr int ControlledBins = 64;
    static constexpr int HistoryBlocks = 16;
    using Band = std::array<float, ControlledBins>;
    Band m_anchor{}, m_minGain{}, m_gain{}, m_smoothed{}, m_blockMin{}, m_floor{};
    std::array<Band, HistoryBlocks> m_history{};
    int m_blockHop = 0;
    int m_write = 0;
    int m_count = 0;
};

} // namespace MicArray
