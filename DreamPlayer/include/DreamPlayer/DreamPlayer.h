//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#pragma once

#include <DreamPlayer/define.h>
#include <DreamPlayer/structs.h>

namespace Dream {
    // seek 和播放完成通知可能来自工作线程。回调只异步投递事件并立即返回，
    // 不得同步等待 UI/主线程，也不得在回调内直接调用播放器接口或销毁实例。
    class DREAM_PLAYER_API DreamPlayer {
    public:
        virtual ~DreamPlayer() = default;
        virtual bool open(const char* url) = 0;
        virtual void play() = 0;
        virtual void pause() = 0;
        [[nodiscard]] virtual bool isPlaying() const = 0;
        virtual void stop() = 0;

        [[nodiscard]] virtual VideoSize getVideoSize() = 0;

        virtual void seek(double targetPos) = 0;
        [[nodiscard]] virtual double getDuration() const = 0;
        [[nodiscard]] virtual double getCurrentTime() = 0;

        // 速度0.5-2.0
        virtual float getSpeed() = 0;
        virtual void setSpeed(double speed) = 0;

        // 添加令牌，避免调用取帧时阻塞而调用了request_stop
        [[nodiscard]] virtual const VideoFrame* getVideoFrame() = 0;
        [[nodiscard]] virtual const AudioFrame* getAudioFrame() = 0;

        // 由于native只负责解码出帧，音频播放位置需要外部回传
        virtual void updateAudioClock(double pts, uint32_t serial) = 0;

        // 定位成功后由解封装线程通知。将 serial 投递到 UI/主线程处理缓存换代。
        virtual void setOnSeekCallback(const OnSeekCallback& cb) = 0;

        // 将结束或读错结果投递到 UI/主线程，确认会话仍有效后再处理。
        virtual void setOnPlaybackCompletedCallback(const OnPlaybackCompletedCallback& cb) = 0;

        virtual void setMasterMode(SyncType syncType) = 0;
        [[nodiscard]] virtual SyncType getMasterMode() const = 0;
    };
}
