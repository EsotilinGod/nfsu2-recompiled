#include "../android/app/src/main/cpp/fps_counter.h"
#include <cstdio>
#include <cstdlib>

using namespace std::chrono;

static void require(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

int main() {
    using Clock = FpsCounter::Clock;
    FpsCounter counter;
    auto t = Clock::time_point(seconds(10));

    require(counter.snapshot(t) == 0, "snapshot before first present must be 0");

    // First present starts tracking; quick initial publish happens after >= 50 ms and >= 2 frames.
    counter.onPresent(t);
    require(counter.snapshot(t) == 0, "single frame has no interval yet");

    for (int i = 0; i < 4; ++i) {
        t += microseconds(16667);  // ~60 FPS
        counter.onPresent(t);
    }
    uint64_t early = counter.snapshot(t);
    uint32_t earlyFps = uint32_t(early >> 32);
    uint32_t earlyMs = uint32_t(early & 0xFFFFFFFFu);
    require(earlyFps >= 595 && earlyFps <= 605, "initial 60 FPS publish in tenths");
    require(earlyMs >= 165 && earlyMs <= 168, "initial 16.7 ms frame time in tenths");

    // Sustained 120 FPS over two 350 ms windows so the second window is pure 120 FPS.
    for (int i = 0; i < 90; ++i) {
        t += microseconds(8333);
        counter.onPresent(t);
    }
    uint64_t fast = counter.snapshot(t);
    uint32_t fastFps = uint32_t(fast >> 32);
    uint32_t fastMs = uint32_t(fast & 0xFFFFFFFFu);
    require(fastFps >= 1190 && fastFps <= 1210, "120 FPS window in tenths");
    require(fastMs >= 82 && fastMs <= 85, "8.3 ms frame time in tenths");

    // Stall > 2 seconds drops reported FPS to 0 while keeping non-zero packed value.
    auto stalled = t + milliseconds(2500);
    uint64_t stalledSnap = counter.snapshot(stalled);
    require(stalledSnap != 0 && (stalledSnap >> 32) == 0, "stall > 2s reports 0 FPS");

    // Resume after a 5-second pause resets the window cleanly to 30 FPS.
    t += seconds(5);
    counter.onPresent(t);
    for (int i = 0; i < 15; ++i) {
        t += microseconds(33333);
        counter.onPresent(t);
    }
    uint64_t resumed = counter.snapshot(t);
    uint32_t resumedFps = uint32_t(resumed >> 32);
    require(resumedFps >= 295 && resumedFps <= 305, "post-pause resume reports clean 30 FPS");

    std::puts("FPS counter passed: startup, 60/120/30 FPS windows, stall decay, and pause/resume reset");
    return 0;
}
