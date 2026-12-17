//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#include <FFmpegRecorder/FFmpegRecorder.h>
#include <common/ffcore.hpp>

namespace {
    constexpr uint32_t VIDEO_QUE_SIZE = 5;
    constexpr uint32_t AUDIO_QUE_SIZE = 16;
}

using namespace Dream;

FFmpegRecorder::~FFmpegRecorder() {
    FFmpegRecorder::stop();
}

int FFmpegRecorder::start(const char* path, const VideoParam& videoParam, const AudioParam& audioParam) {
    std::unique_ptr<Muxer> mux = std::make_unique<Muxer>();
    auto[output, res] = mux->init(path);
    if (res < 0 || !output) {
        return res < 0 ? res : AVERROR_BUG;
    }

    std::unique_ptr<VideoEncoder> videoEncoder;
    std::unique_ptr<AudioEncoder> audioEncoder;
    if (videoParam.enable) {
        videoEncoder = std::make_unique<VideoEncoder>(videoParam, VIDEO_QUE_SIZE);
        if (!videoEncoder->prepare(AV_CODEC_ID_H264)) {
            videoEncoder = nullptr;
        }
    }

    if (audioParam.enable && audioParam.sampleFormat != SampleFormat::NONE) {
        audioEncoder = std::make_unique<AudioEncoder>(audioParam, AUDIO_QUE_SIZE);
        if (!audioEncoder->prepare(AV_CODEC_ID_AAC)) {
            audioEncoder = nullptr;
        }
    }

    if (!audioEncoder && !videoEncoder) {
        av_log(nullptr, AV_LOG_ERROR, "invalid media format!\n");
        return 1;
    }

    if (videoEncoder) {
        res = videoEncoder->attachStream(*output);
        if (res < 0) {
            return res;
        }
        videoEncoder->setNextHandler(mux.get());
    }
    if (audioEncoder) {
        res = audioEncoder->attachStream(*output);
        if (res < 0) {
            return res;
        }
        audioEncoder->setNextHandler(mux.get());
    }

    FFmpegRecorder paddRecorder{};
    paddRecorder.mux_ = std::move(mux);
    paddRecorder.videoEncoder_ = std::move(videoEncoder);
    paddRecorder.audioEncoder_ = std::move(audioEncoder);

    res = paddRecorder.mux_->writeHeader(path);
    if (res < 0) {
        return res;
    }

    paddRecorder.mux_->start();
    if (paddRecorder.videoEncoder_) {
        paddRecorder.videoEncoder_->start();
    }
    if (paddRecorder.audioEncoder_) {
        paddRecorder.audioEncoder_->start();
    }

    mux_ = std::move(paddRecorder.mux_);
    videoEncoder_ = std::move(paddRecorder.videoEncoder_);
    audioEncoder_ = std::move(paddRecorder.audioEncoder_);

    return 0;
}

void FFmpegRecorder::stop() {
    if (videoEncoder_) {
        videoEncoder_->stop();
    }

    if (audioEncoder_) {
        audioEncoder_->stop();
    }

    if (videoEncoder_) {
        videoEncoder_->close();
    }

    if (audioEncoder_) {
        audioEncoder_->close();
    }

    if (videoEncoder_) {
        videoEncoder_->exit();
        videoEncoder_ = nullptr;
    }

    if (audioEncoder_) {
        audioEncoder_->exit();
        audioEncoder_ = nullptr;
    }

    if (mux_) {
        mux_->close();
        mux_->exit();
        mux_ = nullptr;
    }
}

VideoFrameBuffer FFmpegRecorder::getVideoBuffer() {
    return videoEncoder_ ? videoEncoder_->getVideoBuffer() : VideoFrameBuffer{};
}

void FFmpegRecorder::commitVideoBuffer(const VideoFrameBuffer& buffer, uint64_t pts) {
    if (videoEncoder_) {
        videoEncoder_->commitVideoBuffer(buffer, pts);
    }
}

bool FFmpegRecorder::pushAudioData(const AudioFrameBuffer& buffer, uint64_t pts) {
    return audioEncoder_ ? audioEncoder_->pushData(buffer, pts) : false;
}
