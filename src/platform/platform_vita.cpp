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

// J2ME Motorola 176x220 keycodes matched to d.class
constexpr int32_t kKeyUp        = -1;
constexpr int32_t kKeyDown      = -6;
constexpr int32_t kKeyLeft      = -2;
constexpr int32_t kKeyRight     = -5;
constexpr int32_t kKeyFire      = 53;   // '5' (OK / Boost / Attack)
constexpr int32_t kKeyJump      = 50;   // '2' (Jump)
constexpr int32_t kKeyCrouch    = 56;   // '8' (Crouch / Ball)
constexpr int32_t kKeySoftLeft  = -21;  // Left Softkey (Yes / Select)
constexpr int32_t kKeySoftRight = -22;  // Right Softkey (No / Back / Pause)

enum class ScaleMode : int {
    AspectFit = 0, // 435x544 centered with bezel
    Integer2x = 1, // 352x440 sharp 2x with bezel
    Fullscreen = 2 // 960x544 stretched
};

std::atomic<bool> gRunning{true};
std::atomic<int> gMasterVolume{85};

vita2d_texture* gGameTex = nullptr;
vita2d_texture* gBezelTex = nullptr;
vita2d_pgf* gPgf = nullptr;

ScaleMode gScaleMode = ScaleMode::AspectFit;
bool gBilinear = false;
bool gSwapJumpBoost = false; // false: X=OK/Boost, O=Jump; true: X=Jump, O=OK/Boost
bool gMenuOpen = false;
int gMenuCursor = 0;

// Track pressed state for each logical J2ME key
struct KeyState {
    bool up = false;
    bool down = false;
    bool left = false;
    bool right = false;
    bool fire = false;
    bool jump = false;
    bool crouch = false;
    bool softLeft = false;
    bool softRight = false;
};

KeyState gPrevKeys{};
uint32_t gPrevButtons = 0;

// Audio thread state
std::atomic_flag gAudioLock = ATOMIC_FLAG_INIT;
AudioRenderFn gAudioCb;
SceUID gAudioThread = -1;
std::atomic<bool> gAudioStop{false};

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

void drawSideLegend() {
    if (!gPgf || gScaleMode == ScaleMode::Fullscreen) return;

    const unsigned int gold = RGBA8(255, 210, 60, 255);
    const unsigned int cyan = RGBA8(110, 220, 255, 255);
    const unsigned int white = RGBA8(240, 244, 255, 255);
    const unsigned int muted = RGBA8(165, 180, 210, 255);

    // Left panel: Title & Movement
    vita2d_pgf_draw_text(gPgf, 30, 56, gold, 1.05f, "SONIC UNLEASHED");
    vita2d_pgf_draw_text(gPgf, 30, 82, cyan, 0.78f, "PS Vita Edition");

    vita2d_pgf_draw_text(gPgf, 30, 145, gold, 0.85f, "MOVEMENT");
    vita2d_pgf_draw_text(gPgf, 30, 175, white, 0.80f, "D-Pad / Stick : Move");
    vita2d_pgf_draw_text(gPgf, 30, 203, white, 0.80f, "Up / Down : Jump / Ball");

    vita2d_pgf_draw_text(gPgf, 30, 265, gold, 0.85f, "ACTION");
    if (!gSwapJumpBoost) {
        vita2d_pgf_draw_text(gPgf, 30, 295, white, 0.80f, "Cross : OK / Boost / Atk");
        vita2d_pgf_draw_text(gPgf, 30, 323, white, 0.80f, "Circle : Jump");
    } else {
        vita2d_pgf_draw_text(gPgf, 30, 295, white, 0.80f, "Cross : Jump");
        vita2d_pgf_draw_text(gPgf, 30, 323, white, 0.80f, "Circle : OK / Boost / Atk");
    }
    vita2d_pgf_draw_text(gPgf, 30, 351, white, 0.80f, "Square : Spin / Crouch");

    vita2d_pgf_draw_text(gPgf, 30, 495, muted, 0.72f, "Touch L/R : Softkeys");

    // Right panel: System & Softkeys
    vita2d_pgf_draw_text(gPgf, 732, 56, gold, 0.85f, "SOFTKEYS & MENU");
    vita2d_pgf_draw_text(gPgf, 732, 88, white, 0.80f, "L / Tri : Left Key (OK)");
    vita2d_pgf_draw_text(gPgf, 732, 116, white, 0.80f, "R / Start : Pause / Back");
    vita2d_pgf_draw_text(gPgf, 732, 144, cyan, 0.80f, "SELECT : Vita Options");

    vita2d_pgf_draw_text(gPgf, 732, 225, gold, 0.85f, "DISPLAY");
    const char* scaleStr = (gScaleMode == ScaleMode::AspectFit) ? "Aspect Fit" : "2x Pixel Sharp";
    vita2d_pgf_draw_textf(gPgf, 732, 255, white, 0.78f, "Scale : %s", scaleStr);
    vita2d_pgf_draw_textf(gPgf, 732, 283, white, 0.78f, "Filter : %s", gBilinear ? "Smooth" : "Nearest");
    vita2d_pgf_draw_textf(gPgf, 732, 311, white, 0.78f, "Volume : %d%%", gMasterVolume.load());

    vita2d_pgf_draw_text(gPgf, 732, 465, muted, 0.72f, "Saves : ux0:data/SOUN00129");
    vita2d_pgf_draw_text(gPgf, 732, 495, muted, 0.72f, "J2ME v1.2.9 Native Port");
}

