#include "platform.hpp"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace platform {

namespace {

bool gRunning = true;
int gFrameCount = 0;
int gMaxFrames = 760;
int64_t gVirtualTimeMs = 1000;
int32_t gPeakAudioSample = 0;
AudioRenderFn gAudioCb;
std::string gDumpDir = "/tmp/sonic_vita_test";

void savePpm(const std::string& path, const uint32_t* argb, int w, int h) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; ++i) {
        uint8_t rgb[3] = {
            static_cast<uint8_t>((argb[i] >> 16) & 0xFFu),
            static_cast<uint8_t>((argb[i] >> 8) & 0xFFu),
            static_cast<uint8_t>(argb[i] & 0xFFu)
        };
        std::fwrite(rgb, 1, 3, f);
    }
    std::fclose(f);
}

} // namespace

bool init() {
    std::filesystem::create_directories(gDumpDir);
    if (const char* envFrames = std::getenv("HEADLESS_MAX_FRAMES")) {
        gMaxFrames = std::atoi(envFrames);
    }
    gRunning = true;
    gFrameCount = 0;
    gPeakAudioSample = 0;
    return true;
}

void shutdown() {
    std::printf("[HEADLESS] Completed %d frames, peak audio PCM amplitude = %d\n", gFrameCount, gPeakAudioSample);
    gRunning = false;
}

bool isRunning() {
    return gRunning;
}

void requestExit() {
    gRunning = false;
}

std::string getJarPath() {
    if (const char* p = std::getenv("SONIC_JAR_PATH")) return p;
    return "Sonic-Unleashed_J2ME_EN_v129.jar";
}

std::string getSaveDir() {
    return gDumpDir;
}

int64_t currentTimeMillis() {
    return gVirtualTimeMs;
}

void sleepMillis(int64_t ms) {
    gVirtualTimeMs += (ms > 0 ? ms : 16);
    if (gAudioCb) {
        int16_t pcm[2048 * 2];
        gAudioCb(pcm, 2048);
        for (int i = 0; i < 2048 * 2; ++i) {
            int32_t a = pcm[i] < 0 ? -pcm[i] : pcm[i];
            if (a > gPeakAudioSample) gPeakAudioSample = a;
        }
    }
}

void presentFrame(const uint32_t* argbPixels, int width, int height) {
    gFrameCount++;
    gVirtualTimeMs += 62;

    if (gFrameCount == 315 || gFrameCount == 360 || gFrameCount == 420 ||
        gFrameCount == 500 || gFrameCount == 620 || gFrameCount == 740) {
        char fname[256];
        std::snprintf(fname, sizeof(fname), "%s/frame_%04d.ppm", gDumpDir.c_str(), gFrameCount);
        savePpm(fname, argbPixels, width, height);
        std::printf("[HEADLESS] Saved %s\n", fname);
    }

    if (gFrameCount >= gMaxFrames) {
        gRunning = false;
    }
}

std::vector<KeyEvent> pollInput() {
    std::vector<KeyEvent> evs;
    auto tapKey = [&](int frame, int32_t key) {
        if (gFrameCount == frame) evs.push_back({key, true});
        if (gFrameCount == frame + 3) evs.push_back({key, false});
    };
    // Press YES on Sound Prompt (shown around frame 280)
    tapKey(290, -21);
    // Title screen -> Main Menu
    tapKey(335, 53);
    tapKey(375, 53);
    // Main Menu -> Start New Game -> Skip intro story
    tapKey(410, 53);
    tapKey(445, -21);
    tapKey(475, 53);
    tapKey(515, 53);
    tapKey(550, -21);
    tapKey(585, 53);
    // Move right and jump in Stage 1!
    if (gFrameCount == 640) evs.push_back({-5, true});
    if (gFrameCount == 680) evs.push_back({50, true});
    if (gFrameCount == 690) evs.push_back({50, false});
    if (gFrameCount == 730) evs.push_back({-5, false});
    return evs;
}

void setAudioCallback(AudioRenderFn fn) {
    gAudioCb = std::move(fn);
}

void setMasterVolume(int /*percent*/) {}

void logInfo(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stdout, fmt, ap);
    std::fprintf(stdout, "\n");
    va_end(ap);
}

void logError(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    std::fprintf(stderr, "\n");
    va_end(ap);
}

} // namespace platform
