//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#pragma once

#include <FFmpegRecorder/encoder.h>
#include <DreamRecorder/structs.h>

extern "C" {
    struct SwrContext;
    struct AVAudioFifo;
}

class AudioEncoder : public Encoder {
public:
    AudioEncoder(const Dream::AudioParam& param, uint32_t queSize) : Encoder(queSize), param_(param) {}
    ~AudioEncoder() override;

    bool addStream(AVFormatContext& output, AVCodecID codecID) override;
    bool initCodecContext(AVCodecID codecID) override;

    void threadFunc(std::stop_token st) override;

    bool pushData(const Dream::AudioFrameBuffer& buffer, uint64_t pts);

    void close() override;

private:
    bool checkAudioBufferValid(const Dream::AudioFrameBuffer& buffer, int& sampleCount) const;

    int pushAudioFrame(int sampleCount);
    int flushSwr();
    int flushAudioFifo();

private:
    Dream::AudioParam param_;
    SwrContext* swrCtx_ = nullptr;

    AVAudioFifo* audioFifo_ = nullptr;
    int64_t currentPts_ = AV_NOPTS_VALUE;
    uint8_t* converted_[8] = {};
    int convertedSampleCount_ = 0;
};
