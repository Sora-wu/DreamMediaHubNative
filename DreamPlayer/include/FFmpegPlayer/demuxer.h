//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#pragma once

#include <common/dataHandler.hpp>
#include <FFmpegPlayer/mediaClock.h>
#include <common/ffcore.hpp>
#include <FFmpegPlayer/taskQueue.h>

#include <optional>
#include <vector>

extern "C" {
    struct AVFormatContext;
    struct AVStream;
}

using OnDemuxFinishedCallback = std::function<void(uint32_t, int)>;
using CommitSeek = std::function<std::optional<uint32_t>(double)>;

class Demuxer : public DataHandler {
public:
    Demuxer(MediaClock& mediaClock, CommitSeek commitSeek);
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

    void start();
    void cancelIO() { taskQueue_.close(); }
    void threadFunc(std::stop_token st);
    void stop();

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
    [[nodiscard]] bool handleReadError(int error, const std::stop_token& st);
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
    // 读线程只保存播放器已提交的代次，唯一的递增点在 FFmpegPlayer。
    CommitSeek commitSeek_;
    uint32_t inputSerial_ = 0;

    std::vector<AVStream*> streams_;
    bool eofSent_ = false;

    AVPacket flushPkt_{};
    MediaClock& mediaClock_;
};
