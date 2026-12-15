#include "media/liveresidualreferences.h"
#include "analysis/arraygeometry.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace MicArray {
namespace {
constexpr float Epsilon = 1.e-14f;
float unit(float value) { return std::clamp(value, 0.f, 1.f); }
float follow(float current, float desired)
{
    return std::lerp(current, desired, desired < current ? .28f : .17f);
}
}

LiveResidualReferences::LiveResidualReferences() : m_bins(Bins) {}

float LiveResidualReferences::Fit::update(Complex ref, Complex residual)
{
    constexpr float step = .055f;
    cross += step * (std::conj(ref) * residual - cross);
    x = std::lerp(x, std::norm(ref), step);
    y = std::lerp(y, std::norm(residual), step);
    return unit(std::norm(cross) / std::max(Epsilon * Epsilon, x*y));
}

void LiveResidualReferences::configure(ContinuousDirectionTarget a, ContinuousDirectionTarget b1,
                                       ContinuousDirectionTarget b2, double coefficient1, double coefficient2)
{
    const std::array<ContinuousDirectionTarget,3> directions{a,b1,b2};
    const auto strength = [](double coefficient) {
        return static_cast<float>(std::clamp(coefficient / 5.0, 0.0, 2.0));
    };
    const std::array<float, 2> requested{strength(coefficient1), strength(coefficient2)};
    for (int side = 0; side < 2; ++side) {
        if (requested[side] == 0.f && m_strength[side] != 0.f)
            for (auto &b : m_bins) b.selection.occupied[side] = 0.f;
    }
    m_strength = requested;
    if (m_configured && directions == m_direction) return;
    m_overlap = {overlap(a, b1), overlap(a, b2)};
    const bool targetChanged = !m_configured || directions[0] != m_direction[0];
    const auto geometry = createDefaultArrayGeometry();
    for (int side = 0; side < 3; ++side) {
        if (m_configured && directions[side] == m_direction[side]) continue;
        const auto u = directionFromAngles(directions[side].azimuthDegrees, directions[side].elevationDegrees);
        for (int ch = 0; ch < 48; ++ch) {
            const auto &mic = geometry[ch];
            const double phase = 2 * std::numbers::pi * (48000.0 / 4096) *
                (u.x()*mic.xMeters + u.y()*mic.yMeters + u.z()*mic.zMeters) / BeamSoundSpeedMetresPerSecond;
            for (int k = 0; k < Bins; ++k)
                m_bins[k].steer[side][ch] = std::polar(1.f/48, float(phase*k));
        }
    }
    for (auto &bin : m_bins) {
        for (int side = 0; side < 2; ++side) {
            if (!targetChanged && directions[side+1] == m_direction[side+1]) continue;
            auto &leak = bin.targetLeak[side];
            leak = {};
            for (int ch = 0; ch < 48; ++ch)
                leak += 48.f * std::conj(bin.steer[0][ch]) * bin.steer[side+1][ch];
            bin.arrayFit[side] = bin.delayedFit[side] = bin.lagFit[side] = {};
            bin.previousSide[side] = {};
            bin.selection.occupied[side] = 0.f;
            bin.markedShare[side] = bin.targetShare[side] = bin.leakage[side] = bin.residualShare[side] = 0;
        }
    }
    for (int side = 0; side < 2; ++side)
        if (targetChanged || directions[side+1] != m_direction[side+1]) m_directionEvidence[side] = 0;
    if (targetChanged) reset();
    m_direction = directions;
    m_configured = true;
}

void LiveResidualReferences::setVoiceBalance(int trebleSofteningPercent, int vowelRecoveryPercent)
{
    m_trebleSoftening = sanitizedVoiceBalancePercent(trebleSofteningPercent) / 100.f;
    m_vowelRecovery = sanitizedVoiceBalancePercent(vowelRecoveryPercent) / 100.f;
}

void LiveResidualReferences::reset()
{
    clearExternal();
    for (auto &b : m_bins) {
        b.arrayFit = b.delayedFit = b.lagFit = {};
        b.previousSide = {};
        b.markedShare = b.targetShare = b.leakage = b.residualShare = {};
        b.aToOutput = b.blockedToA = b.blockedToOutput = {};
        b.targetFraction = b.speechSupport = 0;
        b.speechGain = 1;
        b.sidePrediction = {};
        b.selected = 0;
        b.selection = {};
        b.arrayCut = 0;
        b.abGain = b.usbGain = 1;
    }
    m_balance = {};
    m_voicedSupport = 0;
    m_speechPower = m_recentSpeechPower = 0;
    m_rejectionDb = m_rejectionSum = 0.f;
    m_voiceSum = m_voiceWeight = m_directVoice = 0.f;
    m_rejectionCount = 0;
    m_directionEvidence = {};
    m_coverage = {};
    m_slot = 0;
}

void LiveResidualReferences::clearExternal()
{
    for (auto &b : m_bins) {
        b.commonCoherence = b.jointCoherence = b.periodicity = 0.f;
        b.refLinePower = b.outputLinePower = b.lineLock = b.lineSpatial = 0;
        b.phaseCorrelation = b.lineEstimate = {};
        b.previousLinePower = b.currentLinePower = 0;
        b.usbFit = {};
        b.referenceSelection = b.offAxisShare = 0.f;
        b.identityFit = {};
        b.blocked = {};
        b.refPower = b.outPower = b.transfer = 0;
        b.usb = {};
        b.residual = {};
        b.latest = b.residualNow = b.blockedNow = b.cancellation = {};
        b.usbCut = 0;
    }
    for (auto &image : m_images) {
        image.response = {};
        image.usbPower = image.arrayPower = 0.f;
    }
    m_imageAge = 0;
    m_coverage[2] = 0.f;
    for (auto &b : m_bins) {
        b.selection.external = b.selection.independent = 0.f;
        b.selection.occupied[2] = 0.f;
    }
    m_usbValid = {};
    m_lagEvidence = m_lagVote = {};
    m_targetAlignment = 0.f;
    m_broadGain = 0.f;
    m_referenceLock = 0.f;
    m_usbLag = -1;
    m_usbFrames.clear();
    m_primed = false;
    m_age = 5;
    m_inputDb = -120;
    m_warmup = 0;
    m_marginalDb = 0;
}

void LiveResidualReferences::externalFrame(std::span<const Complex> spectrum, float rms)
{
    if (spectrum.size() < Bins) return;
    // Array packets and USB callbacks arrive in different sized bursts. Pair
    // one complete USB hop with one array hop instead of repeating the latest
    // spectrum (which would destroy coherence despite uninterrupted audio).
    if (m_usbFrames.size() >= 7) clearExternal();
    auto &frame = m_usbFrames.emplace_back();
    std::copy_n(spectrum.begin(), Bins, frame.spectrum.begin());
    frame.rms = rms;
}

void LiveResidualReferences::beginFrame()
{
    m_markedSum = m_targetSum = {};
    m_observedWeight = 0;
    m_slot = (m_slot + 1) % History;
    m_lagVote = {};
    m_axisVote = m_axisWeight = 0.f;
    m_usbValid[m_slot] = false;
    if (!m_primed && m_usbFrames.size() >= 2) m_primed = true;
    if (m_primed && !m_usbFrames.empty()) {
        m_imageAge = std::min(m_imageAge + 1, 500);
        const auto &frame = m_usbFrames.front();
        for (int k = 0; k < Bins; ++k) m_bins[k].latest = frame.spectrum[k];
        m_inputDb = 20.f * std::log10(std::max(1.e-6f, frame.rms));
        m_usbFrames.pop_front();
        m_age = 0;
        m_usbValid[m_slot] = true;
        m_warmup = std::min(m_warmup+1, 40);
    } else if (m_age < 5 && ++m_age == 5) {
        clearExternal();
    }
}

