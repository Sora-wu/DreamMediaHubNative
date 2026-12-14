//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#include <common/ffcore.hpp>
#include <FFmpegPlayer/FFmpegPlayer.h>
#include <FFmpegPlayer/demuxer.h>
#include <FFmpegPlayer/videoDecodec.h>
#include <FFmpegPlayer/audioDecodec.h>

#include <algorithm>

using namespace std::literals;
using namespace Dream;

namespace {
    constexpr std::size_t FRAME_VIDEO_SIZE = 3;
    constexpr std::size_t FRAME_AUDIO_SIZE = 16;
}

FFmpegPlayer::FFmpegPlayer() {
    avdevice_register_all();
    avformat_network_init();

    demuxer_ = std::make_unique<Demuxer>(clock_, [this](double targetPos) {
        return commitSeek(targetPos);
    });
    demuxer_->setNextHandler(this);
    demuxer_->setOnDemuxStatusChangedCallback([this](uint32_t serial, int errorCode) {
        onDemuxStatus(serial, errorCode);
    });

    const AVPacket& flushPkt = demuxer_->getFlushPkt();
    videoDecodec_ = std::make_unique<VideoDecodec>(flushPkt, serial_, clock_, FRAME_VIDEO_SIZE);
    videoDecodec_->setOnDecodecStatusChangedCallback([this](uint32_t serial) {
        tryComplete(serial);
    });
    audioDecodec_ = std::make_unique<AudioDecodec>(flushPkt, serial_, clock_, FRAME_AUDIO_SIZE);
    audioDecodec_->setOnDecodecStatusChangedCallback([this](uint32_t serial) {
        audioDecodec_->filterFlush();
        tryComplete(serial);
    });
}

FFmpegPlayer::~FFmpegPlayer() {
    stop();

    avformat_network_deinit();
}

bool FFmpegPlayer::open(const char* url) {
    std::lock_guard lock(mtx_);
    if (!demuxer_->open(url)) {
        return false;
    }

    std::vector<AVStream*> streams = demuxer_->getStreams();
    for (uint32_t i = 0; i < streams.size(); ++i) {
        AVStream* stream = streams[i];
        if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !videoDecodec_->isOpen()) {
            if (!videoDecodec_->openCodec(i, stream, *demuxer_->getAVFormatContext())) {
                return false;
            }
        }
        else if (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && !audioDecodec_->isOpen()) {
            if (!audioDecodec_->openCodec(i, stream)) {
                return false;
            }
        }
    }

    if (audioDecodec_->isOpen()) {
        audioDecodec_->reopen();
    }
    else {
        audioDecodec_ = nullptr;
        clock_.setMasterMode(SyncType::VideoMaster);
    }

    if (videoDecodec_->isOpen()) {
        videoDecodec_->reopen();
    }
    else {
        videoDecodec_ = nullptr;
        clock_.setMasterMode(SyncType::AudioMaster);
    }

    if (!videoDecodec_ && !audioDecodec_) {
        av_log(nullptr, AV_LOG_ERROR, "this media has no available track.\n");
        return false;
    }

    clock_.initClock(serial_, videoDecodec_ != nullptr, audioDecodec_ != nullptr);

    if (audioDecodec_) {
        audioDecodec_->start();
    }
    if (videoDecodec_) {
        videoDecodec_->start();
    }

    demuxer_->start();
    cacheTime_ = 0;
    return true;
}

void FFmpegPlayer::play() {
    std::lock_guard lock(mtx_);
    if (stopping_ || playbackCompleted_) {
        return;
    }
    clock_.resumeClock();

    if (videoDecodec_) {
        videoDecodec_->setPause(false);
    }

    if (audioDecodec_) {
        audioDecodec_->setPause(false);
    }
}

void FFmpegPlayer::pause() {
    clock_.pauseMasterClock();

    if (videoDecodec_) {
        videoDecodec_->setPause(true);
    }

    if (audioDecodec_) {
        audioDecodec_->setPause(true);
    }
}

bool FFmpegPlayer::isPlaying() const {
    if (clock_.getMasterMode() == SyncType::VideoMaster) {
        return !clock_.getVideoClockPause();
    }

    return !clock_.getAudioClockPause();
}

void FFmpegPlayer::stop() {
    std::call_once(onceFlag_, [this] {
        stopping_ = true;
        clock_.pauseMasterClock();

        demuxer_->cancelIO();
        {
            std::lock_guard lock(mtx_);
            requestStopDecoders();
        }

        // 一般情况下先停下游再停上游 先发停止令牌再join
        demuxer_->stop();
        joinDecoders();

        demuxer_->setOnSeekCallback(nullptr);
        setOnPlaybackCompletedCallback(nullptr);
    });
}

void FFmpegPlayer::requestStopDecoders() const {
    if (audioDecodec_) {
        audioDecodec_->requestStop();
    }

    if (videoDecodec_) {
        videoDecodec_->requestStop();
    }
}

void FFmpegPlayer::joinDecoders() const {
    if (audioDecodec_) {
        audioDecodec_->joinAndFlush();
    }

    if (videoDecodec_) {
        videoDecodec_->joinAndFlush();
    }
}

VideoSize FFmpegPlayer::getVideoSize() {
    return videoDecodec_ ? videoDecodec_->getVideoSize() : VideoSize{};
}

