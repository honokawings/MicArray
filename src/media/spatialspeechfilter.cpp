#include "media/spatialspeechfilter.h"

#include "media/audioframedecoder.h"

#include <QFile>
#include <QtEndian>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <numbers>

namespace MicArray {
namespace {

constexpr int Channels = AudioFrameDecoder::ChannelCount;
constexpr int MaxLag = 16;
constexpr int MaxFft = 8192;
constexpr int HeaderBytes = 28;
constexpr float SampleScale = 1.0f / 8388608.0f;
using Complex = std::complex<float>;

Complex multiply(Complex a, Complex b)
{
    return {a.real() * b.real() - a.imag() * b.imag(),
            a.real() * b.imag() + a.imag() * b.real()};
}

} // namespace

QSharedPointer<const SpatialSpeechProfile> SpatialSpeechProfile::load(
    const QString &path, QString *error)
{
    const auto fail = [error](const QString &message) {
        if (error) {
            *error = message;
        }
        return QSharedPointer<const SpatialSpeechProfile>{};
    };
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return fail(file.errorString());
    }
    const QByteArray header = file.read(HeaderBytes);
    if (header.size() != HeaderBytes || std::memcmp(header.constData(), "MSPF0001", 8) != 0) {
        return fail(QStringLiteral("空间滤波配置的文件头无效。"));
    }
    const auto field = [&header](int index) {
        return qFromLittleEndian<quint32>(header.constData() + 8 + index * 4);
    };
    const auto sampleRate = field(0);
    const auto channels = field(1);
    const auto fftSize = field(2);
    const auto hop = field(3);
    const auto count = field(4);
    if (sampleRate != AudioFrameDecoder::DefaultSampleRate || channels != Channels
        || fftSize < 512 || fftSize > MaxFft || !std::has_single_bit(fftSize)
        || hop != fftSize / 4 || count == 0 || count > MaxLag + 1) {
        return fail(QStringLiteral("空间滤波配置的采样率、通道数或窗参数无效。"));
    }
    const qsizetype bins = fftSize / 2 + 1;
    const qsizetype weights = count * bins * Channels;
    const qsizetype bodySize = count * 4 + weights * 8;
    if (file.size() != HeaderBytes + bodySize) {
        return fail(QStringLiteral("空间滤波配置长度无效。"));
    }
    const QByteArray body = file.read(bodySize);
    if (body.size() != bodySize) {
        return fail(QStringLiteral("无法完整读取空间滤波配置。"));
    }
    const char *bytes = body.constData();
    auto profile = QSharedPointer<SpatialSpeechProfile>(new SpatialSpeechProfile);
    profile->m_sampleRate = static_cast<int>(sampleRate);
    profile->m_fftSize = static_cast<int>(fftSize);
    profile->m_hopSize = static_cast<int>(hop);
    for (quint32 index = 0; index < count; ++index, bytes += 4) {
        const quint32 lag = qFromLittleEndian<quint32>(bytes);
        if (lag > MaxLag || (index == 0 && lag != 0)
            || (index != 0 && lag <= static_cast<quint32>(profile->m_lags.back()))) {
            return fail(QStringLiteral("空间滤波配置的帧偏移无效。"));
        }
        profile->m_lags.push_back(static_cast<int>(lag));
    }
    std::vector<bool> active(bins, false);
    profile->m_weights.resize(weights);
    for (qsizetype index = 0; index < weights; ++index, bytes += 8) {
        const float real = std::bit_cast<float>(qFromLittleEndian<quint32>(bytes));
        const float imaginary = std::bit_cast<float>(qFromLittleEndian<quint32>(bytes + 4));
        if (!std::isfinite(real) || !std::isfinite(imaginary)
            || std::abs(real) > 10000.0f || std::abs(imaginary) > 10000.0f) {
            return fail(QStringLiteral("空间滤波配置含无效系数。"));
        }
        profile->m_weights[index] = {real, imaginary};
        if (real != 0.0f || imaginary != 0.0f) {
            active[(index / Channels) % bins] = true;
        }
    }
    for (qsizetype bin = 0; bin < bins; ++bin) {
        if (active[bin]) {
            profile->m_activeBins.push_back(static_cast<int>(bin));
        }
    }
    if (profile->m_activeBins.empty()) {
        return fail(QStringLiteral("空间滤波配置中没有有效频点。"));
    }
    if (error) {
        error->clear();
    }
    return profile;
}