void LiveResidualReferences::observe(int k, const Complex *channels, Complex residual)
{
    if (!m_configured) return;
    auto &b = m_bins[k];
    std::array<Complex,3> beam{};
    float energy = 0;
    for (int ch = 0; ch < 48; ++ch) {
        energy += std::norm(channels[ch]) / 48;
        for (int side = 0; side < 3; ++side) beam[side] += channels[ch] * b.steer[side][ch];
    }
    const float aPower = std::norm(beam[0]);
    // Protect bins whose array snapshot matches the intended A wavefront.
    const float offAxis = unit((1 - aPower / std::max(Epsilon,energy) - .035f) / .38f);
    // Partial coherence estimates the share of the *output* still explained by
    // A after removing the common off-axis component from both observations.
    const Complex blockedMic = channels[0] - 48.f*std::conj(b.steer[0][0])*beam[0];
    b.residualNow = residual;
    b.blockedNow = blockedMic;
    b.cancellation = {};
    b.aToOutput.update(beam[0], residual);
    b.blockedToA.update(blockedMic, beam[0]);
    b.blockedToOutput.update(blockedMic, residual);
    const float blockedPower = std::max(Epsilon, b.blockedToA.x);
    const float cleanA = std::max(Epsilon, b.aToOutput.x - std::norm(b.blockedToA.cross)/blockedPower);
    const Complex cross = b.aToOutput.cross - std::conj(b.blockedToA.cross)*b.blockedToOutput.cross/blockedPower;
    const float targetShare = unit(std::norm(cross) / (cleanA*std::max(Epsilon,b.aToOutput.y)))
        * unit(cleanA / std::max(Epsilon,.012f*b.aToOutput.x));
    // If the interferer dominates the array but the output follows the weak
    // A component, that successful separation must survive switching B3 on.
    const Complex aOnly = beam[0] - b.blockedToA.cross * blockedMic / blockedPower;
    const Complex predicted = cross * aOnly / cleanA;
    const float predictedPower = std::norm(predicted);
    const float instantaneous = predictedPower / std::max(Epsilon, predictedPower + std::norm(residual-predicted));
    b.targetFraction = std::max(targetShare, unit((targetShare-.18f)/.52f) * instantaneous);
    b.arrayCut = 0;
    // Average reliable predictions before cancellation. Coincident suppression
    // points then estimate one nuisance without doubling its amplitude.
    std::array<Complex,2> sideObservations{}, sideWeights{}, delayedWeights{};
    const auto delayed = b.previousSide;
    float weightSum = 0;
    const float vote = k >= 30 && k <= 310 ? std::sqrt(energy) : 0.f;
    m_observedWeight += vote;
    for (int side = 0; side < 2; ++side) {
        const Complex blocked = beam[side+1] - b.targetLeak[side]*beam[0];
        sideObservations[side] = blocked;
        // Compare the energy each direction explains after projecting out the other.
        // Coincident beams have no independent observation and should cast no vote.
        const float separation = unit(1.f-std::norm(b.targetLeak[side]));
        const float denominator = std::max(Epsilon, energy*std::max(.08f,separation));
        const Complex targetOnly = beam[0] - std::conj(b.targetLeak[side])*beam[side+1];
        const float marked = unit(std::norm(blocked)/denominator);
        const float target = unit(std::norm(targetOnly)/denominator);
        b.markedShare[side] = std::lerp(b.markedShare[side], marked, .45f);
        b.targetShare[side] = std::lerp(b.targetShare[side], target, .45f);
        m_markedSum[side] += vote*marked;
        m_targetSum[side] += vote*target;
        auto &fit = b.arrayFit[side];
        const Complex priorTransfer = fit.cross / std::max(Epsilon, fit.x);
        // Regress the preceding hop after removing the portion already explained
        // by the current beam. This adds one delay for reflected interference
        // while keeping coincident or stationary references well conditioned.
        auto &lagFit = b.lagFit[side];
        auto &delayedFit = b.delayedFit[side];
        const Complex lagRatio = lagFit.cross / std::max(Epsilon,fit.x);
        const Complex lagCross = delayedFit.cross - std::conj(lagRatio)*fit.cross;
        const float independentPower = std::max(Epsilon,delayedFit.x - std::norm(lagFit.cross)/std::max(Epsilon,fit.x));
        const Complex lagTransfer = lagCross / (independentPower + .08f*delayedFit.x);
        const float explained = unit(std::norm(lagCross) / std::max(Epsilon*Epsilon,independentPower*fit.y));
        const float coherence = fit.update(blocked, residual);
        lagFit.update(blocked, delayed[side]);
        delayedFit.update(delayed[side], residual);
        b.previousSide[side] = blocked;
        // Estimate how much of the selected direction survives the adaptive
        // beam. A new syllable raises the residual faster than the leakage fit.
        const float ratio = fit.y/std::max(Epsilon,fit.x);
        float &leak = b.leakage[side];
        if (marked > .085f && marked > .85f*target && fit.x > Epsilon) {
            if (leak <= 0) leak = ratio;
            else leak = std::lerp(leak, std::min(ratio, 2.5f*leak),
                                  ratio < leak ? .14f : .009f);
        }
        const float currentSide = .55f*std::norm(blocked) + .45f*fit.x;
        const float currentOutput = .65f*std::norm(residual) + .35f*fit.y;
        b.residualShare[side] = unit(1.2f*leak*currentSide/std::max(Epsilon,currentOutput));
        const float focus = unit((std::norm(beam[side+1]) - .85f*aPower) / std::max(Epsilon,energy));
        const float contrast = unit(std::norm(blocked) / std::max(Epsilon, .35f*energy));
        const float spatial = focus * contrast * offAxis;
        const float confidence = spatial * unit((coherence-.38f)/.55f);
        b.arrayCut = std::max(b.arrayCut, 9.f*m_strength[side]*confidence);
        const float selection = m_directionEvidence[side]*unit((marked-.055f)/.23f);
        const float weight = m_strength[side]*std::max(std::sqrt(spatial),selection)
            * unit((coherence+explained-.07f)/.55f);
        delayedWeights[side] = weight * lagTransfer;
        sideWeights[side] = weight * (priorTransfer-lagRatio*lagTransfer);
        weightSum += weight;
    }
    const Complex predictionSum = sideWeights[0]*sideObservations[0] + sideWeights[1]*sideObservations[1]
        + delayedWeights[0]*delayed[0] + delayedWeights[1]*delayed[1];
    const float scale = std::min(.90f/std::max(1.f,weightSum),
        .90f*std::abs(residual)/std::max(1.e-10f,std::abs(predictionSum)));
    b.sidePrediction = scale * predictionSum;
    if (m_enhancedUsb) {
        auto &s = b.selection;
        s.target = std::lerp(s.target, unit(aPower / std::max(Epsilon, energy)), s.observed ? .55f : 1.f);
        s.observed = true;
        // A narrow target can return within one hop, before the independent
        // reference and its neighbouring bins have time to release. Require
        // the array wavefront AND the actual output to agree with A.
        const float focus = unit((aPower/std::max(Epsilon, energy)-.72f)/.24f);
        const float agreement = unit(1.f - 3.f*std::norm(residual-beam[0])/std::max(Epsilon,aPower));
        s.directArrival = focus * agreement;
        s.transfer = std::lerp(s.transfer, unit(std::norm(residual) / std::max(Epsilon, energy)), .55f);
        if (k >= 69 && k < 209 && energy > Epsilon) {
            // A well-resolved mid-band A arrival protects bass even when the
            // aperture cannot resolve a direction at the fundamental.
            m_voiceSum += vote * s.target;
            m_voiceWeight += vote;
            const float ratio = std::norm(residual) / energy;
            m_rejectionSum += -10.f * std::log10(std::clamp(ratio, 3.1623e-5f, 1.f));
            ++m_rejectionCount;
        }
        if (receiving() && !m_images.empty()) observeExternalImage(k, channels, beam[0], energy);
    }
    b.usbCut = 0;
    if (!receiving()) return;
    // B3 identifies what is left *after* the two on-array predictions, not
    // the full mixture. Keep the gain separate so its smoothing does not
    // contaminate the estimated acoustic transfer.
    if (m_enhancedUsb && std::norm(residual - b.sidePrediction) < std::norm(residual))
        residual -= b.sidePrediction;
    // Do not let an empty USB callback queue manufacture repeated, correlated
    // observations. The array and the independent reference have separate clocks.
    if (m_enhancedUsb && m_age) {
        b.residual[m_slot] = residual;
        b.blocked[m_slot] = blockedMic;
        b.lineEstimate = b.phaseCorrelation = {};
        b.previousLinePower = b.currentLinePower = 0.f;
        return;
    }
    // Above 900 Hz the array can distinguish an A-directed wavefront.
    // Estimate broad-band target occupancy before trusting a close external
    // microphone. A pure copy of the target must not act as an interferer.
    if (m_enhancedUsb && k >= 78 && k <= 260) {
        const float weight = std::sqrt(energy);
        m_axisVote += weight * unit(aPower / std::max(Epsilon, energy));
        m_axisWeight += weight;
    }
    b.usb[m_slot] = b.latest;
    b.residual[m_slot] = residual;
    // A target-blocked physical microphone retains an identifiable nuisance even
    // when the changing MPDR weights decorrelate its residual waveform.
    b.blocked[m_slot] = blockedMic;
    // Positive and negative relative lags use only observations already received.
    // These clocks are independent: never subtract USB waveform phase from the mix.
    float best = 0, identity = 0, referencePower = std::norm(b.latest);
    Complex transfer{};
    float bestSupport = -1.f, commonFit = 0.f;
    for (int j = 0; j < 2*History-1; ++j) {
        const int delay = j-(History-1);
        const int r = (m_slot+History-std::max(0,delay)) % History;
        const int y = (m_slot+History-std::max(0,-delay)) % History;
        // Use the previously fitted transfer for this frame. Regressing Y on
        // the mixed array channel alone can reintroduce an already nulled
        // source. The two USB cross-spectra isolate the coherent source term.
        // Accumulate all lag candidates from the same starting frame. A
        // single valid pair would otherwise look perfectly coherent.
        if (m_enhancedUsb && (m_imageAge < History || !m_usbValid[r] || !m_usbValid[y])) continue;
        const Complex anchor = b.identityFit[j].cross;
        const float regularizer = .025f*b.identityFit[j].x*b.identityFit[j].y;
        const Complex slope = b.usbFit[j].cross * std::conj(anchor)
            / std::max(Epsilon*Epsilon, std::norm(anchor)+regularizer);
        const float aligned = b.usbFit[j].update(b.usb[r], b.residual[y]);
        const float match = b.identityFit[j].update(b.usb[r], b.blocked[y]);
        if (!m_enhancedUsb) best = std::max(best, aligned);
        if (m_enhancedUsb && k > 20 && k < 390)
            m_lagVote[j] += unit((match-.13f)/.60f);
        const int error = m_usbLag < 0 ? 0 : std::abs(j-m_usbLag);
        if (error <= 1) commonFit = std::max(commonFit, aligned);
        const float trust = error > 1 ? .12f : (error == 1 ? .83f : 1.f);
        const float joint = trust * (match * (.38f+.62f*aligned));
        if (m_enhancedUsb ? joint > bestSupport : match > identity) {
            bestSupport = joint;
            if (m_enhancedUsb) best = aligned;
            identity = match;
            transfer = slope;
            referencePower = std::norm(b.usb[r]);
        }
    }
    const float warmup = m_enhancedUsb ? unit((m_warmup-7)/11.f) : unit((m_warmup-10)/18.f);
    const float ready = warmup * unit((m_inputDb+84)/12.f);
    b.refPower = std::lerp(b.refPower, referencePower, .32f);
    b.outPower = std::lerp(b.outPower, std::norm(residual), .32f);
    // Learn the residual/reference power ratio in credible off-axis bins.
    // Reduce it promptly when MPDR creates a deeper null. A newly arrived
    // syllable must not raise the noise prediction at speech attack speed.
    const float verified = unit((identity-.52f)/.36f);
    if (b.refPower > Epsilon && verified*offAxis > .30f && b.targetFraction < .45f) {
        const float ratio = b.outPower / b.refPower;
        if (b.transfer <= 0) b.transfer = ratio;
        else b.transfer = std::lerp(b.transfer, std::min(ratio, 4*b.transfer+1.e-12f),
                                    ratio < b.transfer ? .36f : .018f);
    }
    const float share = unit(b.transfer*b.refPower / std::max(Epsilon,b.outPower));
    const float residualFit = unit((best-.42f)/.49f);
    const float byPower = verified * unit((share-.14f)/.78f);
    const float spatialMatch = unit((b.blockedToA.x / std::max(Epsilon,b.aToOutput.x + b.blockedToA.x)-.012f)/.13f);
    const float synchronousFit = unit(std::norm(b.blockedToOutput.cross) /
        std::max(Epsilon*Epsilon, b.blockedToOutput.x*b.blockedToOutput.y));
    b.lineSpatial = unit((b.blockedToA.x / std::max(Epsilon,b.aToOutput.x+b.blockedToA.x)-.003f)/.040f);
    const float identityWeight = verified * spatialMatch * ready * unit((synchronousFit-.25f)/.55f)
        * unit((best-.32f)/.55f);
    const Complex prediction = transfer*blockedMic;
    const float alignment = (std::conj(prediction)*residual).real() / std::max(Epsilon,std::norm(prediction));
    const float cap = .92f * std::abs(residual) / std::max(1.e-10f,std::abs(prediction));
    b.cancellation = transfer * (identityWeight * std::clamp(alignment,0.f,std::min(1.f,cap)));
    // Supplement the synchronous cancellation only where the external source
    // still explains residual energy. A large captured reference alone is insufficient.
    const float predictedShare = unit(std::norm(prediction) / std::max(Epsilon,b.outPower));
    const float protectedShare = unit((b.targetFraction-.04f)/.83f);
    const float maxCut = -10.f * std::log10(std::max(.025f,protectedShare));
    const float evidence = std::max(residualFit, byPower*unit((predictedShare-.05f)/.55f))
        * unit((best-.24f)/.52f);
    b.usbCut = std::min(maxCut, ready*offAxis*13.f*evidence);
    if (m_enhancedUsb) {
        // Verify that the same delay explains both target-blocked energy and
        // the array residual. Target leakage in the USB input by itself is
        // insufficient for further suppression.
        const float confirm = unit((identity-.23f)/.39f) * unit((best-.18f)/.44f);
        const float supported = m_usbLag < 0 ? 0.f : unit((m_lagEvidence[m_usbLag]-3.f)/19.f);
        const float protect = unit((.93f-b.targetFraction)/.58f);
        // Fade toward the unaltered double-point output on a new syllable,
        // even if USB correlation from the preceding noise persists.
        const float shortTerm = std::norm(residual)/std::max(Epsilon, b.outPower);
        const float predictedNow = unit(std::norm(prediction) /
            std::max(Epsilon, std::norm(residual)));
        const float onset = unit((shortTerm-1.03f)/.94f) * (1.f-predictedNow);
        const float clean = (1.f-.78f*onset) * unit((.74f-b.targetFraction)/.46f);
        const float cut = 16.f * ready * confirm * spatialMatch * protect *
            std::max(supported, unit((identity-.59f)/.25f)) * clean;
        const float aligned = unit((.84f-m_targetAlignment)/.18f);
        const float safe = aligned*std::max(m_broadGain, .16f+.84f*unit((identity-.60f)/.33f));
        b.usbCut = std::max(b.usbCut*safe, cut * m_broadGain) * (1.f - .5f*onset*b.targetFraction);
        b.cancellation *= safe;
        b.lineSpatial *= aligned;
        const float related = unit((identity - .24f) / .55f) * unit((best - .13f) / .47f);
        b.commonCoherence = std::lerp(b.commonCoherence, commonFit, .12f);
        b.jointCoherence = std::lerp(b.jointCoherence, related, .12f);
        // For broadband interference require support across bins for the same
        // lag, then release the cut when A has new energy not predicted by B3.
        const float agreement = unit((identity - .143f) / .48f) * unit((best - .0845f) / .36f);
        const float confidence = unit((supported - .10f) / .47f) * unit((.52f - m_targetAlignment) / .34f);
        const float allowance = unit((.90f - b.targetFraction) / .6555f) * (1.f - .9f * onset);
        const float additional = 19.f * agreement * allowance * confidence * ready * spatialMatch;
        b.usbCut = std::max(b.usbCut, additional);
        // A real B3 observation can select the spatial rejection path even if
        // neither marker points at it. Only the additional broadband term
        // needs this lock; the narrow-line tracker remains independent.
        b.offAxisShare = std::lerp(b.offAxisShare, offAxis, .24f);
        const float shared = unit((identity - .12f) / .46f);
        const float matched = unit((best - .055f) / .35f);
        const float live = ready * m_referenceLock;
        const float evidenceAtBin = (.24f + .76f * shared) * b.offAxisShare;
        const float wish = live * std::max({.82f * b.offAxisShare, unit(2.3f * evidenceAtBin),
                                               unit((b.selection.external-.045f)/.20f)});
        b.referenceSelection = std::lerp(b.referenceSelection, wish, wish > b.referenceSelection ? .65f : .16f);
        const float reliable = shared * unit((.79f-b.targetFraction)/.56f);
        const float referenceCutDb = 22.f * live * (.18f + .82f * matched) * reliable * offAxis
            * (1.f-.75f * onset) * spatialMatch;
        // No broadband prediction until the shared lag is credible. The
        // persistent-tone path in apply() does not need a broadband lock.
        b.usbCut = std::max(b.usbCut * m_referenceLock, referenceCutDb);
        b.cancellation *= m_referenceLock;
    }
}

