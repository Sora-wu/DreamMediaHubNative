//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#include <FFmpegPlayer/videoDecodec.h>
#include <FFmpegPlayer/mediaClock.h>
#include <DreamPlayer/structs.h>

#include <algorithm>

using namespace Dream;

namespace {
    constexpr int64_t SEEK_PREVIEW_SPACING_US = 40000;
    constexpr AVPixelFormat PIXEL_FORMAT = AV_PIX_FMT_YUV420P;
    constexpr double SYNC_THRESHOLD_MIN = 0.04;
    constexpr double SYNC_THRESHOLD_MAX = 0.1;
    constexpr double SYNC_FRAMEDUP_THRESHOLD = 0.1;
    constexpr double SYNC_THRESHOLD_MAX_DRIFT = 0.1;
}

VideoDecodec::~VideoDecodec() {
    if (swsCtx_) {
        sws_freeContext(swsCtx_);
        swsCtx_ = nullptr;
    }

    for (uint32_t i = 0; i < 3; ++i) {
        if (videoFrame_.data[i]) {
            delete[] videoFrame_.data[i];
            videoFrame_.data[i] = nullptr;
            videoFrame_.len[i] = 0;
            videoFrame_.stride[i] = 0;
        }
    }
}

bool VideoDecodec::openCodec(int streamIndex, AVStream* stream, AVFormatContext& input) {
    if (!Decodec::openCodec(streamIndex, stream)) {
        return false;
    }

    input_ = &input;
    maxFrameDuration_ = (input_->iformat->flags & AVFMT_TS_DISCONT) ? 10.0 : 3600.0;
    return true;
}

void VideoDecodec::reopen() {
    nextPreviewUs_ = 0;
    resetSyncState();
    Decodec::reopen();
}

void VideoDecodec::start() {
    Decodec::start();
    FFUtils::setThreadName(thread_, "video thread");
}

VideoSize VideoDecodec::getVideoSize() const {
    return videoSize_;
}

void VideoDecodec::resetSyncState() {
    releaseFrame(heldFrame_);
    decodeTimerValid_ = false;
}

VideoFrame* VideoDecodec::getVideoFrame() {
    if (heldFrame_.frame && heldFrame_.serial != serial_) {
        resetSyncState();
    }
    // 调度统一使用媒体秒。墙钟经过 1 秒，2 倍速时 elapsed 前进 2 秒。
    const auto timing = mediaClock_.getVideoTiming();
    for (;;) {
        if (!heldFrame_.frame) {
            if (av_gettime_relative() < nextPreviewUs_) {
                bool nextIsPreview = false;
                frameQue_.visit_front([&](const Frame& next) {
                    nextIsPreview = next.serial != videoFrame_.serial;
                });
                if (nextIsPreview) {
                    return &videoFrame_;
                }
            }
            Frame frame{};
            if (!acquireFrame(frame)) {
                return &videoFrame_;
            }

            if (!decodeTimerValid_ || frame.serial != videoFrame_.serial) {
                decodecTimer_ = timing.elapsed;
                decodeTimerValid_ = true;
            }

            // 只有候选帧的整个显示区间已过才跳过它，用它与下一帧的PTS差兼容变帧率。
            const double duration = getFrameDuration(frame).value_or(0.0);
            if (duration > 0 && timing.elapsed >= decodecTimer_ + duration && !isPause_) {
                decodecTimer_ += duration;
                releaseFrame(frame);
                continue;
            }

            heldFrame_ = frame;
            if (fillData(heldFrame_.frame)) {
                if (heldFrame_.serial != videoFrame_.serial) {
                    nextPreviewUs_ = av_gettime_relative() + SEEK_PREVIEW_SPACING_US;
                }
                videoFrame_.serial = heldFrame_.serial;
                if (!isnan(heldFrame_.pts)) {
                    const double late = timing.elapsed - decodecTimer_;
                    mediaClock_.setVideoClock(heldFrame_.pts, heldFrame_.serial, timing.wallTime - late / timing.speed);
                }
                return &videoFrame_;
            }
            // fillData返回false，释放当前帧 取下一帧
            releaseFrame(heldFrame_);
            continue;
        }

        if (isPause_) {
            return &videoFrame_;
        }

        const auto duration = getFrameDuration(heldFrame_);
        if (!duration) {
            if (isDecodeFinished(heldFrame_.serial)) {
                resetSyncState();
            }
            return &videoFrame_;
        }

        const double delay = calcDelay(*duration, timing.diff, timing.speed);
        const double deadline = decodecTimer_ + delay;
        if (timing.elapsed < deadline) {
            return &videoFrame_;
        }

        // 按计划时刻推进，避免每次渲染晚到的时间逐帧累积。长时间停顿后重新对齐。
        decodecTimer_ = timing.elapsed - deadline > SYNC_THRESHOLD_MAX_DRIFT * timing.speed ? timing.elapsed : deadline;
        releaseFrame(heldFrame_);
    }
}

void VideoDecodec::cleanup() {
    resetSyncState();
    Decodec::cleanup();

    sws_freeContext(swsCtx_);
}