QSharedPointer<const SpatialSpeechProfile> SpatialSpeechProfile::live(bool speech, bool manual, bool clarity)
{
    auto profile = QSharedPointer<SpatialSpeechProfile>(new SpatialSpeechProfile);
    profile->m_live = true;
    profile->m_speech = speech || manual || clarity;
    profile->m_markers = manual || clarity;
    profile->m_clarity = clarity;
    profile->m_sampleRate = LiveDirectionalBeamformer::SampleRate;
    profile->m_fftSize = LiveDirectionalBeamformer::FftSize;
    profile->m_hopSize = profile->m_fftSize / 4;
    profile->m_lags = {0};
    for (int bin = 1; bin < profile->m_fftSize / 2; ++bin) {
        const double hz = double(bin * profile->m_sampleRate) / profile->m_fftSize;
        if (hz > 95 && hz < 8200) profile->m_activeBins.push_back(bin);
    }
    return profile;
}

void SpatialSpeechFilter::setDirection(double azimuth, double elevation)
{
    if (m_profile && m_profile->m_live && m_directional.setDirection(azimuth, elevation)) {
        m_background.reset();
        if (m_speech) m_speech->reset();
    }
}

void SpatialSpeechFilter::setReferences(ContinuousDirectionTarget a, ContinuousDirectionTarget b1,
                                        ContinuousDirectionTarget b2, double coefficient1, double coefficient2)
{
    if (m_profile && m_profile->m_markers) {
        m_directional.focusSide(0, b1.azimuthDegrees, b1.elevationDegrees, float(coefficient1 * .2));
        m_directional.focusSide(1, b2.azimuthDegrees, b2.elevationDegrees, float(coefficient2 * .2));
    }
    if (m_references) m_references->configure(a, b1, b2, coefficient1, coefficient2);
}

void SpatialSpeechFilter::clearExternalReference()
{
    m_usbWrite = m_usbCount = m_usbPending = 0;
    if (m_references) m_references->clearExternal();
}

void SpatialSpeechFilter::appendExternalReference(std::span<const float> samples)
{
    if (!m_references) return;
    const int size = m_profile->m_fftSize;
    for (float sample : samples) {
        m_usbRing[m_usbWrite] = std::isfinite(sample) ? sample : 0.f;
        m_usbWrite = (m_usbWrite + 1) & (size - 1);
        m_usbCount = std::min(size, m_usbCount + 1);
        if (++m_usbPending < m_profile->m_hopSize) continue;
        m_usbPending = 0;
        if (m_usbCount < size) continue;
        double energy = 0;
        for (int i = 0; i < size; ++i) {
            const float value = m_usbRing[(m_usbWrite + i) & (size - 1)];
            m_fft[m_reversed[i]] = {value * m_window[i], 0.f};
            energy += value * value;
        }
        fftInPlace();
        m_references->externalFrame(m_fft, float(std::sqrt(energy/size)));
    }
}

void SpatialSpeechFilter::setProfile(const QSharedPointer<const SpatialSpeechProfile> &profile)
{
    if (m_profile == profile) {
        return;
    }
    if (m_profile && profile && m_profile->m_live && profile->m_live) {
        if (profile->m_speech != m_profile->m_speech)
            m_speech = profile->m_speech ? std::make_unique<LiveSpeechPostfilter>() : nullptr;
        if (m_profile->m_markers != profile->m_markers) {
            // The beam basis changes. Discard statistics tied to the old residual,
            // while keeping pending samples, overlap-add and monitor timing intact.
            m_background.reset();
            if (m_speech) m_speech->reset();
            if (m_references) m_references->reset();
            m_usbWrite = m_usbCount = m_usbPending = 0;
        }
        m_profile = profile;
        configureLiveProcessing();
        return;
    }
    m_profile = profile;
    m_speech = profile && profile->m_speech ? std::make_unique<LiveSpeechPostfilter>() : nullptr;
    const int size = m_profile ? m_profile->m_fftSize : 0;
    const int historySize = m_profile ? m_profile->m_lags.back() + 1 : 0;
    const int bins = size == 0 ? 0 : size / 2 + 1;
    const bool live = m_profile && m_profile->m_live;
    m_directional.configure(live ? m_profile->m_activeBins.front() : 0,
                            live ? m_profile->m_activeBins.back() : -1);
    m_references = live ? std::make_unique<LiveResidualReferences>() : nullptr;
    configureLiveProcessing();
    m_usbRing.resize(live ? size : 0);
    m_input.resize(size * Channels);
    m_window.resize(size);
    m_overlap.resize(size);
    m_levelReference.resize(live ? size : 0);
    m_reversed.resize(size);
    m_twiddles.resize(size / 2);
    m_fft.resize(size);
    m_spectra.resize(historySize * bins * Channels);
    m_outputSpectrum.assign(bins, {});
    m_commonLevelSpectrum.assign(live ? bins : 0, {});
    for (int i = 0; i < size; ++i) {
        m_window[i] = static_cast<float>(std::sin(std::numbers::pi * i / size));
        m_reversed[i] = i == 0 ? 0 : (m_reversed[i / 2] >> 1) | ((i & 1) * (size / 2));
    }
    for (int i = 0; i < size / 2; ++i) {
        const double phase = -2.0 * std::numbers::pi * i / size;
        m_twiddles[i] = {static_cast<float>(std::cos(phase)), static_cast<float>(std::sin(phase))};
    }
    reset();
}

