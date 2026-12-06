#pragma once
// Offline video output: raw RGBA frames are piped to an external ffmpeg process.
// Bounded queue + buffer pool (no per-frame allocation) + a writer thread, so the game thread never blocks on disk.
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mb {

struct VideoOptions {
    std::string ffmpegPath = "ffmpeg", outPath, codec = "libx264", preset = "medium", extraArgs;
    int width = 0, height = 0, fps = 60, crf = 18;
    bool flipVertical = true;   // glReadPixels is bottom-up
};

inline std::string quoteArg(const std::string& s) { return "\"" + s + "\""; }

inline std::string buildEncodeCommand(const VideoOptions& o) {
    std::string c = quoteArg(o.ffmpegPath) + " -y -loglevel error -f rawvideo -pix_fmt rgba -s " +
        std::to_string(o.width) + "x" + std::to_string(o.height) + " -framerate " + std::to_string(o.fps) + " -i -";
    if (o.flipVertical) c += " -vf vflip";
    c += " -c:v " + o.codec + " -pix_fmt yuv420p";
    if (o.codec.find("nvenc") != std::string::npos) c += " -rc vbr -cq " + std::to_string(o.crf);
    else c += " -crf " + std::to_string(o.crf) + " -preset " + o.preset;
    if (!o.extraArgs.empty()) c += " " + o.extraArgs;
    return c + " " + quoteArg(o.outPath);
}

// Mux the level music under the rendered video (video stream is copied, not re-encoded).
inline std::string buildMuxCommand(const std::string& ffmpeg, const std::string& video, const std::string& audio,
                                   double audioStartSec, double durationSec, const std::string& out) {
    return quoteArg(ffmpeg) + " -y -loglevel error -i " + quoteArg(video) + " -ss " + std::to_string(audioStartSec) +
           " -t " + std::to_string(durationSec) + " -i " + quoteArg(audio) +
           " -map 0:v -map 1:a -c:v copy -c:a aac -shortest " + quoteArg(out);
}

class VideoPipe {
public:
    ~VideoPipe() { close(); }
    static constexpr bool supported() {
#if defined(__ANDROID__) || defined(__APPLE__) && TARGET_OS_IPHONE
        return false;
#else
        return true;
#endif
    }
    bool open(const VideoOptions& o) {
        if (pipe_ || !supported() || o.width <= 0 || o.height <= 0) return false;
        std::string cmd = buildEncodeCommand(o);
#ifdef _WIN32
        cmd = "\"" + cmd + "\"";                 // cmd.exe strips the outer quotes
        pipe_ = _popen(cmd.c_str(), "wb");
#else
        pipe_ = popen(cmd.c_str(), "w");
#endif
        if (!pipe_) return false;
        frameBytes_ = static_cast<size_t>(o.width) * o.height * 4;
        done_ = false; failed_ = false;
        worker_ = std::thread([this] { run(); });
        return true;
    }
    // Reuse a buffer from the pool (allocates only until the pool is warm).
    std::vector<uint8_t> acquire() {
        std::lock_guard lk(m_);
        if (!pool_.empty()) { auto b = std::move(pool_.back()); pool_.pop_back(); return b; }
        return std::vector<uint8_t>(frameBytes_);
    }
    // Blocks while the queue is full: backpressure keeps memory bounded, and offline render has no deadline.
    bool push(std::vector<uint8_t>&& frame) {
        if (frame.size() != frameBytes_) return false;
        std::unique_lock lk(m_);
        cvPush_.wait(lk, [&] { return q_.size() < kMaxQueue || failed_ || !pipe_; });
        if (failed_ || !pipe_) return false;
        q_.push_back(std::move(frame));
        cvPop_.notify_one();
        return true;
    }
    int close() {
        if (!pipe_) return 0;
        { std::lock_guard lk(m_); done_ = true; }
        cvPop_.notify_all();
        if (worker_.joinable()) worker_.join();
#ifdef _WIN32
        int rc = _pclose(pipe_);
#else
        int rc = pclose(pipe_);
#endif
        pipe_ = nullptr;
        return rc;
    }
    bool failed() const { return failed_; }
    bool isOpen() const { return pipe_ != nullptr; }
private:
    void run() {
        for (;;) {
            std::vector<uint8_t> f;
            {
                std::unique_lock lk(m_);
                cvPop_.wait(lk, [&] { return !q_.empty() || done_; });
                if (q_.empty()) return;                 // done and drained
                f = std::move(q_.front()); q_.pop_front();
                cvPush_.notify_one();
            }
            if (std::fwrite(f.data(), 1, f.size(), pipe_) != f.size()) {
                std::lock_guard lk(m_); failed_ = true; cvPush_.notify_all(); return;
            }
            std::lock_guard lk(m_);
            if (pool_.size() < kMaxQueue + 2) pool_.push_back(std::move(f));
        }
    }
    static constexpr size_t kMaxQueue = 4;
    FILE* pipe_ = nullptr;
    std::thread worker_;
    std::mutex m_;
    std::condition_variable cvPush_, cvPop_;
    std::deque<std::vector<uint8_t>> q_;
    std::vector<std::vector<uint8_t>> pool_;
    size_t frameBytes_ = 0;
    bool done_ = false;
    std::atomic<bool> failed_{false};
};

} // namespace mb
