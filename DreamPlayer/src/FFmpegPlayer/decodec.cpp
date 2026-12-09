//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#include <FFmpegPlayer/decodec.h>

namespace {
    // 音频 PTS 已换算为采样点；跨过目标的那一帧只保留目标之后的样本。
    bool trimAudioBefore(AVFrame* frame, int64_t targetUs) {
        const int64_t target = av_rescale_q_rnd(targetUs, AV_TIME_BASE_Q, {1, frame->sample_rate}, AV_ROUND_UP);
        const int64_t skip = target - frame->pts;
        if (skip <= 0) {
            return true;
        }
        if (skip >= frame->nb_samples || av_frame_make_writable(frame) < 0) {
            return false;
        }

        frame->nb_samples -= static_cast<int>(skip);
        av_samples_copy(frame->extended_data, frame->extended_data, 0, static_cast<int>(skip),
                        frame->nb_samples, frame->channels, static_cast<AVSampleFormat>(frame->format));
        frame->pts = target;
        return true;
    }
}

bool Decodec::openCodec(int streamIndex, AVStream* stream) {
    AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) {
        av_log(nullptr, AV_LOG_FATAL, "avcodec_find_decoder fail!");
        return false;
    }

    codecCtx_ = avcodec_alloc_context3(codec);
    if (!codecCtx_) {
        av_log(nullptr, AV_LOG_FATAL, "avcodec_alloc_context3 fail!");
        return false;
    }

    int res = avcodec_parameters_to_context(codecCtx_, stream->codecpar);
    if (res < 0) {
        av_log(nullptr, AV_LOG_FATAL, "avcodec_parameters_to_context fail!");
    }

    res = avcodec_open2(codecCtx_, codec, nullptr);
    if (res < 0) {
        av_log(nullptr, AV_LOG_FATAL, "avcodec_open2 fail! codec_id: %d", stream->codecpar->codec_id);
        return false;
    }

    stream_ = stream;
    packet_ = av_packet_alloc();
    if (!packet_) {
        avcodec_free_context(&codecCtx_);
        return false;
    }
    streamIndex_ = streamIndex;
    isPause_ = false;

    return true;
}

void Decodec::reopen() {
    pktQue_.reopen();
    while (std::optional<Frame> frameOpt = frameQue_.try_pop()) {
        av_frame_unref(frameOpt->frame);
        av_frame_free(&frameOpt->frame);
    }
    frameQue_.reopen();

    finishedSerial_ = -1;
}

void Decodec::start() {
    thread_ = std::jthread([this](std::stop_token st) {
        threadFunc(st);
    });
}

void Decodec::handle(void* data) {
    AVPacket* pkt = static_cast<AVPacket*>(data);
    Packet packet{};
    av_packet_ref(&packet.pkt, pkt);
    packet.serial = serial_;
    pktQue_.push(packet);
}

void Decodec::flush() {
    while (auto pktOpt = pktQue_.try_pop()) {
        av_packet_unref(&pktOpt->pkt);
    }
    while (auto frameOpt = frameQue_.try_pop()) {
        releaseFrame(*frameOpt);
    }

    avcodec_flush_buffers(codecCtx_);
}

void Decodec::shutdown() {
    pktQue_.close();
    frameQue_.close();
}

void Decodec::stop() {
    thread_.request_stop();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void Decodec::cleanup()
{
    std::lock_guard lock(mtx_);

    if (codecCtx_) {
        avcodec_free_context(&codecCtx_);
        codecCtx_ = nullptr;
    }

    if (packet_) {
        av_packet_unref(packet_);
        av_packet_free(&packet_);
        packet_ = nullptr;
    }

    streamIndex_ = -1;
    isPause_ = true;
}

bool Decodec::decode(AVFrame* frame) {
    // 先Frame后Packet，两个操作错开，避免更多的AVERROR(EAGAIN)
    int res = AVERROR(EAGAIN);
    int64_t seekTarget = AV_NOPTS_VALUE;

    while (true) {
        while (auto task = taskQueue_.try_pop()) {
            (*task)(*this);
        }

        if (serial_ == decodecSerial_) {
            do {
                res = avcodec_receive_frame(codecCtx_, frame);
                if (res >= 0) {
                    frame->pts = frame->best_effort_timestamp;
                    if (frame->pts == AV_NOPTS_VALUE) {
                        return true;
                    }
                    // 仅播放seek后的时间，避免关键帧的影响
                    if (codecCtx_->codec_type == AVMEDIA_TYPE_AUDIO) {
                        frame->pts = av_rescale_q(frame->pts, stream_->time_base, {1, frame->sample_rate});
                        if (seekTarget != AV_NOPTS_VALUE && !trimAudioBefore(frame, seekTarget)) {
                            continue;
                        }
                    }
                    else if (seekTarget != AV_NOPTS_VALUE &&
                             av_compare_ts(frame->pts, stream_->time_base, seekTarget, AV_TIME_BASE_Q) < 0) {
                        continue;
                    }
                    return true;
                }
                if (res == AVERROR_EOF) {
                    finishedSerial_ = decodecSerial_;
                    avcodec_flush_buffers(codecCtx_);
                    if (onDecodecFinishedCallback_) {
                        onDecodecFinishedCallback_();
                    }

                    return false;
                }
            } while (res != AVERROR(EAGAIN));
        }

        do {
            std::optional<Packet> packetOpt = pktQue_.pop();
            if (!packetOpt) {
                return false;
            }

            auto& [pkt, serial] = *packetOpt;
            decodecSerial_ = serial;
            av_packet_move_ref(packet_, &pkt);

            if (serial_ != decodecSerial_) {
                av_packet_unref(packet_);
            }
        } while (serial_ != decodecSerial_);

        if (packet_->data == flushPkt_.data) {
            av_log(nullptr, AV_LOG_INFO, "test\n");
            seekTarget = packet_->pts;
            // avcodec_flush_buffers(codecCtx_);
            finishedSerial_ = -1;
            continue;
        }

        if (AVERROR(EAGAIN) == avcodec_send_packet(codecCtx_, packet_)) {
            av_log(nullptr, AV_LOG_WARNING, "avcodec_send_packet returns EAGAIN\n");
        }

        av_packet_unref(packet_);
    }
}

void Decodec::pushFrame(AVFrame* frame, double pts, double duration) {
    AVFrame* dup = framePool_.get();
    if (!dup || av_frame_ref(dup, frame) < 0) {
        av_frame_free(&dup);
        return;
    }

    Frame f{};
    f.frame = dup;
    f.serial = decodecSerial_;
    f.pts = pts;
    f.duration = duration;

    if (!frameQue_.push(f)) {
        framePool_.put(dup);
    }
}

bool Decodec::acquireFrame(Frame& out) {
    while (true) {
        std::optional<Frame> frameOpt = frameQue_.try_pop();
        if (!frameOpt) {
            return false;
        }

        if (frameOpt->serial != serial_) {
            releaseFrame(*frameOpt);
            decodeTimerValid_ = false;
            continue;
        }

        out = *frameOpt;
        return true;
    }
}

void Decodec::releaseFrame(Frame& frame) {
    if (!frame.frame) {
        return;
    }

    framePool_.put(frame.frame);
    frame = {};
}

bool Decodec::isDecodeFinished() const {
    return finishedSerial_ == serial_;
}

bool Decodec::hasBufferedFrames() const {
    return !frameQue_.empty();
}
