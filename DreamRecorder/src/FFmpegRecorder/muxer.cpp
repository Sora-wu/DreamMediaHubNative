//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#include <common/ffcore.hpp>
#include <FFmpegRecorder/muxer.h>

#include <cstring>
#include <unordered_map>

using namespace std::literals;

namespace {
    constexpr uint32_t VIDEO_STREAM_INDEX = 0;
    constexpr uint32_t AUDIO_STREAM_INDEX = 1;

    const char* getFormatName(const char* path) {
        if (path == nullptr) {
            return nullptr;
        }

        static const std::unordered_map<std::string, std::string> formatNameMap = {
            {"rtmp", "flv"}
        };

        const size_t len = std::strlen(path);
        for (const auto& pair : formatNameMap) {
            const std::string& protocol = pair.first;
            size_t protoLen = protocol.size();

            if (len >= protoLen + 3 &&
                std::strncmp(path, protocol.c_str(), protoLen) == 0 &&
                path[protoLen] == ':' &&
                path[protoLen + 1] == '/' &&
                path[protoLen + 2] == '/') {
                return pair.second.c_str();
            }
        }

        return nullptr;
    }
}

Muxer::~Muxer() {
    cleanup();
}

std::pair<AVFormatContext*, int> Muxer::init(const char* path) {
    cleanup();

    const char* formatName = getFormatName(path);
    int res = avformat_alloc_output_context2(&fmtCtx_, nullptr, formatName, path);
    if (res < 0) {
        av_log(nullptr, AV_LOG_ERROR, "avformat_alloc_output_context2 failed\n");
        return {nullptr, res };
    }

    res = av_dict_set(&fmtCtx_->metadata, "description", "Packed by DreamRecorder, author sora_wu", 0);
    if (res < 0) {
        av_log(nullptr, AV_LOG_WARNING, "Failed to set recording description\n");
        return {nullptr, res };
    }

    return { fmtCtx_, res };
}

int Muxer::writeHeader(const char *path) {
    if (headerWritten_ || !fmtCtx_ || !fmtCtx_->nb_streams) {
        return AVERROR(EINVAL);
    }

    int res = avio_open(&fmtCtx_->pb, path, AVIO_FLAG_WRITE);
    if (res < 0) {
        av_log(nullptr, AV_LOG_ERROR, "avio_open failed\n");
        return res;
    }

    res = avformat_write_header(fmtCtx_, nullptr);
    if (res < 0) {
        char error[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(res, error, sizeof(error));
        av_log(nullptr, AV_LOG_ERROR, "avformat_write_header failed error: %s\n", error);
        avio_closep(&fmtCtx_->pb);
        return res;
    }

    headerWritten_ = true;

    return res;
}

void Muxer::cleanup() {
    if (!fmtCtx_) {
        return;
    }

    if (headerWritten_) {
        int res = av_write_trailer(fmtCtx_);
        if (res != 0) {
            av_log(nullptr, AV_LOG_ERROR, "av_write_trailer failed error: %s\n", FFUtils::getError(res).c_str());
        }

        if (fmtCtx_->pb) {
            if (int res = avio_close(fmtCtx_->pb) < 0) {
                av_log(nullptr, AV_LOG_ERROR, "avio_close failed: %s\n", FFUtils::getError(res).c_str());
            }
        }

        headerWritten_ = false;
    }

    avformat_free_context(fmtCtx_);
    fmtCtx_ = nullptr;
}

void Muxer::start() {
    thread_ = std::jthread([this](std::stop_token st) {
        threadFunc(st);
    });
    FFUtils::setThreadName(thread_, "Muxer thread");
}

void Muxer::threadFunc(std::stop_token st) {
    while (!st.stop_requested()) {
        AVPacket* pkt = getPacket();
        if (!pkt) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }

        int res = av_interleaved_write_frame(fmtCtx_, pkt);
        if (res < 0) {
            av_log(nullptr, AV_LOG_ERROR, "av_interleaved_write_frame failed error: %s\n", FFUtils::getError(res).c_str());
            packetPool_.put(pkt, false);
            break;
        }

        packetPool_.put(pkt, false);
    }

    av_log(nullptr, AV_LOG_INFO, "muxer thread end\n");
}

void Muxer::close() {
    videoPktQue_.close();
    audioPktQue_.close();
}

void Muxer::exit() {
    while (!videoPktQue_.empty() || !audioPktQue_.empty()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    thread_.request_stop();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void Muxer::handle(void* data) {
    AVPacket* pkt = static_cast<AVPacket*>(data);
    AVPacket* pushPkt =  packetPool_.get();
    av_packet_ref(pushPkt, pkt);

    if (pkt->stream_index == VIDEO_STREAM_INDEX) {
        videoPktQue_.push(pushPkt);
    }
    if (pkt->stream_index == AUDIO_STREAM_INDEX) {
        audioPktQue_.push(pushPkt);
    }
}

AVPacket* Muxer::getPacket() {
    if (videoPktQue_.empty() && audioPktQue_.empty()) {
        return nullptr;
    }
    if (!videoPktQue_.empty() && audioPktQue_.empty()) {
        return *videoPktQue_.try_pop();
    }
    if (videoPktQue_.empty() && !audioPktQue_.empty()) {
        return *audioPktQue_.try_pop();
    }

    AVRational videoTB = fmtCtx_->streams[VIDEO_STREAM_INDEX]->time_base;
    AVRational audioTB = fmtCtx_->streams[AUDIO_STREAM_INDEX]->time_base;
    int64_t videoTime = 0;
    int64_t audioTime = 0;
    videoPktQue_.visit_front([&](const AVPacket* frame) {
        videoTime = av_rescale_q(frame->pts, videoTB, AV_TIME_BASE_Q);
    });
    audioPktQue_.visit_front([&](const AVPacket* frame) {
        audioTime = av_rescale_q(frame->pts, audioTB, AV_TIME_BASE_Q);
    });

    // 谁少谁优先处理
    if (videoTime < audioTime) {
        return *videoPktQue_.try_pop();
    }

    return *audioPktQue_.try_pop();
}
