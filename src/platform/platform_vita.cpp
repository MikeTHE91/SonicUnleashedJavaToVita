#include "platform.hpp"

#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/touch.h>
#include <vita2d.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

// VitaSDK heap and main thread stack configuration for JVM + Graphics
unsigned int _newlib_heap_size_user = 128 * 1024 * 1024;
unsigned int sceUserMainThreadStackSize = 2 * 1024 * 1024;

namespace platform {

namespace {

constexpr int kScreenW = 960;
constexpr int kScreenH = 544;
constexpr int kGameW = 176;
constexpr int kGameH = 220;
constexpr int kAudioSamples = 1024;
constexpr const char* kSettingsPath = "ux0:data/SOUN00129/settings.cfg";

// J2ME Motorola 176x220 keycodes matched to d.class
constexpr int32_t kKeyUp        = -1;
constexpr int32_t kKeyDown      = -6;
constexpr int32_t kKeyLeft      = -2;
constexpr int32_t kKeyRight     = -5;
constexpr int32_t kKeyFire      = 53;   // '5' (OK / Boost / Attack)
constexpr int32_t kKeyJump      = 50;   // '2' (Jump)
constexpr int32_t kKeyCrouch    = 56;   // '8' (Crouch / Ball)
constexpr int32_t kKeyJumpLeft  = 49;   // '1' (Jump Left)
constexpr int32_t kKeyJumpRight = 51;   // '3' (Jump Right)
constexpr int32_t kKeyBallLeft  = 55;   // '7' (Sonic Ball Left)
constexpr int32_t kKeyBallRight = 57;   // '9' (Sonic Ball Right)
constexpr int32_t kKeySoftLeft  = -21;  // Left Softkey (Yes / Select)
constexpr int32_t kKeySoftRight = -22;  // Right Softkey (No / Back / Pause)

enum class ScaleMode : int {
    Fullscreen = 0, // 960x544 Full Screen (DEFAULT)
    AspectFit  = 1, // 435x544 exact aspect ratio with Day/Night bezel
    Integer2x  = 2, // 352x440 pixel-perfect 2x integer scale with bezel
    WideCrop   = 3  // 960x544 widescreen proportional fill (balanced aspect)
};

enum class ScanlineMode : int {
    Off = 0,
    Subtle = 1,
    Crisp = 2
};

enum class SpeedMode : int {
    Normal = 0, // 1.0x authentic J2ME cadence
    Smooth = 1, // 1.35x snappier Vita cadence
    Turbo  = 2  // 1.75x turbo speed
};

std::atomic<bool> gRunning{true};
std::atomic<int> gMasterVolume{85};

vita2d_texture* gGameTex = nullptr;
vita2d_texture* gBezelTex = nullptr;
vita2d_texture* gScanlineTex = nullptr;
vita2d_pgf* gPgf = nullptr;

// Persistent user settings (Fullscreen 960x544 by default)
ScaleMode gScaleMode = ScaleMode::Fullscreen;
ScanlineMode gScanlines = ScanlineMode::Off;
SpeedMode gSpeedMode = SpeedMode::Normal;
bool gBilinear = false;
bool gSwapJumpBoost = false; // false (default): X=Jump, O=OK/Boost/Attack; true: X=OK/Boost/Attack, O=Jump
bool gShowFps = false;

bool gMenuOpen = false;
int gMenuCursor = 0;

// FPS measurement
int64_t gFpsLastMs = 0;
int gFpsCounter = 0;
float gMeasuredFps = 0.0f;

// Track pressed state for each logical J2ME key
struct KeyState {
    bool up = false;
    bool down = false;
    bool left = false;
    bool right = false;
    bool fire = false;
    bool jump = false;
    bool crouch = false;
    bool jumpLeft = false;
    bool jumpRight = false;
    bool ballLeft = false;
    bool ballRight = false;
    bool softLeft = false;
    bool softRight = false;
};

KeyState gPrevKeys{};
uint32_t gPrevButtons = 0;
bool gPrevTouchMenu = false;

// Audio thread state (lock-free spinlock for universal VitaSDK compatibility)
std::atomic_flag gAudioLock = ATOMIC_FLAG_INIT;
AudioRenderFn gAudioCb;
SceUID gAudioThread = -1;
std::atomic<bool> gAudioStop{false};

void loadSettings() {
    FILE* f = std::fopen(kSettingsPath, "rb");
    if (!f) return;
    int vals[8] = {0, 0, 0, 0, 0, 85, 0, 0};
    if (std::fscanf(f, "%d %d %d %d %d %d %d",
                    &vals[0], &vals[1], &vals[2], &vals[3], &vals[4], &vals[5], &vals[6]) >= 6) {
        gScaleMode = static_cast<ScaleMode>(std::clamp(vals[0], 0, 3));
        gBilinear = (vals[1] != 0);
        gScanlines = static_cast<ScanlineMode>(std::clamp(vals[2], 0, 2));
        gSwapJumpBoost = (vals[3] != 0);
        gSpeedMode = static_cast<SpeedMode>(std::clamp(vals[4], 0, 2));
        gMasterVolume.store(std::clamp(vals[5], 0, 100));
        gShowFps = (vals[6] != 0);
    }
    std::fclose(f);
}

void saveSettings() {
    FILE* f = std::fopen(kSettingsPath, "wb");
    if (!f) return;
    std::fprintf(f, "%d %d %d %d %d %d %d\n",
                 static_cast<int>(gScaleMode),
                 gBilinear ? 1 : 0,
                 static_cast<int>(gScanlines),
                 gSwapJumpBoost ? 1 : 0,
                 static_cast<int>(gSpeedMode),
                 gMasterVolume.load(),
                 gShowFps ? 1 : 0);
    std::fclose(f);
}

int audioThreadEntry(SceSize /*args*/, void* /*argp*/) {
    int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, kAudioSamples, 44100, SCE_AUDIO_OUT_MODE_STEREO);
    if (port < 0) return 0;