void drawQuickMenuOverlay() {
    if (!gMenuOpen) return;

    vita2d_draw_rectangle(0, 0, kScreenW, kScreenH, RGBA8(4, 8, 18, 190));
    vita2d_draw_rectangle(230, 86, 500, 372, RGBA8(14, 22, 44, 245));
    vita2d_draw_rectangle(230, 86, 500, 4, RGBA8(255, 204, 51, 255));
    vita2d_draw_rectangle(230, 454, 500, 4, RGBA8(255, 204, 51, 255));

    if (!gPgf) return;

    vita2d_pgf_draw_text(gPgf, 345, 130, RGBA8(255, 212, 68, 255), 1.15f, "PS VITA OPTIONS");

    const char* scaleNames[] = {"Aspect Fit (435x544)", "2x Pixel Sharp (352x440)", "Full Widescreen (960x544)"};
    char line0[64], line1[64], line2[64], line3[64];
    std::snprintf(line0, sizeof(line0), "Scale Mode : %s", scaleNames[static_cast<int>(gScaleMode)]);
    std::snprintf(line1, sizeof(line1), "Filter     : %s", gBilinear ? "Bilinear Smooth" : "Nearest Crisp");
    std::snprintf(line2, sizeof(line2), "Controls   : %s", gSwapJumpBoost ? "X=Jump / O=Boost" : "X=Boost / O=Jump");
    std::snprintf(line3, sizeof(line3), "Volume     : %d%%", gMasterVolume.load());

    const char* items[6] = {
        line0,
        line1,
        line2,
        line3,
        "Resume Game",
        "Exit to LiveArea"
    };

    for (int i = 0; i < 6; ++i) {
        int y = 182 + i * 40;
        if (i == gMenuCursor) {
            vita2d_draw_rectangle(254, y - 24, 452, 32, RGBA8(42, 74, 140, 220));
            vita2d_pgf_draw_textf(gPgf, 272, y, RGBA8(255, 224, 96, 255), 0.92f, "> %s", items[i]);
        } else {
            vita2d_pgf_draw_text(gPgf, 290, y, RGBA8(225, 232, 248, 255), 0.90f, items[i]);
        }
    }

    vita2d_pgf_draw_text(gPgf, 272, 434, RGBA8(150, 175, 215, 255), 0.75f,
                         "D-Pad: Select   X / Left-Right: Change   SELECT/O: Close");
}

