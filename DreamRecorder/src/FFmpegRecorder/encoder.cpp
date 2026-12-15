//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#include <FFmpegRecorder/encoder.h>
#include <common/ffcore.hpp>

Encoder::~Encoder() {
    if (codecCtx_) {
        avcodec_free_context(&codecCtx_);
        codecCtx_ = nullptr;
        stream_ = nullptr;
    }
}

bool Encoder::addStream(AVFormatContext& output, AVCodecID codecID) {
    AVCodec* codec = avcodec_find_encoder(codecID);
    if (!codec) {
        av_log(nullptr, AV_LOG_ERROR, "avcodec_find_encoder %d fail!\n", codecID);
        return false;
    }

    codecCtx_ = avcodec_alloc_context3(codec);
    if (!codecCtx_) {
        av_log(nullptr, AV_LOG_ERROR, "avcodec_alloc_context3 fail!\n");
        return false;
    }

    if (!initCodecContext(codecID)) {
        return false;
    }

    int res = avcodec_open2(codecCtx_, codec, nullptr);
    if (res < 0) {
        av_log(nullptr, AV_LOG_ERROR, "avcodec_open2 fail!\n");
        return false;
    }

    stream_ = avformat_new_stream(&output, codec);
    if (!stream_) {
        av_log(nullptr, AV_LOG_ERROR, "avformat_new_stream fail!\n");
        return false;
    }

    stream_->codecpar->codec_tag = 0;
    res = avcodec_parameters_from_context(stream_->codecpar, codecCtx_);
    if (res < 0) {
        av_log(nullptr, AV_LOG_ERROR, "avcodec_parameters_from_context fail!\n");
        return false;
    }

    return true;
}

void Encoder::start() {
    thread_ = std::jthread([this](std::stop_token st) {
        threadFunc(st);
    });
    FFUtils::setThreadName(thread_, "Encoder thread");
}

void Encoder::threadFunc(std::stop_token st)
{
    AVPacket* pkt = av_packet_alloc();

    while (!st.stop_requested()) {
        if (!encodePacket(pkt)) {
            if (st.stop_requested()) {
                break;
            }
        }

        handle(pkt);
    }

    av_packet_free(&pkt);
}

void Encoder::exit() {
    if (thread_.joinable()) {
        thread_.join();
    }
}

void Encoder::close() {
    frameQue_.close();
    thread_.request_stop();
}

bool Encoder::encodePacket(AVPacket* pkt) {
    int res = AVERROR(EAGAIN);
    bool padding = false;

    while (true) {
        AVFrame* paddingFrame = nullptr;
        do {
            res = avcodec_receive_packet(codecCtx_, pkt);
            if (res == AVERROR_EOF) {
                return false;
            }
            // 编码成功
            if (res == 0) {
                av_packet_rescale_ts(pkt, codecCtx_->time_base, stream_->time_base);
                pkt->stream_index = stream_->index;
                return true;
            }
        } while (res != AVERROR(EAGAIN));

        AVFrame* frame = nullptr;
        // 先查看是否有pad
        if (padding) {
            av_frame_move_ref(frame, paddingFrame);
            padding = false;
        }
        else {
            std::optional<AVFrame*> frameOpt = frameQue_.pop();
            if (!frameOpt) {
                return false;
            }
            frame = *frameOpt;
        }
        res = avcodec_send_frame(codecCtx_, frame);
        if (res == AVERROR(EAGAIN)) {
            padding = true;
            av_frame_move_ref(paddingFrame,  frame);
        }

        framePool_.put(frame);
    }
}