    int16_t buf[kAudioSamples * 2];
    while (!gAudioStop.load()) {
        AudioRenderFn cb;
        while (gAudioLock.test_and_set(std::memory_order_acquire)) {}
        cb = gAudioCb;
        gAudioLock.clear(std::memory_order_release);
        if (cb && !gMenuOpen) {
            cb(buf, kAudioSamples);
            int vol = gMasterVolume.load();
            if (vol < 100) {
                for (int i = 0; i < kAudioSamples * 2; ++i) {
                    buf[i] = static_cast<int16_t>((buf[i] * vol) / 100);
                }
            }
        } else {
            std::memset(buf, 0, sizeof(buf));
        }
        sceAudioOutOutput(port, buf);
    }

    sceAudioOutReleasePort(port);
    return 0;
}

void applyTextureFilter() {
    if (!gGameTex) return;
    SceGxmTextureFilter filt = gBilinear ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT;
    vita2d_texture_set_filters(gGameTex, filt, filt);
}

void buildScanlineTexture() {
    gScanlineTex = vita2d_create_empty_texture_format(4, kScreenH, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR);
    if (!gScanlineTex) return;
    vita2d_texture_set_filters(gScanlineTex, SCE_GXM_TEXTURE_FILTER_POINT, SCE_GXM_TEXTURE_FILTER_POINT);
    uint32_t* dst = static_cast<uint32_t*>(vita2d_texture_get_datap(gScanlineTex));
    unsigned int stride = vita2d_texture_get_stride(gScanlineTex) / 4;
    for (int y = 0; y < kScreenH; ++y) {
        uint32_t col = ((y & 1) == 0) ? RGBA8(0, 0, 0, 0) : RGBA8(0, 0, 0, 255);
        for (int x = 0; x < 4; ++x) {
            dst[y * stride + x] = col;
        }
    }
}

void drawSideLegend() {
    if (!gPgf) return;
    if (gScaleMode == ScaleMode::Fullscreen || gScaleMode == ScaleMode::WideCrop) return;

    const unsigned int gold = RGBA8(255, 210, 60, 255);
    const unsigned int cyan = RGBA8(110, 220, 255, 255);
    const unsigned int white = RGBA8(240, 244, 255, 255);
    const unsigned int muted = RGBA8(165, 180, 210, 255);

    vita2d_pgf_draw_text(gPgf, 30, 56, gold, 1.05f, "SONIC UNLEASHED");
    vita2d_pgf_draw_text(gPgf, 30, 82, cyan, 0.78f, "PS Vita Edition");

    vita2d_pgf_draw_text(gPgf, 30, 140, gold, 0.85f, "MOVEMENT");
    vita2d_pgf_draw_text(gPgf, 30, 168, white, 0.78f, "D-Pad / L-Stick : Move");
    vita2d_pgf_draw_text(gPgf, 30, 194, white, 0.78f, "R-Stick : Diag Jump/Ball");

    vita2d_pgf_draw_text(gPgf, 30, 250, gold, 0.85f, "ACTION");
    if (!gSwapJumpBoost) {
        vita2d_pgf_draw_text(gPgf, 30, 278, white, 0.78f, "Cross : Jump");
        vita2d_pgf_draw_text(gPgf, 30, 304, white, 0.78f, "Circle : OK / Boost / Atk");
    } else {
        vita2d_pgf_draw_text(gPgf, 30, 278, white, 0.78f, "Cross : OK / Boost / Atk");
        vita2d_pgf_draw_text(gPgf, 30, 304, white, 0.78f, "Circle : Jump");
    }
    vita2d_pgf_draw_text(gPgf, 30, 330, white, 0.78f, "Square : Spin / Crouch");

    vita2d_pgf_draw_text(gPgf, 30, 495, muted, 0.72f, "Touch L/R : Softkeys");

    vita2d_pgf_draw_text(gPgf, 732, 56, gold, 0.85f, "SOFTKEYS & MENU");
    vita2d_pgf_draw_text(gPgf, 732, 86, white, 0.78f, "L / Tri : Left Key (OK)");
    vita2d_pgf_draw_text(gPgf, 732, 114, white, 0.78f, "R / Start : Pause / Back");
    vita2d_pgf_draw_text(gPgf, 732, 142, cyan, 0.78f, "SELECT : Vita Options");

    vita2d_pgf_draw_text(gPgf, 732, 215, gold, 0.85f, "ENHANCEMENTS");
    const char* scaleStr = (gScaleMode == ScaleMode::AspectFit) ? "Aspect Fit" : "2x Pixel Sharp";
    const char* speedStr = (gSpeedMode == SpeedMode::Normal) ? "1.0x" : (gSpeedMode == SpeedMode::Smooth ? "1.35x" : "1.75x");
    vita2d_pgf_draw_textf(gPgf, 732, 245, white, 0.76f, "Scale : %s", scaleStr);
    vita2d_pgf_draw_textf(gPgf, 732, 271, white, 0.76f, "Filter : %s", gBilinear ? "Smooth" : "Nearest");
    vita2d_pgf_draw_textf(gPgf, 732, 297, white, 0.76f, "Speed : %s", speedStr);
    vita2d_pgf_draw_textf(gPgf, 732, 323, white, 0.76f, "Volume : %d%%", gMasterVolume.load());

    vita2d_pgf_draw_text(gPgf, 732, 465, muted, 0.72f, "Saves : ux0:data/SOUN00129");
    vita2d_pgf_draw_text(gPgf, 732, 495, muted, 0.72f, "Compact GM Synth + Fast VM");
}

void drawFpsHud() {
    if (!gShowFps || !gPgf) return;
    vita2d_draw_rectangle(10, 10, 210, 28, RGBA8(0, 0, 0, 165));
    const char* spd = (gSpeedMode == SpeedMode::Normal) ? "1.0x" : (gSpeedMode == SpeedMode::Smooth ? "1.35x" : "1.75x");
    vita2d_pgf_draw_textf(gPgf, 18, 30, RGBA8(100, 255, 160, 255), 0.78f,
                          "FPS: %.1f  |  SPD: %s", gMeasuredFps, spd);
}

void drawQuickMenuOverlay() {
    if (!gMenuOpen) return;

    vita2d_draw_rectangle(0, 0, kScreenW, kScreenH, RGBA8(4, 8, 18, 195));
    vita2d_draw_rectangle(190, 42, 580, 460, RGBA8(14, 22, 44, 248));
    vita2d_draw_rectangle(190, 42, 580, 4, RGBA8(255, 204, 51, 255));
    vita2d_draw_rectangle(190, 498, 580, 4, RGBA8(255, 204, 51, 255));

    if (!gPgf) return;

    vita2d_pgf_draw_text(gPgf, 305, 82, RGBA8(255, 212, 68, 255), 1.10f, "SONIC UNLEASHED — VITA");

    const char* scaleNames[] = {
        "Fullscreen (960x544)",
        "Aspect Fit (435x544)",
        "2x Integer Sharp (352x440)",
        "Wide Zoom Fill (960x544)"
    };
    const char* scanNames[] = {"Off", "Subtle LCD", "Crisp Scanlines"};
    const char* speedNames[] = {"1.0x (Original)", "1.35x (Smooth)", "1.75x (Turbo)"};

    char line0[64], line1[64], line2[64], line3[64], line4[64], line5[64], line6[64];
    std::snprintf(line0, sizeof(line0), "Screen Mode : %s", scaleNames[static_cast<int>(gScaleMode)]);
    std::snprintf(line1, sizeof(line1), "Filter      : %s", gBilinear ? "Bilinear Smooth" : "Nearest Sharp");
    std::snprintf(line2, sizeof(line2), "Scanlines   : %s", scanNames[static_cast<int>(gScanlines)]);
    std::snprintf(line3, sizeof(line3), "Game Speed  : %s", speedNames[static_cast<int>(gSpeedMode)]);
    std::snprintf(line4, sizeof(line4), "Controls    : %s", gSwapJumpBoost ? "X=Boost / O=Jump" : "X=Jump / O=Boost");
    std::snprintf(line5, sizeof(line5), "Audio Vol   : %d%%", gMasterVolume.load());
    std::snprintf(line6, sizeof(line6), "FPS Counter : %s", gShowFps ? "Shown" : "Hidden");

    const char* items[9] = {
        line0, line1, line2, line3, line4, line5, line6,
        "Resume Game (Save Settings)",
        "Exit to LiveArea"
    };

    for (int i = 0; i < 9; ++i) {
        int y = 126 + i * 37;
        if (i == gMenuCursor) {
            vita2d_draw_rectangle(214, y - 23, 532, 31, RGBA8(42, 74, 140, 230));
            vita2d_pgf_draw_textf(gPgf, 230, y, RGBA8(255, 224, 96, 255), 0.88f, "> %s", items[i]);
        } else {
            vita2d_pgf_draw_text(gPgf, 248, y, RGBA8(225, 232, 248, 255), 0.86f, items[i]);
        }
    }

    vita2d_pgf_draw_text(gPgf, 226, 482, RGBA8(150, 175, 215, 255), 0.72f,
                         "D-Pad: Move   X / Left-Right: Change   SELECT / O: Save & Close");
}

void updateQuickMenu(uint32_t newlyPressed) {
    constexpr int kItems = 9;
    if (newlyPressed & SCE_CTRL_UP) gMenuCursor = (gMenuCursor + kItems - 1) % kItems;
    if (newlyPressed & SCE_CTRL_DOWN) gMenuCursor = (gMenuCursor + 1) % kItems;

    bool changeRight = (newlyPressed & (SCE_CTRL_CROSS | SCE_CTRL_RIGHT)) != 0;
    bool changeLeft = (newlyPressed & SCE_CTRL_LEFT) != 0;

    if (changeRight || changeLeft) {
        int dir = changeLeft ? -1 : 1;
        switch (gMenuCursor) {
            case 0:
                gScaleMode = static_cast<ScaleMode>((static_cast<int>(gScaleMode) + dir + 4) % 4);
                break;
            case 1:
                gBilinear = !gBilinear;
                applyTextureFilter();
                break;
            case 2:
                gScanlines = static_cast<ScanlineMode>((static_cast<int>(gScanlines) + dir + 3) % 3);
                break;
            case 3:
                gSpeedMode = static_cast<SpeedMode>((static_cast<int>(gSpeedMode) + dir + 3) % 3);
                break;
            case 4:
                gSwapJumpBoost = !gSwapJumpBoost;
                break;
            case 5:
                gMasterVolume.store(std::clamp(gMasterVolume.load() + dir * 10, 0, 100));
                break;
            case 6:
                gShowFps = !gShowFps;
                break;
            case 7:
                if (newlyPressed & SCE_CTRL_CROSS) {
                    saveSettings();
                    gMenuOpen = false;
                }
                break;
            case 8:
                if (newlyPressed & SCE_CTRL_CROSS) {
                    saveSettings();
                    gMenuOpen = false;
                    gRunning.store(false);
                }
                break;
        }
    }

    if (newlyPressed & (SCE_CTRL_CIRCLE | SCE_CTRL_SELECT)) {
        saveSettings();
        gMenuOpen = false;
    }
}

void emitEdge(std::vector<KeyEvent>& evs, bool prev, bool cur, int32_t keyCode) {
    if (cur != prev) {
        evs.push_back(KeyEvent{keyCode, cur});
    }
}

} // namespace

