#include "media/noisereductionframedecoder.h"

#include "media/audioframedecoder.h"

namespace MicArray {

NoiseReductionInputFrame NoiseReductionFrameDecoder::decode(
    const QByteArray &payload, AudioFrameDecoder::ElementEnergy *elementEnergy) const
{
    NoiseReductionInputFrame frame;
    if (payload.size() != AudioFrameDecoder::FramePayloadBytes) {
        frame.error =
            QStringLiteral("Expected 38400-byte raw noise-reduction payload, got %1 bytes")
                .arg(payload.size());
        return frame;
    }

    for (QVector<float> &channel : frame.channels) {
        channel.reserve(AudioFrameDecoder::SamplesPerFrame);
    }
    for (int samplePoint = 0;
         samplePoint < AudioFrameDecoder::SamplesPerFrame;
         ++samplePoint) {
        const int sampleBase =
            samplePoint * AudioFrameDecoder::BytesPerSamplePoint;
        const int count = elementEnergy ? AudioFrameDecoder::ChannelCount : 4;
        for (int channel = 0; channel < count; ++channel) {
            const int offset =
                sampleBase + channel * AudioFrameDecoder::BytesPerChannel;
            const float value = AudioFrameDecoder::normalizedSample(payload.constData() + offset);
            if (elementEnergy) {
                (*elementEnergy)[channel] += value * value;
            }
            if (channel < 4) {
                frame.channels[channel].append(value);
            }
        }
    }
    frame.valid = true;
    return frame;
}

} // namespace MicArray
