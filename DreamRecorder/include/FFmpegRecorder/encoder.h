//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#pragma once

#include <common/dataHandler.hpp>
#include <common/concurrentQueue.hpp>
#include <common/FFmpegPool.hpp>

#include <thread>
#include <mutex>

extern "C" {
#include <libavcodec/codec_id.h>
}

extern "C" {
    struct AVFrame;
    struct AVPacket;
    struct AVCodecContext;
    struct AVStream;
    struct AVFormatContext;
}

class Encoder : public DataHandler {
public:
    explicit Encoder(uint32_t queSize = 0) : frameQue_(queSize) {}
    ~Encoder() override;

    virtual bool prepare(AVCodecID codecID);
    int attachStream(AVFormatContext& output);

    void start();
    virtual void threadFunc(std::stop_token st);
    void stop();
    virtual void close();
    void exit();

protected:
    virtual bool initCodecContext(AVCodecID codecID) = 0;
    int encode(const AVFrame* frame, AVPacket* pkt);

protected:
    std::jthread thread_;
    std::atomic<bool> stopping_ = false;

    ConcurrentQueue<AVFrame*> frameQue_;
    AVCodecContext* codecCtx_ = nullptr;
    AVStream* stream_ = nullptr;
    AVRational streamTimeBase_{};
    std::mutex mtx_{};
    AVFramePool framePool_{};
};