bool init() {
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);

    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);

    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/SOUN00129", 0777);
    loadSettings();

    vita2d_init();
    vita2d_set_clear_color(RGBA8(4, 8, 18, 255));
    vita2d_set_vblank_wait(1);

    gGameTex = vita2d_create_empty_texture_format(kGameW, kGameH, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR);
    applyTextureFilter();
    gBezelTex = vita2d_load_PNG_file("app0:/data/bezel.png");
    buildScanlineTexture();
    gPgf = vita2d_load_default_pgf();

    gFpsLastMs = currentTimeMillis();
    gAudioStop.store(false);
    gAudioThread = sceKernelCreateThread("sonic_audio", audioThreadEntry, 0x10000100, 0x10000, 0, 0, nullptr);
    if (gAudioThread >= 0) {
        sceKernelStartThread(gAudioThread, 0, nullptr);
    }

    return gGameTex != nullptr;
}

void shutdown() {
    saveSettings();
    gRunning.store(false);
    gAudioStop.store(true);
    if (gAudioThread >= 0) {
        sceKernelWaitThreadEnd(gAudioThread, nullptr, nullptr);
        sceKernelDeleteThread(gAudioThread);
        gAudioThread = -1;
    }

    if (gGameTex) { vita2d_free_texture(gGameTex); gGameTex = nullptr; }
    if (gBezelTex) { vita2d_free_texture(gBezelTex); gBezelTex = nullptr; }
    if (gScanlineTex) { vita2d_free_texture(gScanlineTex); gScanlineTex = nullptr; }
    if (gPgf) { vita2d_free_pgf(gPgf); gPgf = nullptr; }
    vita2d_fini();
    sceKernelExitProcess(0);
}