void SpatialSpeechFilter::configureLiveProcessing()
{
    const bool markers = m_profile && m_profile->m_markers;
    m_directional.setClarity(markers);
    if (m_speech) m_speech->setEnhanced(markers);
    if (m_references) m_references->setEnhancedUsb(markers);
}

void SpatialSpeechFilter::reset()
{
    m_directional.reset();
    if (m_references) m_references->reset();
    clearExternalReference();
    if (m_speech) m_speech->reset();
    m_background.reset();
    std::fill(m_levelReference.begin(), m_levelReference.end(), 0.0f);
    std::fill(m_input.begin(), m_input.end(), 0.0f);
    std::fill(m_overlap.begin(), m_overlap.end(), 0.0f);
    std::fill(m_spectra.begin(), m_spectra.end(), Complex());
    m_write = 0;
    m_currentSpectrum = 0;
    m_pending = 0;
    m_hops = 0;
    m_received = 0;
    m_emitted = 0;
}

QVector<float> SpatialSpeechFilter::process(const QByteArray &payload)
{
    if (!m_profile || payload.size() % AudioFrameDecoder::BytesPerSamplePoint != 0) {
        return {};
    }
    QVector<float> output;
    const char *sample = payload.constData();
    const int size = m_profile->m_fftSize;
    const qsizetype points = payload.size() / AudioFrameDecoder::BytesPerSamplePoint;
    for (qsizetype i = 0; i < points; ++i) {
        for (int channel = 0; channel < Channels; ++channel, sample += sizeof(qint32)) {
            const qint32 value = qFromLittleEndian<qint32>(sample);
            m_input[channel * size + m_write] =
                std::clamp(static_cast<float>(value) * SampleScale, -1.0f, 1.0f);
        }
        ++m_received;
        advance(output);
    }
    return output;
}

QVector<float> SpatialSpeechFilter::flush()
{
    QVector<float> output;
    if (!m_profile || m_received == m_emitted) {
        return output;
    }
    const int size = m_profile->m_fftSize;
    output.reserve(m_received - m_emitted);
    while (m_emitted < m_received) {
        for (int channel = 0; channel < Channels; ++channel) {
            m_input[channel * size + m_write] = 0.0f;
        }
        advance(output);
    }
    reset();
    return output;
}

void SpatialSpeechFilter::advance(QVector<float> &output)
{
    m_write = (m_write + 1) & (m_profile->m_fftSize - 1);
    if (++m_pending == m_profile->m_hopSize) {
        finishHop(output);
        m_pending = 0;
    }
}

void SpatialSpeechFilter::fftInPlace()
{
    const int size = m_profile->m_fftSize;
    for (int length = 2; length <= size; length *= 2) {
        const int half = length / 2;
        const int stride = size / length;
        for (int start = 0; start < size; start += length) {
            for (int i = 0; i < half; ++i) {
                const Complex even = m_fft[start + i];
                const Complex odd = multiply(m_fft[start + i + half], m_twiddles[i * stride]);
                m_fft[start + i] = even + odd;
                m_fft[start + i + half] = even - odd;
            }
        }
    }
}