float LiveResidualReferences::overlap(ContinuousDirectionTarget a, ContinuousDirectionTarget b)
{
    const auto first = directionFromAngles(a.azimuthDegrees, a.elevationDegrees);
    const auto second = directionFromAngles(b.azimuthDegrees, b.elevationDegrees);
    const float chord = (first - second).length();
    // Full manual override within two degrees, taper it away by seven degrees.
    const float x = unit((.1221f - chord) / .0872f);
    return x * x * (3.f - 2.f * x);
}

void LiveResidualReferences::observeExternalImage(int k, const Complex *channels, Complex target, float energy)
{
    // Learn the acoustic image of the source heard by B3. The relative phase
    // between USB and the array cancels in the squared projection. Use delayed
    // pairs to learn this image, then measure it on the *current* 48 microphones.
    // No future USB block is needed and no USB samples are mixed into the audio.
    auto &image = m_images[k];
    auto &band = m_bins[k];
    std::copy_n(channels, 48, image.frames[m_slot].begin());
    const int lag = m_usbLag - (History - 1);
    const int r = (m_slot + History - std::max(0, lag)) % History;
    const int y = (m_slot + History - std::max(0, -lag)) % History;
    const bool valid = m_usbLag >= 0 && m_imageAge > History && !m_age && m_usbValid[r] && m_usbValid[y];
    float evidence = 0.f;
    float independent = band.selection.target;
    if (valid) {
        const auto &observed = image.frames[y];
        const Complex usb = lag <= 0 ? band.latest : band.usb[r];
        Complex projection{}, direct{};
        float norm = 0.f, input = 0.f;
        for (int i = 0; i < 48; ++i) {
            auto &h = image.response[i];
            projection += std::conj(h) * channels[i];
            direct += h * band.steer[0][i];
            norm += std::norm(h);
            input += std::norm(observed[i]);
            h += .075f * (observed[i] * std::conj(usb) - h);
        }
        const float coherence = norm / std::max(Epsilon*Epsilon, image.usbPower * image.arrayPower);
        image.arrayPower = std::lerp(image.arrayPower, input, .075f);
        image.usbPower = std::lerp(image.usbPower, std::norm(usb), .075f);
        const float remaining = std::max(0.f, norm - 48.f * std::norm(direct));
        const Complex blocked = projection - 48.f * std::conj(direct) * target;
        const float share = unit(std::norm(blocked) /
            std::max(Epsilon*Epsilon, 48.f * energy * std::max(.08f * norm, remaining)));
        const float confidence = unit((coherence - .12f) / .32f);
        // Test how much of the apparent A wavefront survives a projection
        // away from the measured room response, including its reflections.
        const float separation = unit(remaining / std::max(Epsilon*Epsilon, norm));
        const Complex clean = target - direct * projection / std::max(Epsilon*Epsilon, norm);
        const float freeShare = unit(std::norm(clean) / std::max(Epsilon, energy * std::max(.10f, separation)));
        independent = std::lerp(independent, freeShare, confidence * unit((separation-.30f)/.42f));
        evidence = share * confidence * unit(remaining / std::max(Epsilon*Epsilon, .20f * norm));
    }
    auto &external = band.selection.external;
    external = std::lerp(external, evidence, .45f);
    auto &clean = band.selection.independent;
    clean = std::lerp(clean, independent, independent > clean ? .63f : .35f);
}

