//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#pragma once

#include <FFmpegPlayer/decodec.h>

#include <optional>

namespace Dream {
    struct VideoFrame;
}

class MediaClock;

class VideoDecodec : public Decodec {
public:
    VideoDecodec(const AVPacket& flushPkt, const std::atomic<uint32_t>& serial, MediaClock& clock, std::size_t frameQueueSize)
        : Decodec(flushPkt, serial, frameQueueSize), mediaClock_(clock) {}
    ~VideoDecodec() override;

    bool openCodec(int streamIndex, AVStream* stream, AVFormatContext& input);
    void reopen() override;
    void start() override;

    Dream::VideoSize getVideoSize() const;
    Dream::VideoFrame* getVideoFrame();

protected:
    void threadFunc(std::stop_token st) override;
    void cleanup() override;

private:
    void resetSyncState();
    std::optional<double> getFrameDuration(const Frame& frame) const;           // 队列为空时返回nullopt
    double calcDelay(double duration, double diff, double speed) const;
    bool fillData(AVFrame* frame);
    void updateVideoFrameSize(int width, int height, const int linesize[4]);

private:
    SwsContext* swsCtx_ = nullptr;
    AVFormatContext* input_ = nullptr;
    MediaClock& mediaClock_;

    int64_t nextPreviewUs_ = 0;
    Frame heldFrame_{};
    Dream::VideoFrame videoFrame_{};
    double maxFrameDuration_ = 3600.0;
    int cachedFormat_ = AV_PIX_FMT_NONE;
    int cachedWidth_ = 0;
    int cachedHeight_ = 0;
    std::atomic<Dream::VideoSize> videoSize_;
};
