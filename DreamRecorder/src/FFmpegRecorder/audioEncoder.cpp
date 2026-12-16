//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#include <FFmpegRecorder/audioEncoder.h>
#include <common/ffcore.hpp>
#include <DreamRecorder/DreamRecorderContext.h>

#include <algorithm>
#include <climits>
#include <utility>

using namespace Dream;

namespace {
    constexpr AVSampleFormat SAMPLER_FORMAT = AV_SAMPLE_FMT_FLTP;
    constexpr uint32_t MAX_PLANES = 8;
}

AudioEncoder::~AudioEncoder() {
    if (swrCtx_) {
        swr_free(&swrCtx_);
        swrCtx_ = nullptr;
    }

    if (audioFifo_) {
        av_audio_fifo_free(audioFifo_);
        audioFifo_ = nullptr;
    }

    if (converted_[0]) {
        av_freep(&converted_[0]);
    }
}

bool AudioEncoder::addStream(AVFormatContext& output, AVCodecID codecID) {
    if (!Encoder::addStream(output, codecID)) {
        return false;
    }

    stream_->time_base = AVRational{1, static_cast<int32_t>(param_.sampleRate)};

    swrCtx_ = swr_alloc_set_opts(nullptr,
        codecCtx_->channel_layout, SAMPLER_FORMAT, codecCtx_->sample_rate,
        codecCtx_->channel_layout, static_cast<AVSampleFormat>(param_.sampleFormat), codecCtx_->sample_rate,
        0, nullptr);
    if (!swrCtx_) {
        return false;
    }
    if (swr_init(swrCtx_) < 0) {
        return false;
    }

    audioFifo_ = av_audio_fifo_alloc(codecCtx_->sample_fmt, codecCtx_->channels, 1);
    if (!audioFifo_) {
        return false;
    }

    convertedSampleCount_ = DreamRecorderContext::AUDIO_BUFFER_SIZE / (param_.channels * av_get_bytes_per_sample(static_cast<AVSampleFormat>(param_.sampleFormat)));
    return av_samples_alloc(converted_, nullptr, codecCtx_->channels, convertedSampleCount_, SAMPLER_FORMAT, 0) >= 0;
}

bool AudioEncoder::initCodecContext(AVCodecID codecID) {
    if (param_.channels < 1 || param_.channels > MAX_PLANES) {
        av_log(nullptr, AV_LOG_ERROR, "AudioEncoder::initCodecContext param of channels out of range\n");
        return false;
    }

    const int64_t channelLayout = av_get_default_channel_layout(param_.channels);
    if (channelLayout <= 0 || av_get_bytes_per_sample(static_cast<AVSampleFormat>(param_.sampleFormat)) <= 0) {
        av_log(nullptr, AV_LOG_ERROR, "AudioEncoder::initCodecContext invalid PCM format or channel layout\n");
        return false;
    }

    codecCtx_->bit_rate = param_.bitRate;
    codecCtx_->sample_rate = param_.sampleRate;
    codecCtx_->sample_fmt = SAMPLER_FORMAT;
    codecCtx_->channels = param_.channels;
    codecCtx_->channel_layout = channelLayout;
    codecCtx_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    return true;
}

void AudioEncoder::threadFunc(std::stop_token st) {
    Encoder::threadFunc(st);
    av_log(nullptr, AV_LOG_INFO, "AudioEncoder::threadFunc exit\n");
}

bool AudioEncoder::pushData(const AudioFrameBuffer& buffer, uint64_t pts) {
    int inSampleCount = 0;
    if (!checkAudioBufferValid(buffer, inSampleCount)) {
        av_log(nullptr, AV_LOG_ERROR, "AudioEncoder::pushData invalid PCM buffer\n");
        return false;
    }

    std::lock_guard lock(mtx_);
    if (!converted_[0] || stopping_) {
        return false;
    }

    const int outputCapacity = swr_get_out_samples(swrCtx_, inSampleCount);
    const int fifoSize = av_audio_fifo_size(audioFifo_);
    if (outputCapacity < 0 || outputCapacity > INT_MAX - fifoSize) {
        return false;
    }

    if (outputCapacity > convertedSampleCount_) {
        uint8_t* enlarged[MAX_PLANES]{};
        if (av_samples_alloc(enlarged, nullptr, codecCtx_->channels, outputCapacity, SAMPLER_FORMAT, 0) < 0) {
            return false;
        }
        std::swap(enlarged, converted_);
        av_free(enlarged[0]);
        convertedSampleCount_ = outputCapacity;
    }

    if (outputCapacity > av_audio_fifo_space(audioFifo_) && av_audio_fifo_realloc(audioFifo_, fifoSize + outputCapacity) < 0) {
        av_log(nullptr, AV_LOG_ERROR, "AudioEncoder::pushData av_audio_fifo_realloc error\n");
        return false;
    }

    const uint8_t* inputPlanes[MAX_PLANES];
    std::copy_n(buffer.planes, MAX_PLANES, inputPlanes);
    const int convertedSampleCount = swr_convert(swrCtx_, converted_, convertedSampleCount_, inputPlanes, inSampleCount);
    if (convertedSampleCount < 0) {
        return false;
    }
    // 如果当前是第一帧，设置当前pts，避免只传一帧退出算不出来pts
    if (currentPts_ == AV_NOPTS_VALUE) {
        currentPts_ = av_rescale_q(pts, AV_TIME_BASE_Q, codecCtx_->time_base);
    }

    void* fifoPlanes[MAX_PLANES];
    std::copy_n(converted_, MAX_PLANES, fifoPlanes);
    if (convertedSampleCount > 0 && av_audio_fifo_write(audioFifo_, fifoPlanes, convertedSampleCount) != convertedSampleCount) {
        return false;
    }

    const int frameSize = codecCtx_->frame_size;
    while (av_audio_fifo_size(audioFifo_) >= frameSize) {
        int res = pushAudioFrame(frameSize);
        if (res < 0) {
            av_log(nullptr, AV_LOG_ERROR, "AudioEncoder::pushData pushAudioFrame error: %s\n", FFUtils::getError(res).c_str());
            return false;
        }
    }

    return true;
}

