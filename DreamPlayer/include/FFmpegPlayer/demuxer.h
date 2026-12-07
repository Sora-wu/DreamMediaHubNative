//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#pragma once

#include <common/dataHandler.hpp>
#include <FFmpegPlayer/mediaClock.h>
#include <common/ffcore.hpp>
#include <FFmpegPlayer/taskQueue.h>

#include <vector>

extern "C" {
    struct AVFormatContext;
    struct AVStream;
}

using OnDemuxFinishedCallback = std::function<void(int)>;

class Demuxer : public DataHandler {
public:
    explicit Demuxer(MediaClock& mediaClock);
    ~Demuxer() override;

    [[nodiscard]] bool open(const char* url);
    [[nodiscard]] int64_t getDuration() const {
        return duration_;
    }

    [[nodiscard]] AVFormatContext* getAVFormatContext() const {
        return fmtCtx_;
    }

    [[nodiscard]] std::vector<AVStream*> getStreams() const {
        return streams_;
    }

    [[nodiscard]] const AVPacket& getFlushPkt() const { return flushPkt_; }

    [[nodiscard]] bool isEof() const {
        return isEof_;
    }

    void start();
    void cancelIO() { taskQueue_.close(); }
    void threadFunc(std::stop_token st);
    void stop();

    const uint32_t& getSerial() const { return serial_; }
    void seek(double targetPos);
    [[nodiscard]] bool hasPendingSeek() const { return !taskQueue_.empty(); }

    [[nodiscard]] Dream::OnSeekCallback getOnSeekCallback() {
        std::lock_guard lock(mtx_);
        return onSeekCallback_;
    }

    void setOnSeekCallback(const Dream::OnSeekCallback& cb) {
        std::lock_guard lock(mtx_);
        onSeekCallback_ = cb;
    }

    void setOnDemuxStatusChangedCallback(OnDemuxFinishedCallback callback) {
        onDemuxFinishedCallback_ = std::move(callback);
    }

private:
    void pushNullPacket();

private:
    std::jthread thread_;
    std::mutex mtx_;
    TaskQueue<Demuxer> taskQueue_;
    std::atomic<int64_t> interruptTime_ = INT64_MAX;

    Dream::OnSeekCallback onSeekCallback_ = nullptr;
    OnDemuxFinishedCallback onDemuxFinishedCallback_ = nullptr;

    AVFormatContext* fmtCtx_ = nullptr;
    int64_t duration_ = AV_NOPTS_VALUE;
    uint32_t serial_ = 0;

    std::vector<AVStream*> streams_;
    std::atomic<bool> isEof_ = false;

    AVPacket flushPkt_{};
    MediaClock& mediaClock_;
};