void LiveResidualReferences::updateSelection()
{
    // If the spatial filter is already sustaining a deep broadband null,
    // avoid applying another mask to its much weaker, isolated output.
    const float rejection = m_rejectionCount >= 70 ? m_rejectionSum / m_rejectionCount : 0.f;
    m_rejectionDb = std::lerp(m_rejectionDb, rejection, .04f);
    const float presence = unit((m_voiceSum / std::max(Epsilon, m_voiceWeight) - .125f)/.20f);
    m_directVoice = std::lerp(m_directVoice, presence, presence > m_directVoice ? .50f : .13f);
    m_voiceSum = m_voiceWeight = 0.f;
    m_rejectionSum = 0.f;
    m_rejectionCount = 0;
    const float headroom = 1.f - unit((m_rejectionDb-23.5f)/4.5f);
    std::array<float, 3> count{};
    int measured = 0;
    // Measure direction and survival through the adaptive beam separately.
    // A weak voice can dominate the residual even when B dominates the room.
    for (int k = 9; k < Bins-1; ++k) {
        auto &b = m_bins[k];
        auto &s = b.selection;
        if (!s.observed) continue;
        const int radius = std::clamp(k / 30, 2, 10);
        const int first = std::max(9, k-radius);
        const int last = std::min(Bins-2, k+radius);
        float a = 0.f, transfer = 0.f, external = 0.f;
        std::array<float, 2> manual{};
        std::array<float, 3> independent{};
        int samples = 0;
        for (int i = first; i <= last; ++i) {
            const auto &v = m_bins[i];
            if (!v.selection.observed) continue;
            ++samples;
            a += v.selection.target;
            transfer += v.selection.transfer;
            external += v.selection.external;
            for (int j = 0; j < 2; ++j) {
                manual[j] += v.markedShare[j];
                independent[j] += v.targetShare[j];
            }
            independent[2] += v.selection.independent;
        }
        const float scale = 1.f / samples;
        a *= scale;
        transfer *= scale;
        external *= scale;
        const float low = unit((90.f-k) / 55.f);
        const float direct = unit((a - .065f - low*.67f) / .15f);
        const float transferDb = 10.f * std::log10(transfer + Epsilon);
        const float survival = unit((transferDb + 15.f) / 9.f);
        const float supported = unit((b.speechSupport - .48f) / .4f);
        // Track the lower envelope of residual/array power. When MPDR has
        // already rejected a steady source deeply, even a small rise above this
        // envelope can be a word ending. Never learn silence as a deep null.
        if (transfer > 1.e-9f) {
            const float rate = transferDb < s.leakageDb ? .16f : .018f;
            s.leakageDb = std::lerp(s.leakageDb, std::max(-60.f,transferDb), rate);
        }
        const float breakout = unit((transferDb - s.leakageDb - 4.f) / 9.f)
            * unit((-25.f - s.leakageDb) / 10.f);
        const float anchor = unit((b.targetFraction-.56f)/.32f) * supported;
        const float alignedTarget = unit((a - .045f - low*.58f) / .115f);
        const float aligned = unit((m_targetAlignment-.28f)/.4f);
        const float lock = m_referenceLock * (1.f-aligned) * unit((m_imageAge-8)/10.f);
        const float usb = lock * unit((external-.052f)/.225f);
        std::array<float, 3> selected{0.f, 0.f, usb};
        std::array<float, 2> conflict{};
        for (int j = 0; j < 2; ++j) {
            const float local = unit((manual[j]*scale - .045f) / .18f);
            const float broad = m_directionEvidence[j];
            const float level = .5f * m_strength[j];
            selected[j] = level * local * (.76f + .24f*broad);
            conflict[j] = level * m_overlap[j];
        }
        // Respect deliberate same-direction suppression, even for a
        // perfect wavefront. Otherwise remove stale suppression at onset.
        const float manualOverride = std::max(conflict[0], conflict[1]);
        s.directArrival *= 1.f - unit(5.f*manualOverride);
        const float noise = unit((.16f - a) / .125f) * (1.f-low) * (1.f - survival);
        const float clean = .85f * anchor * unit((-18.f-transferDb) / 10.f);
        const float diffuse = unit((.12f + .62f*low - a) / .10f);
        // A diffuse floor needs broadband evidence. Silence and an isolated
        // narrow tone must not establish a new background estimate.
        const float floor = rejection > 0.f
            ? 8.f * std::max(noise, diffuse * (1.f - .85f * supported)) : 0.f;
        const float protectedSpeech = std::max({clean, .30f * breakout, alignedTarget * unit(transfer * 10.f)});
        const float budget = headroom * (1.f - protectedSpeech);
        const float clear = unit((a - .09f - low*.6f) / .21f);
        // Use a much narrower aperture for the target than for the
        // nuisance. A short vowel or a consonant can occupy only a few bins.
        const float center = .60f * s.target + .20f * (m_bins[k-1].selection.target
                                                      + m_bins[k+1].selection.target);
        const float emitted = unit((s.transfer-.018f)/.12f);
        const float focus = unit((center - .08f - low*.65f) / .17f);
        const float core = focus * (.50f + .50f * emitted);
        const float voiceGuard = std::max({clear, breakout * anchor, core});
        const float restore = core * unit((k-30.f)/45.f) * unit((470.f-k)/120.f);
        const float floorBudget = budget * (1.f - .7f*restore);
        s.lossDb = floor * floorBudget;
        const float ambient = unit((.14f-center-low*.70f)/.075f) * (1.f-low)
            * unit((.15f-a)/.10f) * (1.f-.75f*anchor);
        if (rejection > 0.f)
            s.lossDb = std::max(s.lossDb, 12.f * ambient * budget);
        const float background = s.lossDb;
        const float localHeadroom = unit((28.f-m_rejectionDb)/3.f) * unit((transferDb+24.f)/9.f);
        // A loud reference may still dominate the input after the spatial
        // filter has already exposed a much weaker, coherent target.
        const float exposed = unit((-21.f-transferDb)/8.f) * anchor;
        s.interference = 0.f;
        // A coherent wave incident on an otherwise quiet array needs no
        // extra make-up gain. Use recovery only under broadband competition.
        s.recovery = restore * unit((m_rejectionDb-6.f)/8.f)
            * unit((.985f-s.target)/.25f);
        // The same direction may have several references. Take their maximum
        // per bin, not their sum. Only a manual marker can override A.
        const bool metered = k >= 30 && k <= 358;
        if (metered) ++measured;
        for (int j = 0; j < 3; ++j) {
            const float unshared = unit((independent[j]*scale - .048f - .55f*low)/.125f);
            // Independent A after removing the selected arrival. A high
            // transfer alone also occurs on reflected interference.
            const float cleanCenter = j == 2 ? s.independent : b.targetShare[j];
            const float centered = unit((cleanCenter - .06f - .6f*low)/.15f);
            const float localVoice = std::max(std::lerp(direct, std::min(direct, unshared), .50f),
                                              core * (.45f+.55f*centered));
            const float rival = unit((selected[j] - .28f)/.47f) * (1.f - low);
            const float dominant = rival * (1.f - localVoice) * unit((transferDb+27.f)/10.f);
            const float source = j == 2 ? s.external : b.markedShare[j];
            // A direct and a reflected path from the same loudspeaker can
            // appear as speech. Only strengthen the cut when both the local
            // observation and the surrounding band agree on the interferer.
            const float reliable = rival * unit((source-.20f)/.28f)
                * unit((.22f-center)/.11f) * unit((.19f-a)/.10f);
            const float allowance = std::max(headroom, reliable * localHeadroom);
            const float safe = std::max({protectedSpeech * (1.f-.44f*dominant), voiceGuard, exposed});
            const float protect = std::max(localVoice, survival * (1.f-.5f*dominant));
            const float risk = (1.f-protect) * (1.f-safe);
            const float loss = std::max(28.f * risk, 26.f * reliable * (1.f-.65f*breakout) * (1.f-exposed));
            float request = loss * selected[j] * allowance;
            // Selected point dominates this narrow band. Suppress the tail
            // between the direct path and its early reflections together.
            const float dominantBand = unit((selected[j]-.08f)/.78f)
                * unit((source-.08f)/.30f) * unit((.20f-center)/.12f);
            const float margin = 1.f - std::max({core,localVoice,exposed,breakout*anchor});
            request = std::max(request, 30.f * dominantBand * margin * allowance);
            // Suppress reflected components only inside the bandwidth
            // actually occupied by a selected source. Retain rising A bins.
            const float field = j == 2 ? lock : m_directionEvidence[j] * .5f*m_strength[j];
            const float tail = field * unit((selected[j]-.025f)/.25f)
                * unit((.18f-center)/.10f) * unit((.23f-a)/.13f);
            request = std::max(request, 20.f * tail * margin * allowance);
            // Suppress short gaps between syllables of the same interferer.
            // Hold a confirmed occupied band, not the actual gain: release
            // immediately if the target returns or the control is withdrawn.
            const float active = std::sqrt(selected[j]) * reliable;
            auto &recent = s.occupied[j];
            recent = std::max(active, recent * .84f);
            const float hold = std::min(recent, 1.5f * selected[j]) * (1.f-voiceGuard)
                * (1.f-.5f*protect) * (1.f-safe);
            request = std::max(request, 25.f * hold * allowance);
            s.interference = std::max(s.interference, std::max(dominant * (1.f-safe), reliable) * allowance);
            if (j < 2) request = std::max(request, 22.f * conflict[j] * std::max(direct, survival));
            s.lossDb = std::max(s.lossDb, request);
            if (metered && request >= background + 3.f) count[j] += 1.f;
        }
    }
    for (int j = 0; j < 3; ++j) {
        m_coverage[j] = std::lerp(m_coverage[j], count[j] / std::max(1, measured), .22f);
    }
}