void AudioEncoder::close() {
    stop();

    std::lock_guard lock(mtx_);
    // 已经异常退出
    if (frameQue_.isClosed()) {
        av_audio_fifo_reset(audioFifo_);
        if (swrCtx_) {
            swr_free(&swrCtx_);
            swrCtx_ = nullptr;
        }
        return;
    }

    int res = flushSwr();
    if (res < 0) {
        av_log(nullptr, AV_LOG_ERROR, "AudioEncoder::close flushSwr error: %s\n", FFUtils::getError(res).c_str());
    }

    res = flushAudioFifo();
    if (res < 0) {
        av_log(nullptr, AV_LOG_ERROR, "AudioEncoder::close flushAudioFifo error: %s\n", FFUtils::getError(res).c_str());
        if (audioFifo_) {
            av_audio_fifo_reset(audioFifo_);
        }
    }

    Encoder::close();
}

bool AudioEncoder::checkAudioBufferValid(const AudioFrameBuffer& buffer, int& sampleCount) const {
    const auto format = static_cast<AVSampleFormat>(param_.sampleFormat);
    const int sampleBytes = av_get_bytes_per_sample(format);
    if (sampleBytes <= 0 || param_.channels == 0 || param_.channels > MAX_PLANES) {
        return false;
    }

    const bool planar = av_sample_fmt_is_planar(format);
    const uint32_t planeCount = planar ? param_.channels : 1;
    const uint64_t sampleBlockBytes = static_cast<uint64_t>(sampleBytes) * (planar ? 1 : param_.channels);
    const uint32_t planeBytes = buffer.planeBytes[0];
    if (!buffer.planes[0] || planeBytes == 0 || planeBytes % sampleBlockBytes != 0) {
        return false;
    }

    for (uint32_t i = 1; i < planeCount; ++i) {
        if (!buffer.planes[i] || buffer.planeBytes[i] != planeBytes) {
            return false;
        }
    }

    for (uint32_t i = planeCount; i < MAX_PLANES; ++i) {
        if (buffer.planes[i] || buffer.planeBytes[i] != 0) {
            return false;
        }
    }

    const uint64_t samples = planeBytes / sampleBlockBytes;
    if (samples > INT_MAX) {
        return false;
    }

    sampleCount = static_cast<int>(samples);
    return true;
}

int AudioEncoder::pushAudioFrame(int sampleCount) {
    if (sampleCount <= 0 || sampleCount > codecCtx_->frame_size || av_audio_fifo_size(audioFifo_) < sampleCount || currentPts_ == AV_NOPTS_VALUE) {
        return AVERROR(EINVAL);
    }

    AVFrame* frame = framePool_.get();
    if (!frame) {
        return AVERROR(ENOMEM);
    }

    frame->channels = codecCtx_->channels;
    frame->sample_rate = codecCtx_->sample_rate;
    frame->format = codecCtx_->sample_fmt;
    frame->channel_layout = codecCtx_->channel_layout;
    frame->nb_samples = sampleCount;
    int res = av_frame_get_buffer(frame, 0);
    if (res < 0) {
        framePool_.put(frame);
        return res;
    }

    void* fifoPlanes[MAX_PLANES]{};
    std::copy_n(frame->extended_data, frame->channels, fifoPlanes);
    const int readCount = av_audio_fifo_read(audioFifo_, fifoPlanes, sampleCount);
    if (readCount != sampleCount) {
        framePool_.put(frame);
        return res < 0 ? res : AVERROR_BUG;
    }

    frame->pts = currentPts_;
    currentPts_ += sampleCount;

    if (!frameQue_.push(frame)) {
        framePool_.put(frame);
        return AVERROR(EAGAIN);
    }

    return 0;
}

int AudioEncoder::flushSwr() {
    if (!swrCtx_ || !converted_[0] || !audioFifo_) {
        return AVERROR(EINVAL);
    }

    void* fifoPlanes[MAX_PLANES]{};
    std::copy_n(converted_, MAX_PLANES, fifoPlanes);

    while (true) {
        const int sampleCount = swr_convert(swrCtx_, converted_, convertedSampleCount_, nullptr, 0);
        if (sampleCount < 0) {
            return sampleCount;
        }
        if (sampleCount == 0) {
            // swr flush完毕
            return 0;
        }

        int res = av_audio_fifo_write(audioFifo_, fifoPlanes, sampleCount);
        if (res != sampleCount) {
            return res < 0 ? res : AVERROR_BUG;
        }
    }
}

int AudioEncoder::flushAudioFifo() {
    if (!audioFifo_ || !codecCtx_) {
        return AVERROR(EINVAL);
    }

    const int frameSize = codecCtx_->frame_size;
    int res = 0;

    while (av_audio_fifo_size(audioFifo_) >= frameSize) {
        res = pushAudioFrame(frameSize);
        if (res < 0) {
            return res;
        }
    }

    const int remainingSamples = av_audio_fifo_size(audioFifo_);
    if (remainingSamples > 0) {
        if (!(codecCtx_->codec->capabilities & AV_CODEC_CAP_SMALL_LAST_FRAME)) {
            return AVERROR(ENOSYS);
        }

        res = pushAudioFrame(remainingSamples);
        if (res < 0) {
            return res;
        }
    }

    return 0;
}
