//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#include <FFmpegPlayer/decodec.h>

#include <algorithm>

extern "C" {
#include <libavutil/cpu.h>
}

namespace {
    const uint32_t PACKET_QUEUE_SIZE = 64;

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

Decodec::Decodec(const AVPacket& flushPkt, const std::atomic<uint32_t>& serial, std::size_t frameQueueSize)
    : flushPkt_(flushPkt), pktQue_(PACKET_QUEUE_SIZE), frameQue_(frameQueueSize), serial_(serial) {}

Decodec::~Decodec() {
    Decodec::cleanup();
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

    if (codecCtx_->codec_type == AVMEDIA_TYPE_VIDEO && codec->capabilities & AV_CODEC_CAP_FRAME_THREADS) {
        codecCtx_->thread_count = std::clamp(av_cpu_count(), 1, 4);
    }

    res = avcodec_open2(codecCtx_, codec, nullptr);
    if (res < 0) {
        av_log(nullptr, AV_LOG_FATAL, "avcodec_open2 fail! codec_id: %d", stream->codecpar->codec_id);
        return false;
    }

    stream_ = stream;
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
    packet.serial = serial_;
    if (pkt == &flushPkt_) {
        flush();
        packet.type = PacketType::FLUSH;
        packet.target = pkt->pts;
    }
    else if (!pkt->data && pkt->size == 0) {
        packet.type = PacketType::PACKET_EOF;
    }
    else {
        av_packet_ref(&packet.pkt, pkt);
    }

    if (!pktQue_.push(packet)) {
        av_packet_unref(&packet.pkt);
    }
}

void Decodec::flush() {
    while (auto pktOpt = pktQue_.try_pop()) {
        av_packet_unref(&pktOpt->pkt);
    }
    while (auto frameOpt = frameQue_.try_pop()) {
        releaseFrame(*frameOpt);
    }
}

void Decodec::stop() {
    thread_.request_stop();
    pktQue_.close();
    frameQue_.close();
    if (thread_.joinable()) {
        thread_.join();
    }
    flush();
}

void Decodec::cleanup() {
    std::lock_guard lock(mtx_);

    if (codecCtx_) {
        avcodec_free_context(&codecCtx_);
        codecCtx_ = nullptr;
    }

    streamIndex_ = -1;
    isPause_ = true;
}

bool Decodec::decode(AVFrame* frame, const std::stop_token& st) {
    // 先Frame后Packet，两个操作错开，避免更多的AVERROR(EAGAIN)
    int res = AVERROR(EAGAIN);
    int64_t seekTarget = AV_NOPTS_VALUE;

    // 队列关闭后仍可取出积压的包，停止时无需继续解码。
    while (!st.stop_requested()) {
        while (auto task = taskQueue_.try_pop()) {
            (*task)(*this);
        }

        if (serial_ == decodecSerial_ && decodecSerial_ != finishedSerial_) {
            res = avcodec_receive_frame(codecCtx_, frame);
            if (res == 0) {
                frame->pts = frame->best_effort_timestamp;
                if (frame->pts == AV_NOPTS_VALUE) {
                    if (seekTarget != AV_NOPTS_VALUE) {
                        continue;
                    }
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

                seekTarget = AV_NOPTS_VALUE;
                return true;
            }

            if (res == AVERROR_EOF) {
                finishedSerial_ = decodecSerial_.load();
                avcodec_flush_buffers(codecCtx_);
                if (onDecodecFinishedCallback_) {
                    onDecodecFinishedCallback_(decodecSerial_.load());
                }

                return false;
            }

            if (res != AVERROR(EAGAIN)) {
                av_log(nullptr, AV_LOG_WARNING,"avcodec_receive_frame error: %s\n", FFUtils::getError(res).c_str());
            }
        }

        std::optional<Packet> packetOpt = pktQue_.pop();
        if (!packetOpt) {
            return false;
        }
        Packet& packet = *packetOpt;
        if (packet.serial != serial_) {
            // 阻塞在pop()期间可能又发生了seek
            av_packet_unref(&packet.pkt);
            continue;
        }

        if (packet.type == PacketType::FLUSH) {
            seekTarget = packet.target;
            avcodec_flush_buffers(codecCtx_);
            decodecSerial_ = packet.serial;
            finishedSerial_ = -1;
            continue;
        }

        const AVPacket* pkt = packet.type == PacketType::PACKET_EOF ? nullptr : &packet.pkt;
        if (const int res = avcodec_send_packet(codecCtx_, pkt) < 0) {
            av_log(nullptr, AV_LOG_WARNING,"avcodec_send_packet error: %s\n", FFUtils::getError(res).c_str());
        }

        av_packet_unref(&packet.pkt);
    }

    return false;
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

bool Decodec::isDecodeFinished(uint32_t serial) const {
    return finishedSerial_ == serial;
}

bool Decodec::hasBufferedFrames() const {
    return !frameQue_.empty();
}