// Only the share attributable to a selected, acoustically occupied direction
// receives the full adaptive spatial filter. Statistics use earlier hops, so
// moving a marker changes the actual beam weights without resetting the stream.
float LiveResidualReferences::selectedFraction(int bin, bool manual) const
{
    // Max avoids adding two coincident references. Keep some automatic control for unmarked
    // directions. This limits masking of the weak talker between marker drags.
    const auto &b = m_bins[bin];
    const float control = std::max(b.selected, b.referenceSelection);
    if (!m_enhancedUsb) return .74f + .26f * control;
    // Keep the natural target spectrum when the selected off-axis source
    // cannot explain the coherent energy here. Use previous-hop evidence
    // only, and never undo the explicit co-located manual override.
    const float voice = unit((b.selection.target - .12f) / .25f)
        * unit((b.speechSupport - .28f) / .48f);
    const float inBand = unit((bin-30.f)/45.f)*unit((465.f-bin)/125.f);
    const float mask = unit((b.selection.interference - .20f)/.45f);
    const float preserve = voice * inBand * (1.f-mask);
    // Once a direction (or an independent B3 arrival) is confirmed,
    // finish engaging the array even at the default mid-scale position.
    // Residual suppression continues to follow each slider above that point.
    const float active = unit(control / .82f);
    const float deep = unit((m_rejectionDb - 22.f) / 8.f);
    // Manual mode keeps more of the steered A beam until a marker
    // engages. Weak speech mode keeps more automatic rejection in reserve.
    const float autoShare = manual ? std::lerp(.08f, .65f, deep) : std::lerp(.69f, .94f, deep);
    return std::lerp(autoShare, 1.f, active) * (1.f - .52f*preserve);
}

float LiveResidualReferences::persistentPeakSupport() const
{
    if (!m_enhancedUsb || m_age) return 0.f;
    // Count local peaks verified in the target-blocked array and in its residual.
    // A single loud harmonic or the USB level alone must not open this path.
    float peaks = 0.f;
    for (int k = 14; k < 330; ++k) {
        const auto &b = m_bins[k];
        if (b.refLinePower < m_bins[k-1].refLinePower || b.refLinePower <= m_bins[k+1].refLinePower) continue;
        peaks += unit((b.periodicity - .42f) / .34f) * unit((b.jointCoherence - .16f) / .50f);
    }
    return unit((peaks - 1.8f) / 3.2f);
}

