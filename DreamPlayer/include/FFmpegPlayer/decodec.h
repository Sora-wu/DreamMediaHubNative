//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#pragma once

#include <common/dataHandler.hpp>
#include <common/FFmpegPool.hpp>
#include <common/ffcore.hpp>
#include <FFmpegPlayer/taskQueue.h>
#include <DreamPlayer/structs.h>

#include <mutex>
#include <thread>

enum class PacketType {
    DATA = 0,
    PACKET_EOF = 1,
    FLUSH = 2
};

struct Frame {
    AVFrame* frame{};
    uint32_t serial{};
    double pts{};
    double duration{};
};

struct Packet {
    AVPacket pkt{};
    PacketType type = PacketType::DATA;
    int64_t target = AV_NOPTS_VALUE;
    uint32_t serial = 0;
};

using OnDecodecFinishedCallback = std::function<void(uint32_t)>;

class Decodec : public DataHandler {
public:
    explicit Decodec(const AVPacket& flushPkt, const std::atomic<uint32_t>& serial, std::size_t frameQueueSize)
        : flushPkt_(flushPkt), serial_(serial), frameQue_(frameQueueSize) {}
    ~Decodec() override {
        Decodec::cleanup();
    }

    virtual bool openCodec(int streamIndex, AVStream* stream);
    virtual void reopen();
    virtual void start();
    virtual void stop();

    [[nodiscard]] bool isOpen() const {
        return streamIndex_ != -1;
    }

    [[nodiscard]] int getStreamIndex() const {
        return streamIndex_;
    }

    [[nodiscard]] uint64_t getTimer() const {
        return decodecTimer_;
    }

    void handle(void* data) override;

    void flush();
    void shutdown();

    [[nodiscard]] bool isDecodeFinished(uint32_t serial) const;
    [[nodiscard]] bool hasBufferedFrames() const;
    void setPause(bool isPause) {
        isPause_ = isPause;
    }

    void setOnDecodecStatusChangedCallback(const OnDecodecFinishedCallback& cb) {
        onDecodecFinishedCallback_ = cb;
    }

protected:
    virtual void threadFunc(std::stop_token st) = 0;

    virtual void cleanup();
    [[nodiscard]] virtual bool decode(AVFrame* frame);
    void pushFrame(AVFrame* frame, double pts, double duration);
    bool acquireFrame(Frame& out);
    void releaseFrame(Frame& frame);

protected:
    TaskQueue<Decodec> taskQueue_;
    std::jthread thread_;

    const AVPacket& flushPkt_;
    AVFramePool framePool_;
    ConcurrentQueue<Packet> pktQue_;
    ConcurrentQueue<Frame> frameQue_;
    const std::atomic<uint32_t>& serial_;
    std::mutex mtx_{};

    AVCodecContext* codecCtx_ = nullptr;
    AVStream* stream_ = nullptr;
    int streamIndex_ = -1;
    std::atomic<uint32_t> decodecSerial_ = 0;
    std::atomic<int64_t> finishedSerial_ = -1;
    std::atomic<double> decodecTimer_ = 0;
    bool decodeTimerValid_ = false;

    std::atomic<bool> isPause_ = true;

    OnDecodecFinishedCallback onDecodecFinishedCallback_ = nullptr;
};