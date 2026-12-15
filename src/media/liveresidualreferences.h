#pragma once

#include "media/noisereductiontypes.h"

#include <array>
#include <complex>
#include <deque>
#include <span>
#include <vector>

namespace MicArray {

// Reference evidence is measured against the current MPDR output. Apply one
// bounded gain after speech cleanup so coincident references cannot add in dB.
class LiveResidualReferences
{
public:
    using Complex = std::complex<float>;
    static constexpr int Bins = 701;
    LiveResidualReferences();
    void configure(ContinuousDirectionTarget a, ContinuousDirectionTarget b1,
                   ContinuousDirectionTarget b2, double coefficient1, double coefficient2);
    void setVoiceBalance(int trebleSofteningPercent, int vowelRecoveryPercent);
    void reset();
    void clearExternal();
    void setEnhancedUsb(bool enabled)
    {
        if (enabled != m_enhancedUsb) {
            clearExternal();
            m_balance = {};
            if (enabled && m_images.empty()) m_images.resize(Bins);
            m_enhancedUsb = enabled;
        }
    }
    void externalFrame(std::span<const Complex> spectrum, float rms);
    void beginFrame();
    void observe(int bin, const Complex *channels, Complex residual);
    void apply(std::span<Complex> output);
    float selectedFraction(int bin, bool manual = false) const;
    bool receiving() const { return m_age <= 4; }
    float deepRejection() const;
    float marginalDb() const { return m_marginalDb; }
    static float overlap(ContinuousDirectionTarget a, ContinuousDirectionTarget b);
    std::array<float, 3> coverage() const { return m_coverage; }
    float inputDbfs() const { return m_inputDb; }

private:
    static constexpr int History = 7;
    struct Fit {
        Complex cross{};
        float x = 0, y = 0;
        float update(Complex ref, Complex residual);
    };
    using Snapshot = std::array<Complex, 48>;
    struct ReferenceImage {
        std::array<Snapshot, History> frames{};
        Snapshot response{};
        float arrayPower = 0, usbPower = 0;
    };
    struct Selection {
        bool observed = false;
        float powerMean = 0, prominence = 0, toneDb = 0;
        std::array<float, 3> occupied{};
        float target = 0, transfer = 0, external = 0, independent = 0;
        float interference = 0, recovery = 0, directArrival = 0;
        float lossDb = 0, gainDb = 0, leakageDb = -16.f;
    };
    struct Bin {
        Selection selection;
        std::array<std::array<Complex,48>,3> steer{};
        std::array<Complex,2> targetLeak{};
        std::array<Fit,2> arrayFit{}, delayedFit{}, lagFit{};
        std::array<Complex,2> previousSide{};
        std::array<float,2> markedShare{}, targetShare{}, leakage{}, residualShare{};
        std::array<Fit,2*History-1> usbFit{}, identityFit{};
        std::array<Complex,History> usb{}, residual{}, blocked{};
        Fit aToOutput{}, blockedToA{}, blockedToOutput{};
        float targetFraction = 0, speechSupport = 0, speechGain = 1;
        Complex sidePrediction{};
        Complex phaseCorrelation{}, lineEstimate{};
        float previousLinePower = 0, currentLinePower = 0;
        float commonCoherence = 0, jointCoherence = 0, periodicity = 0;
        float selected = 0;
        float referenceSelection = 0.f, offAxisShare = 0.f;
        float refPower = 0, outPower = 0, transfer = 0;
        float refLinePower = 0, outputLinePower = 0, lineLock = 0, lineSpatial = 0;
        Complex latest{}, residualNow{}, blockedNow{}, cancellation{};
        float arrayCut = 0, usbCut = 0, abGain = 1, usbGain = 1;
    };
    void observeExternalImage(int k, const Complex *channels, Complex target, float energy);
    void updateSelection();
    void softenExcess(std::span<Complex> output, float overrideLevel);
    void preserveTimbre(std::span<Complex> output, float overrideLevel);
    float lowFrequencyCutDb(int k) const;
    float persistentPeakSupport() const;
    static float toneCutDb(Bin &band, float contrast, float excessDb, float support);

    std::vector<Bin> m_bins;
    std::vector<ReferenceImage> m_images;
    std::array<float, 2> m_overlap{};
    std::array<float, 3> m_coverage{};
    float m_voiceSum = 0, m_voiceWeight = 0, m_directVoice = 0;
    int m_imageAge = 0, m_rejectionCount = 0;
    float m_rejectionDb = 0.f, m_rejectionSum = 0.f;
    std::array<ContinuousDirectionTarget,3> m_direction{};
    std::array<float,2> m_strength{};
    std::array<float,2> m_markedSum{}, m_targetSum{}, m_directionEvidence{};
    float m_observedWeight = 0;
    bool m_configured = false, m_enhancedUsb = false;
    struct UsbFrame { std::array<Complex,Bins> spectrum; float rms; };
    std::deque<UsbFrame> m_usbFrames;
    bool m_primed = false;
    // Device delay is common to the spectral bins. Only align fresh frame pairs.
    std::array<float,2*History-1> m_lagEvidence{}, m_lagVote{};
    std::array<bool,History> m_usbValid{};
    float m_targetAlignment = 0.f, m_broadGain = 0.f;
    float m_axisVote = 0.f, m_axisWeight = 0.f;
    int m_usbLag = -1;
    float m_referenceLock = 0.f;
    int m_slot = 0, m_age = 5, m_warmup = 0;
    float m_trebleSoftening = 1.f, m_vowelRecovery = 1.f;
    struct VoiceBalance {
        float middle = 0, edge = 0, air = 0, body = 0;
        float exposure = 0, fragility = 0;
        std::array<float, Bins> crest{};
    } m_balance;
    float m_voicedSupport = 0;
    float m_speechPower = 0, m_recentSpeechPower = 0;
    float m_inputDb = -120, m_marginalDb = 0;
};
} // namespace MicArray