float LiveResidualReferences::toneCutDb(Bin &b, float contrast, float excessDb, float support)
{
    // Complex phase progression is measured within the USB stream. Never impose
    // USB phase on the array. Speech transients seldom persist across many hops.
    const float periodic = unit(std::norm(b.phaseCorrelation) /
        std::max(Epsilon * Epsilon, b.previousLinePower * b.currentLinePower));
    const float peaked = unit((contrast - 1.6f) / 3.8f);
    const float persistent = unit((periodic - .66f) / .28f) * peaked;
    b.periodicity = std::lerp(b.periodicity, persistent, persistent > b.periodicity ? .1008f : .12f);
    const float spatial = unit((b.periodicity - .174f) / .258f) * unit((b.jointCoherence - .12f) / .43f)
        * b.lineSpatial * unit((excessDb + 1.f) / 6.f);
    const float locked = .87f * unit((b.lineLock - .43f) / .37f) * b.jointCoherence * b.lineSpatial;
    const float continuous = unit((b.periodicity - .26f) / .45f) * unit((b.jointCoherence - .16f) / .38f);
    const float confirmed = support * continuous * unit((excessDb + 2.f) / 5.f);
    const float protection = unit((1.04f - b.targetFraction) / .504f);
    const float directionalCut = 28.f * std::max({spatial, locked, confirmed}) * protection;

    // At a small bearing difference a particular blocked microphone can have
    // a null on one harmonic. Require other persistent peaks and a residual
    // coherent at the shared delay before suppressing that narrow excess.
    const float aligned = unit((b.commonCoherence - .23f) / .48f);
    const float match = unit((b.periodicity - .31f) / .43f) * unit((excessDb + 1.f) / 7.f) * aligned;
    const float narrowCut = 26.f * support * match * std::max(.82f, unit((1.1f - b.targetFraction) / .65f));
    return std::max(directionalCut, narrowCut);
}

// Direction estimates below about 210 Hz are poorly resolved by this
// aperture. Roll off rumble under competition, but look for a harmonic
// series supported by A before attenuating a low-pitched voice.
float LiveResidualReferences::lowFrequencyCutDb(int k) const
{
    if (k >= 18 || m_rejectionDb <= 3.f) return 0.f;
    const float low = unit((18.f-k)/9.f);
    float harmonics = 0.f;
    for (int h = 2; h <= 5; ++h) {
        const int center = h*k;
        float peak = 0.f, around = 0.f;
        for (int d = -1; d <= 1; ++d)
            peak += std::norm(m_bins[center+d].residualNow);
        for (int d = 3; d <= 5; ++d)
            around += .5f * (std::norm(m_bins[center-d].residualNow)
                           + std::norm(m_bins[center+d].residualNow));
        harmonics += unit((peak/std::max(Epsilon,around)-2.f)/4.f)
            * unit((m_bins[center].speechSupport-.20f)/.40f);
    }
    const float bassShield = std::max(m_directVoice, unit((harmonics-.65f)/1.40f));
    return 9.f * low * low * (3.f-2.f*low) * (1.f-.90f*bassShield)
        * unit((m_rejectionDb-3.f)/6.f);
}

// A very deep null can leave too little target evidence for either a
// steering correction or a large change to the suppression envelope.
float LiveResidualReferences::deepRejection() const
{
    return unit((m_rejectionDb - 19.f) / 6.f);
}

// A weak voice can retain its pitch but lose its lower harmonics. Look for
// sustained excess relative to both the vowel band and the upper fricatives.
// Measure before correction so the gain cannot chase its own attenuation.
void LiveResidualReferences::softenExcess(std::span<Complex> output, float overrideLevel)
{
    constexpr float binHz = 48000.f / 4096;
    std::array<double, Bins> power{};
    for (int k = 19; k < 606; ++k)
        power[k + 1] = power[k] + std::norm(output[k]);
    const auto energy = [&](int from, int to) { return float(power[to] - power[from]); };

    auto &v = m_balance;
    // 450 ms at 1024 samples per hop. An isolated sibilant is not a reason
    // to darken the rest of a balanced sentence.
    v.middle = std::lerp(v.middle, energy(56, 180), .0463f);
    v.edge = std::lerp(v.edge, energy(269, 387), .0463f);
    v.air = std::lerp(v.air, energy(387, 606), .0463f);
    const float tilt = 10.f * std::log10((v.edge + Epsilon) / (v.middle + Epsilon));
    const float contrast = 10.f * std::log10((v.edge + Epsilon) / (v.air + Epsilon));
    const float excess = unit((tilt + 22.f) / 13.f) * unit((contrast + 6.f) / 10.f)
        * unit((m_rejectionDb - 4.f) / 7.f) * unit(v.middle / (100.f * Epsilon));
    v.exposure = std::lerp(v.exposure, excess, excess > v.exposure ? .24f : .044f);
    // Under deep spatial rejection an isolated high partial may be the
    // only surviving cue. Ease off when that band carries most of the voice.
    const float fragile = unit(1.55f * deepRejection()) * unit((tilt + 13.f) / 9.f);
    // Only sustained evidence can relax the cut, never an isolated onset.
    const float keep = unit((v.fragility - .15f) / .55f);
    v.fragility = std::lerp(v.fragility, fragile, .10f);
    const float amount = v.exposure * (1.f - overrideLevel) * (1.f - keep);

    // A short upper-mid resonance can whistle even below the edge band.
    // Measure a neighbourhood, not individual FFT lines, relative to the
    // voice body. A broad shoulder avoids cutting holes between harmonics.
    const float body = energy(35, 104);
    v.body = std::lerp(v.body, body, .135f);
    const float reference = std::max(body, v.body) + Epsilon;
    for (int k = 100; k < 320; ++k) {
        const float peak = energy(k - 5, k + 6);
        const float neighbours = energy(k - 26, k + 27);
        const float concentration = unit((peak / (neighbours + Epsilon) - .19f) / .38f);
        const float level = unit((10.f * std::log10(1.f + peak / reference) - .55f) / 5.f);
        const float next = level * (.35f + .65f * concentration);
        v.crest[k] = std::lerp(v.crest[k], next, next > v.crest[k] ? .75f : .21f);
    }
    if (amount < .001f) return;
    for (int k = 36; k < Bins - 1; ++k) {
        const float hz = k * binHz;
        const auto &s = m_bins[k].selection;
        if (!s.observed) continue;
        float cut = 0.f;
        if (k >= 100 && k < 320) {
            float sum = 0.f;
            for (int j = k - 6; j <= k + 6; ++j)
                sum += v.crest[j];
            cut = 7.5f * (sum / 13.f) * unit((hz - 1180.f) / 470.f) * unit((3740.f - hz) / 1140.f);
        }
        const float edge = 1.35f * unit((hz - 1120.f) / 760.f)
            + 7.65f * unit((hz - 1880.f) / 1710.f)
            - 4.6f * unit((hz - 4300.f) / 1460.f);
        // Keep the lower harmonics of an A-supported vowel. Do not lift
        // bass rumble, already deep nulls or positively identified leakage.
        const float shoulder = unit((hz - 420.f) / 210.f) * unit((1480.f - hz) / 580.f);
        float restore = 0.f;
        if (shoulder > 0.f) {
            const float support = unit((m_bins[k].speechSupport - .14f) / .42f);
            const float gainDb = 10.f * std::log10((std::norm(output[k]) + Epsilon)
                                                  / (std::norm(m_bins[k].residualNow) + Epsilon));
            restore = shoulder * support * m_voicedSupport * (1.f - s.interference)
                * unit((gainDb + 8.f) / 8.f) * std::clamp(9.f - gainDb, 0.f, 4.5f);
        }
        // Scale only the final dB requests. Keep tracking both envelopes even at 0%.
        const float db = amount * (1.f - s.directArrival)
            * (restore * m_vowelRecovery - edge * m_trebleSoftening - cut * m_trebleSoftening);
        output[k] *= std::pow(10.f, .05f * db);
    }
}

