#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace platform {

struct KeyEvent {
    int32_t keyCode;
    bool pressed;
};

using AudioRenderFn = std::function<void(int16_t* stereoOut, int numFrames)>;

// Platform lifecycle
bool init();
void shutdown();
bool isRunning();
void requestExit();

// Paths
std::string getJarPath();
std::string getSaveDir();

// Timing
int64_t currentTimeMillis();
void sleepMillis(int64_t ms);

// Video: present 176x220 0xAARRGGBB framebuffer
void presentFrame(const uint32_t* argbPixels, int width, int height);

// Input: poll hardware inputs and return newly queued J2ME key events
std::vector<KeyEvent> pollInput();

// Audio: register stereo 44100 Hz PCM render callback
void setAudioCallback(AudioRenderFn fn);
void setMasterVolume(int percent); // 0..100

// Logging
void logInfo(const char* fmt, ...);
void logError(const char* fmt, ...);

} // namespace platform