void VideoDecodec::threadFunc(std::stop_token st) {
    AVFrame* frame = av_frame_alloc();
    if (!frame) {
        av_log(nullptr, AV_LOG_FATAL, "Could not allocate video frame");
        return;
    }

    AVRational timeBase = stream_->time_base;
    AVRational frameRate = av_guess_frame_rate(input_, stream_, nullptr);
    double duration{};
    double pts{};

    while (!st.stop_requested()) {
        if (!decode(frame, st)) {
            if (st.stop_requested()) {
                break;
            }
            continue;
        }

        frame->sample_aspect_ratio = av_guess_sample_aspect_ratio(input_, stream_, frame);
        duration = av_q2d(frameRate) > 0 ? av_q2d(av_inv_q(frameRate)) : 0.0;
        pts = frame->pts == AV_NOPTS_VALUE ? NAN : frame->pts * av_q2d(timeBase);
        pushFrame(frame, pts, duration);
    }

    av_frame_free(&frame);
    av_log(nullptr, AV_LOG_INFO, "Finished decoding video stream\n");
}

std::optional<double> VideoDecodec::getFrameDuration(const Frame& frame) const {
    std::optional<double> duration;
    frameQue_.visit_front([&](const Frame& next) {
        if (frame.serial != next.serial) {
            duration = 0.0;  // 换代时直接切换到新帧
            return;
        }
        const double delta = next.pts - frame.pts;
        duration = delta > 0 && delta <= maxFrameDuration_ ? delta : frame.duration;
    });
    return duration;
}

double VideoDecodec::calcDelay(double duration, double diff, double speed) const {
    if (duration <= 0 || !std::isfinite(diff) || std::fabs(diff) >= maxFrameDuration_) {
        return duration;
    }

    // 同步阈值以墙钟秒定义，换算为媒体秒后再与 PTS 差比较。
    const double threshold = std::clamp(duration, SYNC_THRESHOLD_MIN * speed, SYNC_THRESHOLD_MAX * speed);
    if (diff <= -threshold) {
        return std::max(0.0, duration + diff);
    }
    if (diff >= threshold) {
        return duration > SYNC_FRAMEDUP_THRESHOLD * speed ? duration + diff : duration * 2;
    }
    return duration;
}

bool VideoDecodec::fillData(AVFrame* frame) {
    const int width = frame->width;
    const int height = frame->height;

    videoFrame_.picWidthHeightRatio = frame->sample_aspect_ratio.den == 0 ? 0 : av_q2d(frame->sample_aspect_ratio);

    int outLinesize[4]{};
    if (av_image_fill_linesizes(outLinesize, PIXEL_FORMAT, width) < 0) {
        av_log(nullptr, AV_LOG_ERROR, "Cannot fill linesize\n");
        return false;
    }
    updateVideoFrameSize(width, height, outLinesize);

    // 如果不是PIXEL_FORMAT的AVFrame都需要转换
    if (frame->format != PIXEL_FORMAT || frame->width != cachedWidth_ || frame->height != cachedHeight_) {
        // 没有命中缓存的统一更新swsCtx_
        if (frame->format != cachedFormat_ || frame->width != cachedWidth_ || frame->height != cachedHeight_) {
            swsCtx_ = sws_getCachedContext(swsCtx_,
                width, height, (AVPixelFormat)frame->format,
                width, height, PIXEL_FORMAT,
                SWS_BICUBIC, nullptr, nullptr, nullptr);
            if (!swsCtx_) {
                av_log(nullptr, AV_LOG_ERROR, "Cannot initialize the conversion context\n");
                return false;
            }
            cachedFormat_ = frame->format;
            cachedWidth_ = frame->width;
            cachedHeight_ = frame->height;
        }

        sws_scale(swsCtx_, frame->data, frame->linesize, 0, height,
            reinterpret_cast<uint8_t* const*>(videoFrame_.data), videoFrame_.stride);
    }
    else {
        const int halfHeight = (height + 1) / 2;            // 当遇到奇数高度时，需要向上取整
        const int rows[3] = { height, halfHeight, halfHeight };
        for (uint32_t i = 0; i < 3; ++i) {
            const int rowBytes = outLinesize[i];
            const int srcStride = frame->linesize[i];
            const int dstStride = videoFrame_.stride[i];

            if (!frame->data[i] || !videoFrame_.data[i] || std::abs(srcStride) < rowBytes || dstStride < rowBytes) {
                return false;
            }

            av_image_copy_plane(reinterpret_cast<uint8_t*>(videoFrame_.data[i]), dstStride,
                frame->data[i], srcStride,
                rowBytes, rows[i]);
        }
    }

    return true;
}

void VideoDecodec::updateVideoFrameSize(const int width, const int height, const int linesize[4]) {
    bool needsUpdate = false;
    if (width != videoFrame_.frameWidth || height != videoFrame_.frameHeight) {
        // 输入的宽高不一致
        needsUpdate = true;
    }

    const int halfHeight = (height + 1) / 2;
    const int planeHeights[3] = { height, halfHeight, halfHeight };
    for (uint32_t i = 0; i < 3; ++i) {
        if (linesize[i] != videoFrame_.stride[i]) {
            needsUpdate = true;
            break;
        }
    }

    if (needsUpdate) {
        videoFrame_.frameWidth = width;
        videoFrame_.frameHeight = height;

        VideoSize videoSize = videoSize_;
        videoSize.width = width;
        videoSize.height = height;
        videoSize_ = videoSize;

        for (uint32_t i = 0; i < 3; ++i) {
            if (videoFrame_.data[i]) {
                delete[] videoFrame_.data[i];
                videoFrame_.data[i] = nullptr;
                videoFrame_.len[i] = 0;
                videoFrame_.stride[i] = 0;
            }

            const int bufSize = linesize[i] * planeHeights[i];
            videoFrame_.data[i] = new char[bufSize]{};
            videoFrame_.len[i] = bufSize;
            videoFrame_.stride[i] = linesize[i];
        }
    }
}