void updateQuickMenu(uint32_t newlyPressed) {
    if (newlyPressed & SCE_CTRL_UP) gMenuCursor = (gMenuCursor + 5) % 6;
    if (newlyPressed & SCE_CTRL_DOWN) gMenuCursor = (gMenuCursor + 1) % 6;

    bool changeRight = (newlyPressed & (SCE_CTRL_CROSS | SCE_CTRL_RIGHT)) != 0;
    bool changeLeft = (newlyPressed & SCE_CTRL_LEFT) != 0;

    if (changeRight || changeLeft) {
        int dir = changeLeft ? -1 : 1;
        switch (gMenuCursor) {
            case 0: {
                int m = (static_cast<int>(gScaleMode) + dir + 3) % 3;
                gScaleMode = static_cast<ScaleMode>(m);
                break;
            }
            case 1:
                gBilinear = !gBilinear;
                applyTextureFilter();
                break;
            case 2:
                gSwapJumpBoost = !gSwapJumpBoost;
                break;
            case 3: {
                int v = std::clamp(gMasterVolume.load() + dir * 10, 0, 100);
                gMasterVolume.store(v);
                break;
            }
            case 4:
                if (newlyPressed & SCE_CTRL_CROSS) gMenuOpen = false;
                break;
            case 5:
                if (newlyPressed & SCE_CTRL_CROSS) {
                    gMenuOpen = false;
                    gRunning.store(false);
                }
                break;
        }
    }

    if (newlyPressed & (SCE_CTRL_CIRCLE | SCE_CTRL_SELECT)) {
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

    // Ensure save directory exists
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/SOUN00129", 0777);

    vita2d_init();
    vita2d_set_clear_color(RGBA8(4, 8, 18, 255));
    vita2d_set_vblank_wait(1);

    gGameTex = vita2d_create_empty_texture_format(kGameW, kGameH, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR);
    applyTextureFilter();
    gBezelTex = vita2d_load_PNG_file("app0:/data/bezel.png");
    gPgf = vita2d_load_default_pgf();

    gAudioStop.store(false);
    gAudioThread = sceKernelCreateThread("sonic_audio", audioThreadEntry, 0x10000100, 0x10000, 0, 0, nullptr);
    if (gAudioThread >= 0) {
        sceKernelStartThread(gAudioThread, 0, nullptr);
    }

    return gGameTex != nullptr;
}

void shutdown() {
    gRunning.store(false);
    gAudioStop.store(true);
    if (gAudioThread >= 0) {
        sceKernelWaitThreadEnd(gAudioThread, nullptr, nullptr);
        sceKernelDeleteThread(gAudioThread);
        gAudioThread = -1;
    }

    if (gGameTex) { vita2d_free_texture(gGameTex); gGameTex = nullptr; }
    if (gBezelTex) { vita2d_free_texture(gBezelTex); gBezelTex = nullptr; }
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
    sceKernelDelayThread(static_cast<SceUInt>(ms * 1000));
}

void presentFrame(const uint32_t* argbPixels, int width, int height) {
    if (!gGameTex || !argbPixels) return;

    // Upload 0xAARRGGBB -> 0xAABBGGRR respecting Vita texture stride
    uint32_t* dst = static_cast<uint32_t*>(vita2d_texture_get_datap(gGameTex));
    unsigned int stride = vita2d_texture_get_stride(gGameTex) / 4;
    int copyW = std::min(width, kGameW);
    int copyH = std::min(height, kGameH);
    for (int y = 0; y < copyH; ++y) {
        const uint32_t* sRow = argbPixels + y * width;
        uint32_t* dRow = dst + y * stride;
        for (int x = 0; x < copyW; ++x) {
            uint32_t p = sRow[x];
            uint32_t r = (p >> 16) & 0xFFu;
            uint32_t g = (p >> 8) & 0xFFu;
            uint32_t b = p & 0xFFu;
            dRow[x] = 0xFF000000u | (b << 16) | (g << 8) | r;
        }
    }

    auto renderOnce = [&]() {
        vita2d_start_drawing();
        vita2d_clear_screen();

        if (gBezelTex && gScaleMode != ScaleMode::Fullscreen) {
            vita2d_draw_texture(gBezelTex, 0.0f, 0.0f);
        }

        if (gScaleMode == ScaleMode::AspectFit) {
            float scale = static_cast<float>(kScreenH) / static_cast<float>(kGameH);
            float drawW = kGameW * scale;
            float drawX = (kScreenW - drawW) * 0.5f;
            vita2d_draw_texture_scale(gGameTex, drawX, 0.0f, scale, scale);
        } else if (gScaleMode == ScaleMode::Integer2x) {
            float scale = 2.0f;
            float drawW = kGameW * scale;
            float drawH = kGameH * scale;
            float drawX = (kScreenW - drawW) * 0.5f;
            float drawY = (kScreenH - drawH) * 0.5f;
            vita2d_draw_texture_scale(gGameTex, drawX, drawY, scale, scale);
        } else {
            float sx = static_cast<float>(kScreenW) / static_cast<float>(kGameW);
            float sy = static_cast<float>(kScreenH) / static_cast<float>(kGameH);
            vita2d_draw_texture_scale(gGameTex, 0.0f, 0.0f, sx, sy);
        }

        drawSideLegend();
        drawQuickMenuOverlay();

        vita2d_end_drawing();
        vita2d_swap_buffers();
    };

    renderOnce();

    // While the Vita Quick Menu is open, pause game updates and handle menu input cleanly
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

    // Front touchscreen softkey taps (left bezel = Left Softkey, right bezel = Right Softkey)
    bool touchSoftLeft = false;
    bool touchSoftRight = false;
    SceTouchData touch{};
    if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1) > 0) {
        for (unsigned int i = 0; i < touch.reportNum; ++i) {
            int tx = touch.report[i].x / 2; // 1920 -> 960
            int ty = touch.report[i].y / 2; // 1088 -> 544
            if (ty >= 340) {
                if (tx < 360) touchSoftLeft = true;
                else if (tx > 600) touchSoftRight = true;
            }
        }
    }

    // Analog stick deadzone
    int lx = static_cast<int>(pad.lx) - 128;
    int ly = static_cast<int>(pad.ly) - 128;
    constexpr int kDeadzone = 48;

    KeyState cur{};
    cur.up        = ((btn & SCE_CTRL_UP) != 0) || (ly < -kDeadzone);
    cur.down      = ((btn & SCE_CTRL_DOWN) != 0) || (ly > kDeadzone);
    cur.left      = ((btn & SCE_CTRL_LEFT) != 0) || (lx < -kDeadzone);
    cur.right     = ((btn & SCE_CTRL_RIGHT) != 0) || (lx > kDeadzone);
    cur.crouch    = (btn & SCE_CTRL_SQUARE) != 0;
    cur.softLeft  = ((btn & (SCE_CTRL_LTRIGGER | SCE_CTRL_TRIANGLE)) != 0) || touchSoftLeft;
    cur.softRight = ((btn & (SCE_CTRL_RTRIGGER | SCE_CTRL_START)) != 0) || touchSoftRight;

    if (!gSwapJumpBoost) {
        cur.fire = (btn & SCE_CTRL_CROSS) != 0;
        cur.jump = (btn & SCE_CTRL_CIRCLE) != 0;
    } else {
        cur.jump = (btn & SCE_CTRL_CROSS) != 0;
        cur.fire = (btn & SCE_CTRL_CIRCLE) != 0;
    }

    emitEdge(events, gPrevKeys.up, cur.up, kKeyUp);
    emitEdge(events, gPrevKeys.down, cur.down, kKeyDown);
    emitEdge(events, gPrevKeys.left, cur.left, kKeyLeft);
    emitEdge(events, gPrevKeys.right, cur.right, kKeyRight);
    emitEdge(events, gPrevKeys.fire, cur.fire, kKeyFire);
    emitEdge(events, gPrevKeys.jump, cur.jump, kKeyJump);
    emitEdge(events, gPrevKeys.crouch, cur.crouch, kKeyCrouch);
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