void LiveResidualReferences::preserveTimbre(std::span<Complex> output, float overrideLevel)
{
    constexpr int first = 9;
    constexpr int end = Bins - 1;
    constexpr float binHz = 48000.f / 4096;
    const float exposed = deepRejection();
    const float protect = unit((m_rejectionDb - 5.f) / 8.f) * (1.f - overrideLevel)
        * (1.f - .68f * exposed);

    // Require several A-directed bins between 800 and 3500 Hz. A bass
    // tone alone must not open the lower bands across the whole frame.
    float votes = 0.f;
    for (int k = 69; k < 300; ++k) {
        votes += unit((m_bins[k].selection.target - .175f) / .2f);
    }
    const float voiced = unit((votes - 4.f) / 11.f);
    m_voicedSupport = std::lerp(m_voicedSupport, voiced, voiced > m_voicedSupport ? .85f : .21f);
    const float activity = .24f + .76f * m_voicedSupport;

    // Compare the *combined* post-filter gain to the beam before cleanup.
    // Snapshot both spectra so that smoothing is independent of bin order.
    std::array<float, Bins> before{}, after{};
    for (int k = first; k < end; ++k) {
        before[k] = std::norm(m_bins[k].residualNow);
        after[k] = std::norm(output[k]);
    }
    for (int k = first; k < end; ++k) {
        auto &s = m_bins[k].selection;
        if (!s.observed) continue;
        const float hz = k * binHz;
        const int radius = std::clamp(k / 18, 3, 9);
        float beam = 0.f, filtered = 0.f;
        for (int i = std::max(first, k - radius); i <= std::min(end - 1, k + radius); ++i) {
            const float weight = float(radius + 1 - std::abs(i - k));
            beam += weight * before[i];
            filtered += weight * after[i];
        }
        const float localDb = 10.f * std::log10((after[k] + Epsilon) / (before[k] + Epsilon));
        const float bandDb = 10.f * std::log10((filtered + Epsilon) / (beam + Epsilon));
        const float gain = std::lerp(localDb, bandDb, .86f);

        // Follow vowel peaks relative to this bin's own history. Keep some
        // support through weak endings without applying a permanent bass lift.
        const float instant = before[k] + .5f * (before[k-1] + before[k+1]);
        const float ratio = instant / std::max(Epsilon, s.powerMean);
        s.powerMean = std::lerp(s.powerMean, instant, s.powerMean > Epsilon ? .022f : .5f);
        const float peak = unit((ratio - .7f) * .35f);
        s.prominence = std::lerp(s.prominence, peak, peak > s.prominence ? .85f : .22f);
        const float body = unit((hz - 148.f) / 119.f) * unit((1420.f - hz) / 650.f);
        const float edge = unit((hz - 1030.f) / 1100.f) * unit((6200.f - hz) / 2700.f);
        const float presence = unit((s.target - .08f) / .19f);
        const float interferer = unit((s.interference - .35f) / .5f);
        const float clear = std::max(s.prominence, presence);
        const float restore = (.37f + .63f * s.prominence) * activity * (1.f - .70f * exposed);
        const float tilt = -2.3f * edge - 2.3f * (1.f - clear) * (1.f - presence);
        const float shape = std::min(0.f, gain) * (.98f - .55f * body * restore)
            + std::max(0.f, gain) * (.15f + .32f * exposed) + 7.5f * body * restore + tilt;
        const float db = std::clamp(shape, -30.f + 17.f * activity, 6.f);
        s.toneDb = std::lerp(s.toneDb, db, db > s.toneDb ? .68f : .49f);

        // Constrain recovery of a confirmed interferer. A positive real
        // multiplier keeps phase intact and cannot fill a completely nulled bin.
        const float limit = 22.f - 14.f * interferer * (1.f - presence) * (1.f - body * s.prominence);
        const float diff = std::clamp(s.toneDb - localDb, -17.f, limit);
        output[k] *= std::pow(10.f, .05f * protect * (1.f - s.directArrival) * diff);
    }
}

