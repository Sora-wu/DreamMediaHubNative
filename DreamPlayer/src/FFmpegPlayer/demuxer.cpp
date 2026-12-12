//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#include <FFmpegPlayer/demuxer.h>
#include <common/ffcore.hpp>

#include <chrono>

using namespace::std::literals;

namespace {
    constexpr auto SEEK_PREVIEW_TIMEOUT = 250ms;
}

Demuxer::Demuxer(MediaClock& mediaClock, CommitSeek commitSeek)
    : commitSeek_(std::move(commitSeek)), mediaClock_(mediaClock) {
    av_init_packet(&flushPkt_);
    flushPkt_.data = reinterpret_cast<uint8_t*>(&flushPkt_);
}

Demuxer::~Demuxer() {
    if (fmtCtx_) {
        avformat_close_input(&fmtCtx_);
        fmtCtx_ = nullptr;
    }
}

bool Demuxer::open(const char* url) {
    if (!url || fmtCtx_ || taskQueue_.isClosed()) {
        return false;
    }
    fmtCtx_ = avformat_alloc_context();
    if (!fmtCtx_) {
        return false;
    }
    fmtCtx_->interrupt_callback = {[](void* opaque) -> int {
        auto& self = *static_cast<Demuxer*>(opaque);
        return self.taskQueue_.isClosed() ||
               (self.hasPendingSeek() && av_gettime_relative() >= self.interruptTime_);
    }, this};

    int res = avformat_open_input(&fmtCtx_, url, nullptr, nullptr); // 此函数可能会阻塞，所以下面调用taskQueue_.isClosed()
    if (taskQueue_.isClosed()) {
        return false;
    }
    if (res < 0) {
        std::string errorStr = FFUtils::getError(res);
        av_log(nullptr, AV_LOG_FATAL, "Failed to open input, error code: %d, error message: %s path: %s\n", res, errorStr.c_str(), url);
        return false;
    }

    res = avformat_find_stream_info(fmtCtx_, nullptr);                  // 此函数可能会阻塞，所以下面调用taskQueue_.isClosed()
    if (res < 0 || taskQueue_.isClosed()) {
        av_log(nullptr, AV_LOG_WARNING, "%s: could not find codec parameters\n", url);
        return false;
    }

    for (uint32_t i = 0; i < fmtCtx_->nb_streams; ++i) {
        streams_.push_back(fmtCtx_->streams[i]);
    }

    // 如果是RTSP流，duration可能为AV_NOPTS_VALUE
    if (fmtCtx_->duration != AV_NOPTS_VALUE) {
        duration_ = fmtCtx_->duration / AV_TIME_BASE;
    }

    eofSent_ = false;

    av_dump_format(fmtCtx_, 0, url, 0);

    return true;
}

void Demuxer::start() {
    thread_ = std::jthread([this](std::stop_token st) {
        threadFunc(st);
    });
    FFUtils::setThreadName(thread_, "Demuxer thread");
}

