//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#include <common/ffcore.hpp>
#include <FFmpegPlayer/mediaClock.h>

using namespace Dream;

///////////////////////////Clock///////////////////////////////////////////
void MediaClock::Clock::initClock(const std::atomic<uint32_t>& ser) {
    pts = NAN;
    lastUpdatedTime = CURRENT_TIME;
    speed = 1.0;
    paused = false;
    serial = 0;
    pSerial = &ser;
}

double MediaClock::Clock::getTime(double now) const {
    if (*pSerial != serial) {
        return NAN;
    }

    if (paused) {
        return pts;
    }

    return pts + (now - lastUpdatedTime) * speed;
}

void MediaClock::Clock::setTime(double pts, uint32_t serial) {
    double time = CURRENT_TIME;
    setTime(pts, serial, time);
}

void MediaClock::Clock::setTime(double pts, uint32_t serial, double time) {
    this->pts = pts;
    this->lastUpdatedTime = time;
    this->serial = serial;
}

void MediaClock::Clock::setTime(double pts, double time) {
    this->pts = pts;
    this->lastUpdatedTime = time;
}

//////////////////////////MediaClock///////////////////////////////////////
SyncType MediaClock::getMasterMode() const {
    std::lock_guard lock(mutex_);
    return syncType_;
}

void MediaClock::setMasterMode(SyncType mode) {
    std::lock_guard lock(mutex_);
    syncType_ = mode;
}

void MediaClock::initClock(const std::atomic<uint32_t>& serial, bool videoClockAvailable, bool audioClockAvailable) {
    std::lock_guard lock(mutex_);
    videoClockAvailable_ = videoClockAvailable;
    audioClockAvailable_ = audioClockAvailable;

    videoClock_.initClock(serial);
    audioClock_.initClock(serial);
    videoElapsed_ = 0;
    videoAnchorTime_ = CURRENT_TIME;
}

// 调用方持有 mutex_。各段按实际生效的倍率累计，暂停期间保留已播放的部分。
double MediaClock::videoElapsedAt(double now) const {
    return std::isnan(videoAnchorTime_) ? videoElapsed_ : videoElapsed_ + (now - videoAnchorTime_) * videoClock_.speed;
}

MediaClock::VideoTiming MediaClock::getVideoTiming() const {
    std::lock_guard lock(mutex_);
    const double now = CURRENT_TIME;
    const double diff = syncType_ == SyncType::AudioMaster && videoClockAvailable_ && audioClockAvailable_
        ? videoClock_.getTime(now) - audioClock_.getTime(now) : 0.0;
    return {now, videoElapsedAt(now), videoClock_.speed, diff};
}

double MediaClock::getMasterClock() const {
    std::lock_guard lock(mutex_);
    if (syncType_ == SyncType::VideoMaster) {
        return videoClockAvailable_ ? videoClock_.getTime(CURRENT_TIME) : 0.0;
    }

    return audioClockAvailable_ ? audioClock_.getTime(CURRENT_TIME) : 0.0;
}

double MediaClock::getVideoClock() const {
    std::lock_guard lock(mutex_);
    return videoClockAvailable_ ? videoClock_.getTime(CURRENT_TIME) : 0.0;
}

bool MediaClock::awaitingVideoFrame() const {
    std::lock_guard lock(mutex_);
    return awaitingVideoFrame_;
}

void MediaClock::resetForSeek(double targetPos, uint32_t serial) {
    std::lock_guard lock(mutex_);
    const double now = CURRENT_TIME;
    awaitingVideoFrame_ = videoClockAvailable_;
    if (videoClockAvailable_) {
        if (std::isnan(videoAnchorTime_)) {
            videoAnchorTime_ = now;
        }
        videoClock_.setTime(targetPos, serial, now);
        videoClock_.paused = false;
    }
    if (audioClockAvailable_) {
        audioClock_.setTime(targetPos, serial, now);
        audioClock_.paused = false;
    }
}

double MediaClock::getAudioClock() const {
    std::lock_guard lock(mutex_);
    return audioClockAvailable_ ? audioClock_.getTime(CURRENT_TIME) : 0.0;
}

uint32_t MediaClock::getVideoSerial() const {
    std::lock_guard lock(mutex_);
    return videoClock_.serial;
}

uint32_t MediaClock::getAudioSerial() const {
    std::lock_guard lock(mutex_);
    return audioClock_.serial;
}

double MediaClock::getMasterPTS() const {
    if (syncType_ == SyncType::VideoMaster) {
        return getVideoPTS();
    }

    return getAudioPTS();
}

double MediaClock::getVideoPTS() const {
    std::lock_guard lock(mutex_);
    if (videoClockAvailable_) {
        return videoClock_.pts;
    }

    return NAN;
}

