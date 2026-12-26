#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>

// Lock-free FPS and frame-time tracker updated on each presented D3D9 frame
// and sampled periodically by the Android UI overlay.
class FpsCounter {
public:
    using Clock = std::chrono::steady_clock;

    void onPresent(Clock::time_point now) {
        int64_t nowNs = toNs(now);
        if (!started_) {
            started_ = true;
            windowStart_ = now;
            lastFrame_ = now;
            windowFrames_ = 0;
            lastPresentNs_.store(nowNs, std::memory_order_relaxed);
            return;
        }
        auto gap = now - lastFrame_;
        lastFrame_ = now;
        // Discard long gaps across app pause/resume so the next window starts clean.
        if (gap > std::chrono::seconds(2) || gap < Clock::duration::zero()) {
            windowStart_ = now;
            windowFrames_ = 0;
            lastPresentNs_.store(nowNs, std::memory_order_relaxed);
            return;
        }
        ++windowFrames_;
        lastPresentNs_.store(nowNs, std::memory_order_relaxed);
        auto elapsed = now - windowStart_;
        bool firstPublish = published_.load(std::memory_order_relaxed) == 0
                && windowFrames_ >= 2 && elapsed >= std::chrono::milliseconds(50);
        if (firstPublish || elapsed >= std::chrono::milliseconds(350)) {
            double secs = std::chrono::duration<double>(elapsed).count();
            if (secs > 0.0) {
                double fps = double(windowFrames_) / secs;
                double ms = (secs * 1000.0) / double(windowFrames_);
                uint32_t fpsTenths = uint32_t(std::clamp(std::lround(fps * 10.0), 0l, 99999l));
                uint32_t msTenths = uint32_t(std::clamp(std::lround(ms * 10.0), 1l, 99999l));
                published_.store((uint64_t(fpsTenths) << 32) | uint64_t(msTenths), std::memory_order_relaxed);
            }
            windowStart_ = now;
            windowFrames_ = 0;
        }
    }

    // Packed (fpsTenths << 32) | msTenths; 0 when presentation has not started yet.
    uint64_t snapshot(Clock::time_point now) const {
        int64_t lastNs = lastPresentNs_.load(std::memory_order_relaxed);
        if (lastNs == 0) return 0;
        int64_t ageNs = toNs(now) - lastNs;
        if (ageNs > 2000000000ll) {
            uint32_t stalledMsTenths = uint32_t(std::clamp<int64_t>(ageNs / 100000ll, 1ll, 99999ll));
            return uint64_t(stalledMsTenths);
        }
        return published_.load(std::memory_order_relaxed);
    }

private:
    static int64_t toNs(Clock::time_point tp) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(tp.time_since_epoch()).count();
    }

    bool started_ = false;
    Clock::time_point windowStart_{};
    Clock::time_point lastFrame_{};
    unsigned windowFrames_ = 0;
    std::atomic<int64_t> lastPresentNs_{0};
    std::atomic<uint64_t> published_{0};
};