void FFmpegPlayer::seek(double targetPos) {
    if (stopping_) {
        return;
    }
    cacheTime_ = targetPos;
    demuxer_->seek(targetPos);
}

double FFmpegPlayer::getDuration() const {
    return static_cast<double>(demuxer_->getDuration() / AV_TIME_BASE);
}

double FFmpegPlayer::getCurrentTime() {
    if (demuxer_->hasPendingSeek()) {
        return cacheTime_;
    }
    double currentTime = clock_.getMasterClock();
    if (!isnan(currentTime)) {
        cacheTime_ = currentTime;
    }
    return cacheTime_;
}

float FFmpegPlayer::getSpeed() {
    return clock_.getSpeed();
}

void FFmpegPlayer::setSpeed(double speed) {
    if (audioDecodec_) {
        audioDecodec_->setSpeed(static_cast<float>(speed));
        return;
    }

    const double pts = clock_.getMasterPTS();
    clock_.setSpeed(pts, CURRENT_TIME, speed);
}

const VideoFrame* FFmpegPlayer::getVideoFrame() {
    if (!videoDecodec_) {
        return nullptr;
    }

    VideoFrame* frame = videoDecodec_->getVideoFrame();
    if (frame) {
        tryComplete(frame->serial);
    }
    return frame;
}

const AudioFrame* FFmpegPlayer::getAudioFrame() {
    if (!audioDecodec_) {
        return nullptr;
    }

    AudioFrame* frame = audioDecodec_->getAudioFrame();
    if (frame) {
        tryComplete(frame->serial);
    }
    return frame;
}

void FFmpegPlayer::updateAudioClock(double pts, uint32_t serial) {
    clock_.setAudioClock(pts, serial);
}

void FFmpegPlayer::setOnSeekCallback(const OnSeekCallback& cb) {
    demuxer_->setOnSeekCallback(cb);
}

void FFmpegPlayer::setOnPlaybackCompletedCallback(const OnPlaybackCompletedCallback& cb) {
    std::lock_guard lock(mtx_);
    onPlaybackCompletedCallback_ = cb;
}

void FFmpegPlayer::setMasterMode(SyncType syncType) {
    const SyncType currentMode = clock_.getMasterMode();
    if (currentMode == syncType) {
        return;
    }

    clock_.setMasterMode(syncType);
}

SyncType FFmpegPlayer::getMasterMode() const {
    return clock_.getMasterMode();
}

void FFmpegPlayer::handle(void* data) {
    AVPacket* pkt = static_cast<AVPacket*>(data);

    if (videoDecodec_ && pkt->stream_index == videoDecodec_->getStreamIndex()) {
        videoDecodec_->handle(pkt);
        return;
    }
    if (audioDecodec_ && pkt->stream_index == audioDecodec_->getStreamIndex()) {
        audioDecodec_->handle(pkt);
        return;
    }

    if (pkt != &demuxer_->getFlushPkt()) {
        av_packet_unref(pkt);
    }
}

std::optional<uint32_t> FFmpegPlayer::commitSeek(double targetPos) {
    std::lock_guard lock(mtx_);
    if (stopping_) {
        return std::nullopt;
    }

    const uint32_t next = ++serial_;
    demuxEof_ = false;
    playbackCompleted_ = false;
    cacheTime_ = targetPos;
    clock_.resetForSeek(targetPos, next);
    return next;
}

void FFmpegPlayer::onDemuxStatus(uint32_t serial, int errorCode) {
    OnPlaybackCompletedCallback cb;
    {
        std::lock_guard lock(mtx_);
        if (stopping_ || serial != serial_.load() || playbackCompleted_) {
            return;
        }
        if (errorCode == 0) {
            demuxEof_ = true;
        } else {
            stopping_ = true;
            playbackCompleted_ = true;
            pause();
            cb = onPlaybackCompletedCallback_;
        }
    }

    if (errorCode == 0) {
        // 两个解码器可能在 pushNullPacket 返回前已经报告 EOF。
        tryComplete(serial);
        return;
    }

    requestStopDecoders();
    if (cb) {
        cb(errorCode);
    }
}

void FFmpegPlayer::tryComplete(uint32_t serial) {
    // 解码结束后，本代不再产生普通帧。先在播放器锁外查询帧队列。
    const auto drained = [serial](const Decodec* decoder) {
        return !decoder || (decoder->isDecodeFinished(serial) && !decoder->hasBufferedFrames());
    };
    if (!drained(videoDecodec_.get()) || !drained(audioDecodec_.get())) {
        return;
    }

    OnPlaybackCompletedCallback cb;
    {
        std::lock_guard lock(mtx_);
        // 取队列快照后可能发生seek，这里和commitSeek使用同一把锁。
        if (stopping_ || serial != serial_.load() || !demuxEof_ || playbackCompleted_) {
            return;
        }
        playbackCompleted_ = true;
        clock_.pauseMasterClock();

        const int64_t duration = demuxer_->getDuration();
        if (duration != AV_NOPTS_VALUE) {
            clock_.setMasterClock(getDuration(), CURRENT_TIME);
        }
        cb = onPlaybackCompletedCallback_;
    }

    if (cb) {
        cb(0);
    }
}
