#pragma once

#include <array>
#include <complex>
#include <vector>

namespace MicArray {

class LiveSpeechPostfilter;

// Input spectra use the physical channel order from createDefaultArrayGeometry().
class LiveDirectionalBeamformer
{
public:
    static constexpr int FftSize = 4096;
    static constexpr int SampleRate = 48000;
    void configure(int firstBin, int lastBin);
    bool setDirection(double azimuth, double elevation);
    void reset();
    void setClarity(bool enabled);
    void focusSide(int side, double azimuth, double elevation, float strength);
    std::complex<float> process(int bin, const std::complex<float> *input, int hopPhase,
                                LiveSpeechPostfilter *postfilter = nullptr, float selected = 1.f,
                                std::complex<float> *commonLevel = nullptr,
                                float deepRejection = 0.f);
    float targetPresence() const { return m_targetBlend * (1.0f - m_interference); }
    void level(float *samples, int count, const float *reference);
    void updateTargetPresence(const std::complex<float> *spectra);

private:
    using Complex = std::complex<float>;
    static constexpr int Groups = 12;
    static constexpr int AzimuthDirections = 13;
    static constexpr int ElevationDirections = 9;
    static constexpr int DirectionCount = AzimuthDirections * ElevationDirections;
    // Past differences contain no ideal on-axis input. Omit one redundant difference per lag.
    static constexpr int SpatialDimensions = Groups + 2 * (Groups - 1);
    static constexpr int AutomaticDimensions = SpatialDimensions + 4;
    // One A-blocked observation per marker plus three snapshots of its recent history.
    static constexpr int MarkerDimensions = 4;
    static constexpr int Dimensions = AutomaticDimensions + 2 * MarkerDimensions;
    static constexpr int MatrixSize = Dimensions * (Dimensions + 1) / 2;
    struct Band {
        std::array<Complex, 48> steer;
        std::array<Complex, 48> offAxisSteer;
        std::array<std::array<Complex, 48>, 2> side{};
        std::array<Complex, 2> projection{};
        std::array<std::array<Complex, 6>, 2> sidePast{};
        float recentOutput = 0.f, recentArray = 0.f;
        // A-relative group transfer learned only on directional arrivals.
        std::array<Complex, Groups> targetCross{};
        float targetEvidence = 0.f, targetPower = 0.f;
        float loadingFraction = 0.004f;
        Complex targetLeak{};
        std::array<Complex, 6> pastOffAxis{};
        std::array<Complex, MatrixSize> covariance;
        std::array<Complex, Dimensions> weights;
        std::array<std::array<Complex, Groups - 1>, 6> past;
    };
    void solve(Band &band, float deepRejection);
    static void clearBasis(Band &band, int first);
    bool m_clarity = false;
    struct Marker {
        double azimuth = 0, elevation = 0;
        float strength = 0.f;
        bool valid = false;
    };
    std::array<Marker, 2> m_markers{};
    void updateSteering();
    void setInterferenceDirection(int index);
    std::vector<Band> m_bands;
    int m_first = 0;
    double m_azimuth = 0.0;
    double m_elevation = 0.0;
    std::array<float, DirectionCount> m_directionScores{};
    int m_interferenceDirection = -1;
    float m_targetDirectionScore = 0.0f;
    float m_interference = 0.0f;
    float m_targetBlend = 0.0f;
    float m_gain = 1.0f;
    float m_envelope = 0.0f;
};
} // namespace MicArray
