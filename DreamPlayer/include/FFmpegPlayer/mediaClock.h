//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#pragma once

#include <DreamPlayer/structs.h>

#include <cstdint>
#include <cmath>
#include <mutex>
#include <atomic>

class MediaClock {
    struct Clock {
        void initClock(const std::atomic<uint32_t>& ser);
        double getTime(double now) const;
        void setTime(double pts, uint32_t serial);
        void setTime(double pts, uint32_t serial, double time);
        void setTime(double pts, double time);
        uint32_t getSerial() const {
            return serial;
        }

        double pts = NAN;          // 单位：秒
        double lastUpdatedTime = NAN;
        double speed = 1.0;
        bool paused = true;
        uint32_t serial = 0;
        const std::atomic<uint32_t>* pSerial;
    };

public:
    struct VideoTiming {
        double wallTime;
        double elapsed;  // 按各段实际倍率累计的媒体秒，不受逐帧 PTS 校时影响
        double speed;
        double diff;     // 视频领先音频的媒体秒数，视频主时钟时为 0
    };

    [[nodiscard]] VideoTiming getVideoTiming() const;
    Dream::SyncType getMasterMode() const;
    void setMasterMode(Dream::SyncType mode);

    void initClock(const std::atomic<uint32_t>& serial, bool videoClockAvailable, bool audioClockAvailable);
    [[nodiscard]] double getMasterClock() const;
    [[nodiscard]] double getVideoClock() const;
    [[nodiscard]] bool awaitingVideoFrame() const;
    [[nodiscard]] double getAudioClock() const;
    [[nodiscard]] uint32_t getVideoSerial() const;
    [[nodiscard]] uint32_t getAudioSerial() const;
    [[nodiscard]] double getMasterPTS() const;
    [[nodiscard]] double getVideoPTS() const;
    [[nodiscard]] double getAudioPTS() const;
    void setVideoClock(double pts, uint32_t serial, double time);
    void setAudioClock(double pts, uint32_t serial, double time);
    void setMasterClock(double pts, uint32_t serial);
    void setVideoClock(double pts, uint32_t serial);
    void setAudioClock(double pts, uint32_t serial);
    void setMasterClock(double pts, double time);
    void setVideoClock(double pts, double time);
    void setAudioClock(double pts, double time);

    float getSpeed() const;
    void setSpeed(double pts, double time, float speed);
    void setSpeed(float speed);

    void pauseMasterClock();
    void pauseVideoClock();
    void pauseAudioClock();
    bool getVideoClockPause() const;
    bool getAudioClockPause() const;

    void resumeClock();
    void resetForSeek(double targetPos, uint32_t serial);

private:
    double videoElapsedAt(double now) const;

    Clock videoClock_;
    bool videoClockAvailable_ = false;
    bool awaitingVideoFrame_ = false;
    double videoElapsed_ = 0;
    double videoAnchorTime_ = NAN;  // 暂停时不累加墙钟时间

    Clock audioClock_;
    bool audioClockAvailable_ = false;

    mutable std::mutex mutex_;
    Dream::SyncType syncType_ = Dream::SyncType::AudioMaster;
};