void LiveResidualReferences::apply(std::span<Complex> output)
{
    if (!m_configured || output.size() < Bins) return;
    double abPower = 0, finalPower = 0;
    for (int side = 0; side < 2; ++side) {
        const float marked = m_markedSum[side]/std::max(Epsilon,m_observedWeight);
        const float target = m_targetSum[side]/std::max(Epsilon,m_observedWeight);
        const float match = unit((marked-.09f)/.19f)*unit((marked-.85f*target)/.15f);
        m_directionEvidence[side] = std::lerp(m_directionEvidence[side], match,
            match > m_directionEvidence[side] ? (m_enhancedUsb ? .80f : .40f) : .18f);
    }
    for (int k = 9; k < Bins-1; ++k) {
        auto &b = m_bins[k];
        float selected = 0.f;
        for (int j = 0; j < 2; ++j) {
            // The blocked beam loses its directional discrimination at low
            // frequency. Carry broadband evidence into those bins only.
            const float local = .5f*b.markedShare[j] + .25f*(m_bins[k-1].markedShare[j]+m_bins[k+1].markedShare[j]);
            const float broad = m_directionEvidence[j];
            const float coverage = unit((local - .025f) / .20f);
            const float unresolved = unit((95.f - float(k))/75.f);
            const float confirmed = m_enhancedUsb
                ? std::max(broad, coverage * unit((local - .08f) / .24f) * (1.f-unresolved))
                : broad * std::lerp(.70f + .30f*coverage, 1.f, unresolved);
            const float level = m_enhancedUsb ? std::sqrt(.5f*m_strength[j]) : unit(m_strength[j]);
            selected = std::max(selected, level * confirmed);
        }
        const bool released = m_enhancedUsb && selected < .025f;
        const float attack = m_enhancedUsb ? .85f : .40f;
        b.selected = std::lerp(b.selected, selected,
                               selected > b.selected ? attack : (released ? .45f : .16f));
    }
    if (m_enhancedUsb) updateSelection();
    float referenceSum = 0;
    if (m_enhancedUsb && !m_age) {
        const float axis = m_axisVote/std::max(Epsilon,m_axisWeight);
        m_targetAlignment = std::lerp(m_targetAlignment, axis, axis > m_targetAlignment ? .42f : .13f);
        m_broadGain = unit((.134f-m_targetAlignment)/.068f);
        for (int j = 0; j < int(m_lagVote.size()); ++j)
            m_lagEvidence[j] = std::lerp(m_lagEvidence[j], m_lagVote[j], .13f);
        const int peak = int(std::max_element(m_lagEvidence.begin(),m_lagEvidence.end()) - m_lagEvidence.begin());
        if (m_usbLag < 0 || m_referenceLock < .24f || m_lagEvidence[peak] > 1.16f*m_lagEvidence[m_usbLag])
            m_usbLag = peak;
        // Compare the best common USB/array delay to non-adjacent lags.
        // High chance coherence across every lag is not a broadband lock.
        float background = 0.f;
        int otherLags = 0;
        for (int j = 0; j < int(m_lagEvidence.size()); ++j) {
            if (std::abs(j - peak) <= 2) continue;
            background += m_lagEvidence[j];
            ++otherLags;
        }
        const float support = unit((m_lagEvidence[peak] - 1.25f * background / otherLags - 15.f) / 18.f);
        const float trust = unit((.59f-m_targetAlignment)/.24f);
        const float confidence = support * trust;
        m_referenceLock = std::lerp(m_referenceLock, confidence, confidence > m_referenceLock ? .68f : .40f);
    }
    if (receiving() && (!m_enhancedUsb || !m_age)) {
        for (int k = 9; k < Bins-1; ++k) {
            auto &b = m_bins[k];
            b.refLinePower = std::lerp(b.refLinePower, std::norm(b.latest), .25f);
            b.outputLinePower = std::lerp(b.outputLinePower, std::norm(output[k]), .35f);
            referenceSum += b.refLinePower;
        }
    }
    // Smooth directional evidence across adjacent bins and several hops. A
    // quiet consonant can have high directional agreement at low absolute SPL.
    float speechPower = 0, strongest = 0, supportSum = 0;
    for (int k = 2; k < Bins-2; ++k) {
        auto &b = m_bins[k];
        const float nearby = .40f*b.targetFraction + .20f*(m_bins[k-1].targetFraction+m_bins[k+1].targetFraction)
            + .10f*(m_bins[k-2].targetFraction+m_bins[k+2].targetFraction);
        b.speechSupport = std::lerp(b.speechSupport, nearby, nearby > b.speechSupport ? .55f : .19f);
        if (k >= 30 && k <= 340) {
            const float evidence = unit((b.speechSupport-.34f)/.48f);
            const float share = std::norm(output[k])*evidence;
            speechPower += share;
            strongest = std::max(strongest, share);
            supportSum += evidence;
        }
    }
    // Track the talker's recent level only with distributed spatial evidence.
    // Narrow persistent interference must not set the gain for weak syllables.
    const float distributed = unit((speechPower/std::max(Epsilon,strongest)-2.f)/5.f)
        * unit((supportSum-9.f)/24.f);
    m_speechPower = std::lerp(m_speechPower, speechPower, .52f);
    m_recentSpeechPower = std::max(m_recentSpeechPower*.993f, m_speechPower*distributed);
    const float quiet = unit((m_recentSpeechPower-m_speechPower) / std::max(Epsilon,m_recentSpeechPower));
    const float peakSupport = persistentPeakSupport();
    const float syllableGain = .65f*distributed*quiet;
    const float overrideLevel = unit(5.f * std::max(m_overlap[0]*m_strength[0], m_overlap[1]*m_strength[1]));
    for (int k = 9; k < std::min(Bins-1, static_cast<int>(output.size())-1); ++k) {
        auto &b = m_bins[k];
        float lineCut = 0, lineEvidence = 0;
        if (receiving() && (!m_enhancedUsb || !m_age) && k >= 14 && k < Bins-9 && m_inputDb > -84.f) {
            float refShoulder = 0, outputShoulder = 0;
            for (int d = 4; d <= 8; ++d) {
                refShoulder += .1f * (m_bins[k-d].refLinePower + m_bins[k+d].refLinePower);
                outputShoulder += .1f * (m_bins[k-d].outputLinePower + m_bins[k+d].outputLinePower);
            }
            const float refContrast = b.refLinePower / std::max({Epsilon,refShoulder,referenceSum*.000025f});
            const float visible = unit((refContrast-3.f)/6.f);
            b.lineLock = std::lerp(b.lineLock, visible, visible > b.lineLock ? .035f : .12f);
            const float excess = 10.f * std::log10(std::max(1.f,b.outputLinePower/std::max(Epsilon,outputShoulder)));
            // A persistent external line may survive even at small angular separation.
            // Only remove the narrow excess above the local output continuum.
            lineEvidence = unit((b.lineLock-.55f)/.32f) * b.lineSpatial;
            lineCut = std::clamp(excess-1.5f,0.f,15.f) * lineEvidence;
            if (m_enhancedUsb) lineCut = std::max(lineCut, toneCutDb(b, refContrast, excess, peakSupport));
        }
        const float broadCut = .8f*b.usbCut + .1f*(m_bins[k-1].usbCut + m_bins[k+1].usbCut);
        for (int side = 0; side < 2; ++side) {
            const float local = unit((b.markedShare[side]-.6f*b.targetShare[side]-.025f)/.23f);
            const float distinct = unit((1.f-std::norm(b.targetLeak[side]))/.20f);
            const float cut = 18.f * m_strength[side] * m_directionEvidence[side] * local * distinct;
            const float noiseShare = b.residualShare[side];
            const float budget = -10.f*std::log10(std::max(.025f,1.f-noiseShare));
            b.arrayCut = std::max(b.arrayCut, std::min(cut, budget));
        }
        b.abGain = follow(b.abGain, std::pow(10.f, -b.arrayCut/20.f));
        const float targetUsb = std::pow(10.f, -std::max(broadCut,lineCut)/20.f);
        if (m_enhancedUsb && targetUsb > b.usbGain) {
            // Protect target onsets and promptly release an unavailable input.
            const float release = m_age ? .58f : .17f+.50f*unit((b.targetFraction-.3f)/.6f);
            b.usbGain = std::lerp(b.usbGain, targetUsb, release);
        } else b.usbGain = follow(b.usbGain, targetUsb);
        if (m_enhancedUsb) {
            b.abGain = std::lerp(b.abGain, 1.f, b.selection.directArrival);
            b.usbGain = std::lerp(b.usbGain, 1.f, b.selection.directArrival);
        }
        const float power = std::norm(output[k]);

        const float cleanup = std::abs(output[k]) / std::max(1.e-12f,std::abs(b.residualNow));
        const float voiceBand = unit((k-20.f)/26.f)*unit((470.f-k)/120.f);
        const float support = unit((b.speechSupport-.36f)/.52f) * voiceBand;
        const float sideGain = std::lerp(b.abGain, 1.f, .68f*support);
        const Complex predictedSide = output[k] - cleanup*b.sidePrediction;
        const Complex baseline = sideGain * (std::norm(predictedSide) < power ? predictedSide : output[k]);
        abPower += std::norm(baseline);
        Complex withUsb = m_enhancedUsb
            ? b.usbGain * (baseline - sideGain*cleanup*b.cancellation*b.blockedNow)
            : b.usbGain * (output[k] - cleanup*b.cancellation*b.blockedNow);
        if (m_age == 0) {
            // A persistent machine tone advances by a predictable phase per hop.
            // USB estimates only that increment. The complex amplitude and phase
            // come from the array output, so no shared microphone clock is needed.
            const int prior = (m_slot+History-1)%History;
            const Complex previous = m_enhancedUsb && !m_usbValid[prior] ? Complex{} : b.usb[prior];
            b.phaseCorrelation = .86f*b.phaseCorrelation + .14f*b.latest*std::conj(previous);
            b.previousLinePower = std::lerp(b.previousLinePower, std::norm(previous), .14f);
            b.currentLinePower = std::lerp(b.currentLinePower, std::norm(b.latest), .14f);
            const float coherent = unit(std::norm(b.phaseCorrelation) /
                std::max(Epsilon*Epsilon, b.previousLinePower*b.currentLinePower));
            const Complex advance = b.phaseCorrelation / std::max(Epsilon,std::abs(b.phaseCorrelation));
            const Complex estimate = advance*b.lineEstimate;
            const Complex tonal = b.usbGain * (output[k] - .92f*estimate);
            const float mix = std::norm(tonal) < std::norm(withUsb)
                ? lineEvidence*unit((coherent-.80f)/.17f) : 0.f;
            b.lineEstimate = .86f*estimate + .14f*output[k];
            withUsb += mix * (tonal - withUsb);
        }
        output[k] = std::norm(withUsb) < std::norm(baseline) ? withUsb : baseline;
        const float finalBinPower = std::norm(output[k]);
        finalPower += finalBinPower;
        // Retain the time-frequency grid and boost only directional speech
        // partially lost to the upstream cleanup. Keep the boost common to
        // both USB switch positions and bounded even in very quiet scenes.
        const float recovery = std::min(.52f, std::max(0.f, 1.f/std::max(.25f,cleanup)-1.f));
        float desired = 1.f + support * (recovery + syllableGain);
        if (m_enhancedUsb) {
            const auto &state = b.selection;
            desired = 1.f + (desired-1.f) * (1.f - state.interference);
            desired += .46f * state.recovery * (1.f - state.interference);
        }
        b.speechGain = std::lerp(b.speechGain, desired, desired > b.speechGain ? .58f : .22f);
        output[k] *= b.speechGain;
        if (m_enhancedUsb) {
            // Charge earlier suppression against this budget. Two observations of
            // the same nuisance never request two additional full-depth notches.
            auto &s = b.selection;
            const float already = -10.f * std::log10(std::clamp(finalBinPower /
                std::max(Epsilon, power), 1.e-5f, 1.f));
            // Smooth the *total* request first. Credit instantaneous
            // attenuation already contributed by the prediction stage.
            s.gainDb = std::lerp(s.gainDb, s.lossDb, s.lossDb < s.gainDb ? .46f+.49f*s.recovery : .76f)
                * (1.f - s.directArrival);
            // A large input at B may have been nulled already. Correlation
            // with the target after blocking the off-axis component survives
            // even on weak word endings. Relax only the second suppression
            // stage and leave deliberate manual overlap and rumble intact.
            const float voice = .65f*b.speechSupport + .35f*b.targetFraction;
            const float presence = unit((voice-.16f)/.32f);
            const float speechRange = unit((k-20.f)/35.f) * unit((620.f-k)/150.f);
            const float exposed = unit((m_rejectionDb-20.f)/4.f) * (1.f-overrideLevel);
            const float remaining = std::max(0.f, s.gainDb - already);
            const float protectedDb = std::min(remaining, 6.f) * (1.f-presence*speechRange);
            const float extra = std::lerp(remaining, protectedDb, exposed) + lowFrequencyCutDb(k);
            output[k] *= std::pow(10.f, -.05f * extra);
        }
    }
    if (m_enhancedUsb) {
        preserveTimbre(output, overrideLevel);
        softenExcess(output, overrideLevel);
    }
    const float delta = abPower > Epsilon ? float(10*std::log10(abPower/std::max(double(Epsilon),finalPower))) : 0.f;
    m_marginalDb = std::lerp(m_marginalDb,std::max(0.f,delta),.16f);
}
} // namespace MicArray
