#pragma once

#include "media/audioframedecoder.h"

#include <QByteArray>
#include <QString>
#include <QVector>

#include <array>

namespace MicArray {

struct NoiseReductionInputFrame {
    bool valid = false;
    QString error;
    std::array<QVector<float>, 4> channels;
};

class NoiseReductionFrameDecoder
{
public:
    NoiseReductionInputFrame decode(const QByteArray &payload,
                                    AudioFrameDecoder::ElementEnergy *elementEnergy = nullptr) const;
};

} // namespace MicArray