double MediaClock::getAudioPTS() const {
    std::lock_guard lock(mutex_);
    if (audioClockAvailable_) {
        return audioClock_.pts;
    }

    return NAN;
}

void MediaClock::setVideoClock(double pts, uint32_t serial, double time) {
    std::lock_guard lock(mutex_);
    if (videoClockAvailable_ && serial == videoClock_.pSerial->load()) {
        awaitingVideoFrame_ = false;
        videoClock_.setTime(pts, serial, time);
    }
}

void MediaClock::setAudioClock(double pts, uint32_t serial, double time) {
    std::lock_guard lock(mutex_);
    if (audioClockAvailable_) {
        audioClock_.setTime(pts, serial, time);
    }
}

void MediaClock::setMasterClock(double pts, uint32_t serial) {
    std::lock_guard lock(mutex_);
    if (syncType_ == SyncType::VideoMaster && videoClockAvailable_) {
        videoClock_.setTime(pts, serial);
    }
    if (audioClockAvailable_) {
        audioClock_.setTime(pts, serial);
    }
}

void MediaClock::setVideoClock(double pts, uint32_t serial) {
    std::lock_guard lock(mutex_);
    if (videoClockAvailable_) {
        videoClock_.setTime(pts, serial);
    }
}

void MediaClock::setAudioClock(double pts, uint32_t serial) {
    std::lock_guard lock(mutex_);
    if (audioClockAvailable_ && serial == audioClock_.pSerial->load()) {
        audioClock_.setTime(pts, serial);
    }
}

void MediaClock::setMasterClock(double pts, double time) {
    std::lock_guard lock(mutex_);
    if (syncType_ == SyncType::VideoMaster && videoClockAvailable_) {
        videoClock_.setTime(pts, time);
    }
    if (audioClockAvailable_) {
        audioClock_.setTime(pts, time);
    }
}

void MediaClock::setVideoClock(double pts, double time) {
    std::lock_guard lock(mutex_);
    if (videoClockAvailable_) {
        videoClock_.setTime(pts, time);
    }
}

void MediaClock::setAudioClock(double pts, double time) {
    std::lock_guard lock(mutex_);
    if (audioClockAvailable_) {
        audioClock_.setTime(pts, time);
    }
}

float MediaClock::getSpeed() const {
    std::lock_guard lock(mutex_);
    float speed = audioClockAvailable_ ? static_cast<float>(audioClock_.speed) : 1.0;
    if (syncType_ == SyncType::VideoMaster) {
        speed = videoClockAvailable_ ? static_cast<float>(videoClock_.speed) : 1.0;
    }
    return speed;
}

void MediaClock::setSpeed(double pts, double time, float speed) {
    setMasterClock(pts, time);
    setSpeed(speed);
}

void MediaClock::setSpeed(float speed) {
    if (!std::isfinite(speed) || speed <= 0) {
        return;
    }
    std::lock_guard lock(mutex_);
    if (videoClockAvailable_) {
        // 当前帧已经显示的部分按旧倍率结算，剩余部分才使用新倍率。
        if (!std::isnan(videoAnchorTime_)) {
            const double now = CURRENT_TIME;
            videoElapsed_ = videoElapsedAt(now);
            videoAnchorTime_ = now;
        }
        videoClock_.speed = speed;
    }

    if (audioClockAvailable_) {
        audioClock_.speed = speed;
    }
}

void MediaClock::pauseMasterClock() {
    std::lock_guard lock(mutex_);
    videoElapsed_ = videoElapsedAt(CURRENT_TIME);
    videoAnchorTime_ = NAN;
    if (syncType_ == SyncType::VideoMaster && videoClockAvailable_) {
        videoClock_.paused = true;
    }
    if (audioClockAvailable_) {
        audioClock_.paused = true;
    }
}

void MediaClock::pauseVideoClock() {
    std::lock_guard lock(mutex_);
    if (videoClockAvailable_) {
        videoClock_.paused = true;
    }
}

void MediaClock::pauseAudioClock() {
    std::lock_guard lock(mutex_);
    if (audioClockAvailable_) {
        audioClock_.paused = true;
    }
}

bool MediaClock::getVideoClockPause() const {
    std::lock_guard lock(mutex_);
    return videoClockAvailable_ ? videoClock_.paused : true;
}

bool MediaClock::getAudioClockPause() const {
    std::lock_guard lock(mutex_);
    return audioClockAvailable_ ? audioClock_.paused : true;
}

void MediaClock::resumeClock() {
    std::lock_guard lock(mutex_);
    if (videoClockAvailable_) {
        if (std::isnan(videoAnchorTime_)) {
            videoAnchorTime_ = CURRENT_TIME;
        }
        videoClock_.paused = false;
    }

    if (audioClockAvailable_) {
        audioClock_.paused = false;
    }
}