bool isRunning() {
    return gRunning.load();
}

void requestExit() {
    gRunning.store(false);
}

std::string getJarPath() {
    return "app0:/data/Sonic-Unleashed_J2ME_EN_v129.jar";
}

std::string getSaveDir() {
    return "ux0:data/SOUN00129";
}

int64_t currentTimeMillis() {
    return static_cast<int64_t>(sceKernelGetProcessTimeWide() / 1000ULL);
}

void sleepMillis(int64_t ms) {
    if (ms <= 0) return;
    if (ms > 100) ms = 100;
    if (gSpeedMode == SpeedMode::Smooth) {
        ms = std::max<int64_t>(1, (ms * 100) / 135);
    } else if (gSpeedMode == SpeedMode::Turbo) {
        ms = std::max<int64_t>(1, (ms * 100) / 175);
    }
    sceKernelDelayThread(static_cast<SceUInt>(ms * 1000));
}

void presentFrame(const uint32_t* argbPixels, int width, int height) {
    if (!gGameTex || !argbPixels) return;

    // Update FPS counter
    gFpsCounter++;
    int64_t nowMs = currentTimeMillis();
    if (nowMs - gFpsLastMs >= 500) {
        gMeasuredFps = (gFpsCounter * 1000.0f) / static_cast<float>(nowMs - gFpsLastMs);
        gFpsCounter = 0;
        gFpsLastMs = nowMs;
    }

    // Fast upload 0xAARRGGBB -> 0xAABBGGRR respecting Vita texture row stride
    uint32_t* dst = static_cast<uint32_t*>(vita2d_texture_get_datap(gGameTex));
    unsigned int stride = vita2d_texture_get_stride(gGameTex) / 4;
    int copyW = std::min(width, kGameW);
    int copyH = std::min(height, kGameH);
    for (int y = 0; y < copyH; ++y) {
        const uint32_t* sRow = argbPixels + y * width;
        uint32_t* dRow = dst + y * stride;
        for (int x = 0; x < copyW; ++x) {
            uint32_t p = sRow[x];
            dRow[x] = 0xFF000000u | ((p & 0x000000FFu) << 16) | (p & 0x0000FF00u) | ((p & 0x00FF0000u) >> 16);
        }
    }

    auto renderOnce = [&]() {
        vita2d_start_drawing();
        vita2d_clear_screen();

        if (gBezelTex && (gScaleMode == ScaleMode::AspectFit || gScaleMode == ScaleMode::Integer2x)) {
            vita2d_draw_texture(gBezelTex, 0.0f, 0.0f);
        }

        float drawX = 0.0f, drawY = 0.0f, drawW = kScreenW, drawH = kScreenH;
        if (gScaleMode == ScaleMode::Fullscreen) {
            float sx = static_cast<float>(kScreenW) / static_cast<float>(kGameW);
            float sy = static_cast<float>(kScreenH) / static_cast<float>(kGameH);
            vita2d_draw_texture_scale(gGameTex, 0.0f, 0.0f, sx, sy);
        } else if (gScaleMode == ScaleMode::AspectFit) {
            float scale = static_cast<float>(kScreenH) / static_cast<float>(kGameH);
            drawW = kGameW * scale;
            drawH = kScreenH;
            drawX = (kScreenW - drawW) * 0.5f;
            vita2d_draw_texture_scale(gGameTex, drawX, 0.0f, scale, scale);
        } else if (gScaleMode == ScaleMode::Integer2x) {
            float scale = 2.0f;
            drawW = kGameW * scale;
            drawH = kGameH * scale;
            drawX = (kScreenW - drawW) * 0.5f;
            drawY = (kScreenH - drawH) * 0.5f;
            vita2d_draw_texture_scale(gGameTex, drawX, drawY, scale, scale);
        } else {
            // WideCrop: gentle 1.4x horizontal stretch + vertical fill for balanced widescreen proportions
            float sy = static_cast<float>(kScreenH) / static_cast<float>(kGameH);
            float sx = sy * 1.45f;
            drawW = kGameW * sx;
            drawX = (kScreenW - drawW) * 0.5f;
            vita2d_draw_texture_scale(gGameTex, drawX, 0.0f, sx, sy);
        }

        if (gScanlines != ScanlineMode::Off && gScanlineTex) {
            unsigned int alpha = (gScanlines == ScanlineMode::Subtle) ? 48 : 96;
            vita2d_draw_texture_tint_scale(gScanlineTex, drawX, drawY,
                                           drawW / 4.0f, drawH / static_cast<float>(kScreenH),
                                           RGBA8(255, 255, 255, alpha));
        }

        drawSideLegend();
        drawFpsHud();
        drawQuickMenuOverlay();

        vita2d_end_drawing();
        vita2d_swap_buffers();
    };

    renderOnce();

    while (gMenuOpen && gRunning.load()) {
        SceCtrlData pad{};
        sceCtrlPeekBufferPositive(0, &pad, 1);
        uint32_t newly = pad.buttons & ~gPrevButtons;
        gPrevButtons = pad.buttons;
        updateQuickMenu(newly);
        renderOnce();
    }
}