void Demuxer::threadFunc(std::stop_token st) {
    AVPacket pkt{};
    int res = 0;
    const bool seekable = !fmtCtx_->pb || (fmtCtx_->pb->seekable & AVIO_SEEKABLE_NORMAL);
    int64_t seekInterval = 0;

    while (!st.stop_requested()) {
        // 给当前 seek 留出解码和显示首帧的时间。暂停、尾帧或渲染停止时仍能跳去新位置。
        if (seekInterval && (av_gettime_relative() >= seekInterval || !mediaClock_.awaitingVideoFrame())) {
            seekInterval = 0;
        }
        interruptTime_ = seekable ? seekInterval : INT64_MAX;
        if (!seekInterval) {
            if (auto task = taskQueue_.try_pop()) {
                while (auto newer = taskQueue_.try_pop()) {
                    task = std::move(newer);       // 总是取最新的
                }
                // 慢IO即使没有返回读包循环，仍允许后续seek在超时后打断它。
                const auto timeoutUs = std::chrono::duration_cast<std::chrono::microseconds>(SEEK_PREVIEW_TIMEOUT).count();
                interruptTime_ = seekable ? av_gettime_relative() + timeoutUs : INT64_MAX;
                (*task)(*this);
                seekInterval = av_gettime_relative() + timeoutUs;
                continue;
            }
        }

        res = av_read_frame(fmtCtx_, &pkt);
        if (res < 0) {
            if (st.stop_requested() || taskQueue_.isClosed()) {
                break;
            }

            const int ioError = fmtCtx_->pb ? fmtCtx_->pb->error : 0;
            const bool interrupted = res == AVERROR_EXIT || ioError == AVERROR_EXIT;
            if (interrupted && hasPendingSeek() && av_gettime_relative() >= interruptTime_) {
                continue;
            }

            if (res == AVERROR(EAGAIN)) {
                std::this_thread::sleep_for(10ms);
                continue;
            }
            if (res == AVERROR_EOF) {
                if (!eofSent_) {
                    eofSent_ = true;
                    pushNullPacket();
                    if (onDemuxFinishedCallback_) {
                        onDemuxFinishedCallback_(inputSerial_, 0);
                    }
                }
                std::this_thread::sleep_for(10ms);
                continue;
            }

            onDemuxFinishedCallback_(inputSerial_, res);
            continue;
        }

        // 解码帧和 seek 目标都使用以文件起点为零的播放时间。
        if (fmtCtx_->start_time != AV_NOPTS_VALUE && fmtCtx_->start_time != 0) {
            const int64_t start = av_rescale_q(fmtCtx_->start_time, AV_TIME_BASE_Q, fmtCtx_->streams[pkt.stream_index]->time_base);
            if (pkt.pts != AV_NOPTS_VALUE) {
                pkt.pts -= start;
            }
            if (pkt.dts != AV_NOPTS_VALUE) {
                pkt.dts -= start;
            }
        }
        handle(&pkt);
        av_packet_unref(&pkt);
    }

    av_log(nullptr, AV_LOG_INFO, "Demuxer exit\n");
}

void Demuxer::stop() {
    thread_.request_stop();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void Demuxer::seek(double targetPos) {
    taskQueue_.try_push([this, targetPos](Demuxer&) {
        // 被新任务打断的读操作会在 AVIO 中留下错误，seek 前清掉本次中断。
        if (fmtCtx_->pb && fmtCtx_->pb->error == AVERROR_EXIT) {
            fmtCtx_->pb->error = 0;
            fmtCtx_->pb->eof_reached = 0;
        }

        const int64_t targetUs = std::llround(targetPos * AV_TIME_BASE);
        int64_t pts = targetUs;
        if (fmtCtx_->start_time != AV_NOPTS_VALUE) {
            pts += fmtCtx_->start_time;
        }

        int res = avformat_seek_file(fmtCtx_, -1, INT64_MIN, pts, pts, 0);
        if (res < 0) {
            av_log(nullptr, AV_LOG_ERROR, "Seek failed\n");
        }
        else {
            // avformat_seek_file 已成功。停止期间播放器可以拒绝提交。
            const auto committed = commitSeek_(targetPos);
            if (!committed) {
                return;
            }
            inputSerial_ = *committed;
            eofSent_ = false;

            flushPkt_.pts = targetUs;
            for (auto stream : streams_) {
                flushPkt_.stream_index = stream->index;
                handle(&flushPkt_);
            }

            av_log(nullptr, AV_LOG_INFO, "demuxer seek to %f\n", targetPos);

            Dream::OnSeekCallback cb = getOnSeekCallback();
            if (cb) {
                cb(inputSerial_);
            }
        }
    });
}

void Demuxer::pushNullPacket() {
    AVPacket pkt{};
    av_init_packet(&pkt);
    pkt.data = nullptr;
    pkt.size = 0;
    pkt.duration = 0;

    for (auto steam : streams_) {
        pkt.stream_index = steam->index;
        handle(&pkt);
    }
}
