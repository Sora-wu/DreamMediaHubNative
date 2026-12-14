//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#pragma once

#include <DreamPlayer/DreamPlayer.h>
#include <common/dataHandler.hpp>
#include <FFmpegPlayer/mediaClock.h>

#include <memory>
#include <mutex>
#include <atomic>
#include <optional>

class Demuxer;
class VideoDecodec;
class AudioDecodec;

class FFmpegPlayer final : public Dream::DreamPlayer, public DataHandler {
public:
    FFmpegPlayer();
    ~FFmpegPlayer() override;

    bool open(const char* url) override;
    void play() override;
    void pause() override;
    bool isPlaying() const override;
    void stop() override;

    [[nodiscard]] Dream::VideoSize getVideoSize() override;

    void seek(double targetPos) override;
    [[nodiscard]] double getDuration() const override;
    [[nodiscard]] double getCurrentTime() override;

    float getSpeed() override;
    void setSpeed(double speed) override;

    [[nodiscard]] const Dream::VideoFrame* getVideoFrame() override;
    [[nodiscard]] const Dream::AudioFrame* getAudioFrame() override;

    void updateAudioClock(double pts, uint32_t serial) override;

    void setOnSeekCallback(const Dream::OnSeekCallback& cb) override;
    void setOnPlaybackCompletedCallback(const Dream::OnPlaybackCompletedCallback& cb) override;

    void setMasterMode(Dream::SyncType syncType) override;
    [[nodiscard]] Dream::SyncType getMasterMode() const override;

    // 处理来自解封装器的数据
    void handle(void* data) override;

private:
    std::optional<uint32_t> commitSeek(double targetPos);
    void onDemuxStatus(uint32_t serial, int errorCode);
    void tryComplete(uint32_t serial);
    void requestStopDecoders() const;
    void joinDecoders() const;

private:
    std::mutex mtx_;

    std::atomic<uint32_t> serial_ = 0;
    MediaClock clock_;
    std::atomic<double> cacheTime_ = 0;

    // 只在mtx_下访问
    bool demuxEof_ = false;
    bool playbackCompleted_ = false;
    std::atomic<bool> stopping_ = false;
    std::once_flag onceFlag_;

    Dream::OnPlaybackCompletedCallback onPlaybackCompletedCallback_ = nullptr;

    std::unique_ptr<Demuxer> demuxer_;
    std::unique_ptr<VideoDecodec> videoDecodec_;
    std::unique_ptr<AudioDecodec> audioDecodec_;
};