std::vector<KeyEvent> pollInput() {
    std::vector<KeyEvent> events;

    SceCtrlData pad{};
    sceCtrlPeekBufferPositive(0, &pad, 1);
    uint32_t btn = pad.buttons;
    uint32_t newly = btn & ~gPrevButtons;
    gPrevButtons = btn;

    if (newly & SCE_CTRL_SELECT) {
        gMenuOpen = true;
        return events;
    }

    // Front touchscreen: bottom-left = Left Softkey, bottom-right = Right Softkey, top-right = Options Menu
    bool touchSoftLeft = false;
    bool touchSoftRight = false;
    bool touchMenu = false;
    SceTouchData touch{};
    if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1) > 0) {
        for (unsigned int i = 0; i < touch.reportNum; ++i) {
            int tx = touch.report[i].x / 2;
            int ty = touch.report[i].y / 2;
            if (ty < 80 && tx > 840) {
                touchMenu = true;
            } else if (ty >= 340) {
                if (tx < 360) touchSoftLeft = true;
                else if (tx > 600) touchSoftRight = true;
            }
        }
    }
    if (touchMenu && !gPrevTouchMenu) {
        gPrevTouchMenu = true;
        gMenuOpen = true;
        return events;
    }
    gPrevTouchMenu = touchMenu;

    // Left stick movement + Right stick diagonal Jump/Ball shortcuts
    int lx = static_cast<int>(pad.lx) - 128;
    int ly = static_cast<int>(pad.ly) - 128;
    int rx = static_cast<int>(pad.rx) - 128;
    int ry = static_cast<int>(pad.ry) - 128;
    constexpr int kDeadzone = 48;

    KeyState cur{};
    cur.up        = ((btn & SCE_CTRL_UP) != 0) || (ly < -kDeadzone);
    cur.down      = ((btn & SCE_CTRL_DOWN) != 0) || (ly > kDeadzone);
    cur.left      = ((btn & SCE_CTRL_LEFT) != 0) || (lx < -kDeadzone);
    cur.right     = ((btn & SCE_CTRL_RIGHT) != 0) || (lx > kDeadzone);
    cur.crouch    = (btn & SCE_CTRL_SQUARE) != 0;
    cur.softLeft  = ((btn & (SCE_CTRL_LTRIGGER | SCE_CTRL_TRIANGLE)) != 0) || touchSoftLeft;
    cur.softRight = ((btn & (SCE_CTRL_RTRIGGER | SCE_CTRL_START)) != 0) || touchSoftRight;

    // Right analog stick diagonal actions
    if (ry < -kDeadzone && rx < -kDeadzone) cur.jumpLeft = true;
    else if (ry < -kDeadzone && rx > kDeadzone) cur.jumpRight = true;
    else if (ry > kDeadzone && rx < -kDeadzone) cur.ballLeft = true;
    else if (ry > kDeadzone && rx > kDeadzone) cur.ballRight = true;

    if (!gSwapJumpBoost) {
        cur.jump = (btn & SCE_CTRL_CROSS) != 0;
        cur.fire = (btn & SCE_CTRL_CIRCLE) != 0;
    } else {
        cur.fire = (btn & SCE_CTRL_CROSS) != 0;
        cur.jump = (btn & SCE_CTRL_CIRCLE) != 0;
    }

    emitEdge(events, gPrevKeys.up, cur.up, kKeyUp);
    emitEdge(events, gPrevKeys.down, cur.down, kKeyDown);
    emitEdge(events, gPrevKeys.left, cur.left, kKeyLeft);
    emitEdge(events, gPrevKeys.right, cur.right, kKeyRight);
    emitEdge(events, gPrevKeys.fire, cur.fire, kKeyFire);
    emitEdge(events, gPrevKeys.jump, cur.jump, kKeyJump);
    emitEdge(events, gPrevKeys.crouch, cur.crouch, kKeyCrouch);
    emitEdge(events, gPrevKeys.jumpLeft, cur.jumpLeft, kKeyJumpLeft);
    emitEdge(events, gPrevKeys.jumpRight, cur.jumpRight, kKeyJumpRight);
    emitEdge(events, gPrevKeys.ballLeft, cur.ballLeft, kKeyBallLeft);
    emitEdge(events, gPrevKeys.ballRight, cur.ballRight, kKeyBallRight);
    emitEdge(events, gPrevKeys.softLeft, cur.softLeft, kKeySoftLeft);
    emitEdge(events, gPrevKeys.softRight, cur.softRight, kKeySoftRight);

    gPrevKeys = cur;
    return events;
}

void setAudioCallback(AudioRenderFn fn) {
    while (gAudioLock.test_and_set(std::memory_order_acquire)) {}
    gAudioCb = std::move(fn);
    gAudioLock.clear(std::memory_order_release);
}

void setMasterVolume(int percent) {
    gMasterVolume.store(std::clamp(percent, 0, 100));
}

void logInfo(const char* /*fmt*/, ...) {}
void logError(const char* /*fmt*/, ...) {}

} // namespace platform
