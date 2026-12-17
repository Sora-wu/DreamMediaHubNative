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

bool Encoder::prepare(AVCodecID codecID) {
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
        av_log(nullptr, AV_LOG_ERROR, "avcodec_open2 fail error: %s\n", FFUtils::getError(res).c_str());
        return false;
    }

    return true;
}

int Encoder::attachStream(AVFormatContext& output) {
    AVStream* stream = avformat_new_stream(&output, codecCtx_->codec);
    if (!stream) {
        av_log(nullptr, AV_LOG_ERROR, "avformat_new_stream fail!\n");
        return AVERROR(ENOMEM);
    }

    const int res = avcodec_parameters_from_context(stream->codecpar, codecCtx_);
    if (res < 0) {
        av_log(nullptr, AV_LOG_ERROR, "avcodec_parameters_from_context fail error: %s\n", FFUtils::getError(res).c_str());
        return res;
    }

    stream_ = stream;
    stream_->codecpar->codec_tag = 0;
    stream_->time_base = streamTimeBase_;

    return 0;
}

void Encoder::start() {
    thread_ = std::jthread([this](std::stop_token st) {
        threadFunc(st);
    });
    FFUtils::setThreadName(thread_, "Encoder thread");
}

void Encoder::threadFunc(std::stop_token) {
    AVPacket* pkt = av_packet_alloc();
    int res = pkt ? 0 : AVERROR(ENOMEM);

    while (res == 0) {
        std::optional<AVFrame*> frameOpt = frameQue_.pop();
        if (!frameOpt) {
            // 队列已经关闭，发送空帧，flush编码器
            res = encode(nullptr, pkt);
            break;
        }

        AVFrame* frame = *frameOpt;
        res = encode(frame, pkt);
        framePool_.put(frame, false);
    }

    // 编码出错导致线程退出
    if (res < 0) {
        stopping_ = true;
        frameQue_.close();
        while (auto frame = frameQue_.try_pop()) {
            framePool_.put(*frame, false);
        }

        av_log(nullptr, AV_LOG_ERROR, "encode error: %s\n", FFUtils::getError(res).c_str());
    }

    av_packet_free(&pkt);
}

void Encoder::stop() {
    stopping_ = true;
}

void Encoder::close() {
    frameQue_.close();
}

void Encoder::exit() {
    thread_.request_stop();
    if (thread_.joinable()) {
        thread_.join();
    }
}

int Encoder::encode(const AVFrame* frame, AVPacket* pkt) {
    bool accepted = false;
    
    while (true) {
        if (!accepted) {
            int res = avcodec_send_frame(codecCtx_, frame);
            if (res == 0) {
                accepted = true;
            }
            else if (res != AVERROR(EAGAIN)) {
                return res;
            }
        }

        int res = avcodec_receive_packet(codecCtx_, pkt);
        if (res == AVERROR(EAGAIN)) {
            if (accepted && frame) {
                // 传进来的frame已经被消耗完毕，可以退出了
                return 0;
            }
            // send 和 receive 同时 EAGAIN，不应该发生
            return AVERROR_BUG;
        }
        if (res == AVERROR_EOF && accepted && !frame) {
            // 编码器已经flush完毕，可以退出了
            return 0;
        }
        if (res < 0) {
            return res;
        }

        av_packet_rescale_ts(pkt, codecCtx_->time_base, stream_->time_base);
        const AVRational fps = codecCtx_->framerate;
        if (pkt->duration <= 0 && codecCtx_->codec_type == AVMEDIA_TYPE_VIDEO && fps.num > 0 && fps.den > 0) {
            pkt->duration = av_rescale_q(1, av_inv_q(fps), stream_->time_base);
        }

        pkt->stream_index = stream_->index;
        handle(pkt);
        av_packet_unref(pkt);
    }
}