void SpatialSpeechFilter::finishHop(QVector<float> &output)
{
    const int size = m_profile->m_fftSize;
    const int hop = m_profile->m_hopSize;
    const int half = size / 2;
    const int spectrumSize = (half + 1) * Channels;
    const int historySize = m_profile->m_lags.back() + 1;
    Complex *current = m_spectra.data() + m_currentSpectrum * spectrumSize;

    // Pack two real microphone signals into one complex FFT.
    for (int channel = 0; channel < Channels; channel += 2) {
        const float *first = m_input.data() + channel * size;
        const float *second = first + size;
        for (int i = 0; i < size; ++i) {
            const int input = (m_write + i) & (size - 1);
            const float window = m_window[i];
            m_fft[m_reversed[i]] = {first[input] * window, second[input] * window};
        }
        fftInPlace();
        for (const int bin : m_profile->m_activeBins) {
            const Complex forward = m_fft[bin];
            const Complex backward = std::conj(m_fft[(size - bin) & (size - 1)]);
            const Complex difference = (forward - backward) * 0.5f;
            current[bin * Channels + channel] = (forward + backward) * 0.5f;
            current[bin * Channels + channel + 1] = {difference.imag(), -difference.real()};
        }
    }

    if (m_profile->m_live) {
        m_directional.updateTargetPresence(current);
        m_references->beginFrame();
    }
    const float deepRejection = m_profile->m_markers ? m_references->deepRejection() : 0.f;
    for (const int bin : m_profile->m_activeBins) {
        if (m_profile->m_live) {
            m_outputSpectrum[bin] = m_directional.process(bin, current + bin * Channels,
                static_cast<int>(m_hops % 6), m_speech.get(),
                m_profile->m_markers ? m_references->selectedFraction(bin, !m_profile->m_clarity) : 1.f,
                m_profile->m_markers ? &m_commonLevelSpectrum[bin] : nullptr, deepRejection);
            m_references->observe(bin, current + bin * Channels, m_outputSpectrum[bin]);
            continue;
        }
        Complex sum;
        for (size_t i = 0; i < m_profile->m_lags.size(); ++i) {
            const int slot = (m_currentSpectrum + historySize - m_profile->m_lags[i]) % historySize;
            const Complex *input = m_spectra.data() + slot * spectrumSize + bin * Channels;
            const Complex *weight = m_profile->m_weights.data() + i * spectrumSize + bin * Channels;
            for (int channel = 0; channel < Channels; ++channel) {
                sum += multiply(input[channel], weight[channel]);
            }
        }
        m_outputSpectrum[bin] = sum;
    }
    m_currentSpectrum = (m_currentSpectrum + 1) % historySize;

    if (m_profile->m_live) {
        // Keep the listening gain on the original level so it cannot undo floor suppression.
        if (m_profile->m_markers) m_outputSpectrum.swap(m_commonLevelSpectrum);
        synthesize(m_levelReference);
        if (m_profile->m_markers) m_outputSpectrum.swap(m_commonLevelSpectrum);
        m_background.process(m_outputSpectrum, m_directional.targetPresence());
        if (m_speech) m_speech->apply(m_outputSpectrum);
        m_references->apply(m_outputSpectrum);
    }
    synthesize(m_overlap);
    if (++m_hops >= size / hop && m_emitted < m_received) {
        const qsizetype count = std::min<qint64>(hop, m_received - m_emitted);
        const qsizetype offset = output.size();
        output.resize(offset + count);
        std::copy_n(m_overlap.begin(), count, output.begin() + offset);
        if (m_profile->m_live) m_directional.level(output.data() + offset, count, m_levelReference.data());
        m_emitted += count;
    }
    auto advanceOverlap = [size, hop](std::vector<float> &overlap) {
        std::memmove(overlap.data(), overlap.data() + hop, (size - hop) * sizeof(float));
        std::fill(overlap.end() - hop, overlap.end(), 0.0f);
    };
    advanceOverlap(m_overlap);
    if (m_profile->m_live) advanceOverlap(m_levelReference);
}

void SpatialSpeechFilter::synthesize(std::vector<float> &overlap)
{
    const int size = m_profile->m_fftSize;
    const int half = size / 2;
    // The real part of FFT(conjugated spectrum) yields the inverse after scaling.
    m_fft[0] = m_outputSpectrum[0].real();
    m_fft[m_reversed[half]] = m_outputSpectrum[half].real();
    for (int bin = 1; bin < half; ++bin) {
        m_fft[m_reversed[bin]] = std::conj(m_outputSpectrum[bin]);
        m_fft[m_reversed[size - bin]] = m_outputSpectrum[bin];
    }
    fftInPlace();
    constexpr float OverlapNormalization = 0.5f; // Four quarter-shifted sine windows.
    const float scale = OverlapNormalization / size;
    for (int i = 0; i < size; ++i) {
        overlap[i] += m_fft[i].real() * m_window[i] * scale;
    }
}

} // namespace MicArray
