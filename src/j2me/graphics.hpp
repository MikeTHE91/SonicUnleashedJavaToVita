#pragma once

#include "../jvm/jvm.hpp"

#include <cstdint>
#include <vector>

namespace j2me {

struct ImagePayload : public jvm::NativePayload {
    int32_t width = 0;
    int32_t height = 0;
    bool hasAlpha = false;
    std::vector<uint32_t> pixels; // 0xAARRGGBB

    ImagePayload(int32_t w, int32_t h, bool alpha, uint32_t fill = 0xFFFFFFFFu)
        : width(w), height(h), hasAlpha(alpha), pixels(static_cast<size_t>(w * h), fill) {}
};

struct GraphicsPayload : public jvm::NativePayload {
    jvm::Handle targetImageHandle = 0;
    ImagePayload* target = nullptr;
    int32_t clipX = 0;
    int32_t clipY = 0;
    int32_t clipW = 0;
    int32_t clipH = 0;
    uint32_t color = 0xFF000000u; // 0xFFRRGGBB

    void markRefs(const std::function<void(jvm::Handle)>& marker) override {
        if (targetImageHandle != 0) marker(targetImageHandle);
    }

    void resetClip();
    void setClip(int32_t x, int32_t y, int32_t w, int32_t h);
    void setColor(int32_t rgb);
    int32_t getColor() const { return static_cast<int32_t>(color & 0x00FFFFFFu); }

    void putPixel(int32_t x, int32_t y, uint32_t argb);
    void blendPixel(int32_t x, int32_t y, uint32_t argb);

    void fillRect(int32_t x, int32_t y, int32_t w, int32_t h);
    void drawRect(int32_t x, int32_t y, int32_t w, int32_t h);
    void drawLine(int32_t x1, int32_t y1, int32_t x2, int32_t y2);
    void drawArc(int32_t x, int32_t y, int32_t w, int32_t h, int32_t startAngle, int32_t arcAngle);
    void fillArc(int32_t x, int32_t y, int32_t w, int32_t h, int32_t startAngle, int32_t arcAngle);
    void fillTriangle(int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t x3, int32_t y3);
    void drawImage(const ImagePayload* src, int32_t x, int32_t y, int32_t anchor);
    void drawRegion(const ImagePayload* src, int32_t xSrc, int32_t ySrc, int32_t w, int32_t h,
                    int32_t transform, int32_t xDest, int32_t yDest, int32_t anchor);
    void drawString(const std::u16string& str, int32_t x, int32_t y, int32_t anchor);
};

} // namespace j2me
