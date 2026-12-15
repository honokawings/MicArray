#pragma once

#include "media/livedirectionalbeamformer.h"
#include "media/livebackgroundsuppressor.h"
#include "media/liveresidualreferences.h"
#include "media/livespeechpostfilter.h"

#include <memory>

#include <QByteArray>
#include <QSharedPointer>
#include <QString>
#include <QVector>

#include <complex>
#include <vector>

namespace MicArray {

class SpatialSpeechProfile
{
public:
    static QSharedPointer<const SpatialSpeechProfile> load(
        const QString &path, QString *error = nullptr);

    static QString liveKey() { return QStringLiteral("builtin:live-direction"); }
    static QString speechKey() { return QStringLiteral("builtin:live-speech"); }
    static QString manualKey() { return QStringLiteral("builtin:live-markers"); }
    static QString clarityKey() { return QStringLiteral("builtin:live-clarity"); }
    static bool isMarkerKey(const QString &key)
    {
        return key == manualKey() || key == clarityKey();
    }
    static bool isLiveKey(const QString &key)
    {
        return key == liveKey() || key == speechKey() || isMarkerKey(key);
    }
    static QSharedPointer<const SpatialSpeechProfile> live(bool speech = false, bool manual = false, bool clarity = false);

    int sampleRate() const { return m_sampleRate; }
    int fftSize() const { return m_fftSize; }
    int hopSize() const { return m_hopSize; }

private:
    friend class SpatialSpeechFilter;
    SpatialSpeechProfile() = default;

    bool m_live = false;
    bool m_speech = false;
    bool m_markers = false;
    bool m_clarity = false;
    int m_sampleRate = 0;
    int m_fftSize = 0;
    int m_hopSize = 0;
    std::vector<int> m_lags;
    std::vector<int> m_activeBins;
    std::vector<std::complex<float>> m_weights;
};

class SpatialSpeechFilter
{
public:
    void setProfile(const QSharedPointer<const SpatialSpeechProfile> &profile);
    void reset();
    void setDirection(double azimuth, double elevation);

    void setReferences(ContinuousDirectionTarget a, ContinuousDirectionTarget b1,
                       ContinuousDirectionTarget b2, double coefficient1, double coefficient2);
    void setVoiceBalance(int trebleSofteningPercent, int vowelRecoveryPercent)
    {
        if (m_references)
            m_references->setVoiceBalance(trebleSofteningPercent, vowelRecoveryPercent);
    }
    void appendExternalReference(std::span<const float> samples);
    void clearExternalReference();
    bool referenceReceiving() const { return m_references && m_references->receiving(); }
    std::array<float, 3> directionCoverage() const
    {
        return m_references ? m_references->coverage() : std::array<float, 3>{};
    }
    float referenceAttenuationDb() const { return m_references ? m_references->marginalDb() : 0.f; }
    float referenceLevelDbfs() const { return m_references ? m_references->inputDbfs() : -120.f; }

    // Raw48 signed 24-bit samples in little-endian 32-bit slots, interleaved by sample.
    QVector<float> process(const QByteArray &payload);
    QVector<float> flush();

private:
    void finishHop(QVector<float> &output);
    void fftInPlace();
    void synthesize(std::vector<float> &overlap);
    void advance(QVector<float> &output);

    QSharedPointer<const SpatialSpeechProfile> m_profile;
    void configureLiveProcessing();
    LiveDirectionalBeamformer m_directional;
    LiveBackgroundSuppressor m_background;
    std::unique_ptr<LiveResidualReferences> m_references;
    std::vector<float> m_usbRing;
    int m_usbWrite = 0, m_usbCount = 0, m_usbPending = 0;
    std::unique_ptr<LiveSpeechPostfilter> m_speech;
    std::vector<float> m_levelReference;
    std::vector<std::complex<float>> m_commonLevelSpectrum;
    std::vector<float> m_input;
    std::vector<float> m_window;
    std::vector<float> m_overlap;
    std::vector<int> m_reversed;
    std::vector<std::complex<float>> m_twiddles;
    std::vector<std::complex<float>> m_fft;
    std::vector<std::complex<float>> m_spectra;
    std::vector<std::complex<float>> m_outputSpectrum;
    int m_write = 0;
    int m_currentSpectrum = 0;
    int m_pending = 0;
    qint64 m_hops = 0;
    qint64 m_received = 0;
    qint64 m_emitted = 0;
};

} // namespace MicArray
