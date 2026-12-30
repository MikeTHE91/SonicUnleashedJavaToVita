#include "graphics.hpp"

#include <algorithm>
#include <cmath>

namespace j2me {

namespace {

constexpr int32_t kAnchorHCenter = 1;
constexpr int32_t kAnchorVCenter = 2;
constexpr int32_t kAnchorRight   = 8;
constexpr int32_t kAnchorBottom  = 32;
constexpr int32_t kAnchorBaseline = 64;

inline void applyAnchor(int32_t& x, int32_t& y, int32_t w, int32_t h, int32_t anchor, bool isText = false) {
    if (anchor & kAnchorHCenter) x -= w / 2;
    else if (anchor & kAnchorRight) x -= w;

    if (anchor & kAnchorVCenter) y -= h / 2;
    else if (anchor & kAnchorBottom) y -= h;
    else if (isText && (anchor & kAnchorBaseline)) y -= (h - 2);
}

inline uint32_t alphaBlend(uint32_t dst, uint32_t src) {
    uint32_t sa = src >> 24;
    if (sa == 0) return dst;
    if (sa == 255) return src | 0xFF000000u;

    uint32_t invA = 255 - sa;
    uint32_t sr = (src >> 16) & 0xFFu;
    uint32_t sg = (src >> 8) & 0xFFu;
    uint32_t sb = src & 0xFFu;

    uint32_t dr = (dst >> 16) & 0xFFu;
    uint32_t dg = (dst >> 8) & 0xFFu;
    uint32_t db = dst & 0xFFu;

    uint32_t rr = (sr * sa + dr * invA) / 255;
    uint32_t rg = (sg * sa + dg * invA) / 255;
    uint32_t rb = (sb * sa + db * invA) / 255;
    return 0xFF000000u | (rr << 16) | (rg << 8) | rb;
}

// Compact 5x7 ASCII bitmap font (32..126) for Graphics.drawString
const uint8_t kFont5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x00,0x00,0x5F,0x00,0x00}, // '!'
    {0x00,0x07,0x00,0x07,0x00}, // '"'
    {0x14,0x7F,0x14,0x7F,0x14}, // '#'
    {0x24,0x2A,0x7F,0x2A,0x12}, // '$'
    {0x23,0x13,0x08,0x64,0x62}, // '%'
    {0x36,0x49,0x55,0x22,0x50}, // '&'
    {0x00,0x05,0x03,0x00,0x00}, // '\''
    {0x00,0x1C,0x22,0x41,0x00}, // '('
    {0x00,0x41,0x22,0x1C,0x00}, // ')'
    {0x14,0x08,0x3E,0x08,0x14}, // '*'
    {0x08,0x08,0x3E,0x08,0x08}, // '+'
    {0x00,0x50,0x30,0x00,0x00}, // ','
    {0x08,0x08,0x08,0x08,0x08}, // '-'
    {0x00,0x60,0x60,0x00,0x00}, // '.'
    {0x20,0x10,0x08,0x04,0x02}, // '/'
    {0x3E,0x51,0x49,0x45,0x3E}, // '0'
    {0x00,0x42,0x7F,0x40,0x00}, // '1'
    {0x42,0x61,0x51,0x49,0x46}, // '2'
    {0x21,0x41,0x45,0x4B,0x31}, // '3'
    {0x18,0x14,0x12,0x7F,0x10}, // '4'
    {0x27,0x45,0x45,0x45,0x39}, // '5'
    {0x3C,0x4A,0x49,0x49,0x30}, // '6'
    {0x01,0x71,0x09,0x05,0x03}, // '7'
    {0x36,0x49,0x49,0x49,0x36}, // '8'
    {0x06,0x49,0x49,0x29,0x1E}, // '9'
    {0x00,0x36,0x36,0x00,0x00}, // ':'
    {0x00,0x56,0x36,0x00,0x00}, // ';'
    {0x08,0x14,0x22,0x41,0x00}, // '<'
    {0x14,0x14,0x14,0x14,0x14}, // '='
    {0x00,0x41,0x22,0x14,0x08}, // '>'
    {0x02,0x01,0x51,0x09,0x06}, // '?'
    {0x32,0x49,0x79,0x41,0x3E}, // '@'
    {0x7E,0x11,0x11,0x11,0x7E}, // 'A'
    {0x7F,0x49,0x49,0x49,0x36}, // 'B'
    {0x3E,0x41,0x41,0x41,0x22}, // 'C'
    {0x7F,0x41,0x41,0x22,0x1C}, // 'D'
    {0x7F,0x49,0x49,0x49,0x41}, // 'E'
    {0x7F,0x09,0x09,0x09,0x01}, // 'F'
    {0x3E,0x41,0x49,0x49,0x7A}, // 'G'
    {0x7F,0x08,0x08,0x08,0x7F}, // 'H'
    {0x00,0x41,0x7F,0x41,0x00}, // 'I'
    {0x20,0x40,0x41,0x3F,0x01}, // 'J'
    {0x7F,0x08,0x14,0x22,0x41}, // 'K'
    {0x7F,0x40,0x40,0x40,0x40}, // 'L'
    {0x7F,0x02,0x0C,0x02,0x7F}, // 'M'
    {0x7F,0x04,0x08,0x10,0x7F}, // 'N'
    {0x3E,0x41,0x41,0x41,0x3E}, // 'O'
    {0x7F,0x09,0x09,0x09,0x06}, // 'P'
    {0x3E,0x41,0x51,0x21,0x5E}, // 'Q'
    {0x7F,0x09,0x19,0x29,0x46}, // 'R'
    {0x46,0x49,0x49,0x49,0x31}, // 'S'
    {0x01,0x01,0x7F,0x01,0x01}, // 'T'
    {0x3F,0x40,0x40,0x40,0x3F}, // 'U'
    {0x1F,0x20,0x40,0x20,0x1F}, // 'V'
    {0x3F,0x40,0x38,0x40,0x3F}, // 'W'
    {0x63,0x14,0x08,0x14,0x63}, // 'X'
    {0x07,0x08,0x70,0x08,0x07}, // 'Y'
    {0x61,0x51,0x49,0x45,0x43}, // 'Z'
    {0x00,0x7F,0x41,0x41,0x00}, // '['
    {0x02,0x04,0x08,0x10,0x20}, // '\\'
    {0x00,0x41,0x41,0x7F,0x00}, // ']'
    {0x04,0x02,0x01,0x02,0x04}, // '^'
    {0x40,0x40,0x40,0x40,0x40}, // '_'
    {0x00,0x01,0x02,0x04,0x00}, // '`'
    {0x20,0x54,0x54,0x54,0x78}, // 'a'
    {0x7F,0x48,0x44,0x44,0x38}, // 'b'
    {0x38,0x44,0x44,0x44,0x20}, // 'c'
    {0x38,0x44,0x44,0x48,0x7F}, // 'd'
    {0x38,0x54,0x54,0x54,0x18}, // 'e'
    {0x08,0x7E,0x09,0x01,0x02}, // 'f'
    {0x0C,0x52,0x52,0x52,0x3E}, // 'g'
    {0x7F,0x08,0x04,0x04,0x78}, // 'h'
    {0x00,0x44,0x7D,0x40,0x00}, // 'i'
    {0x20,0x40,0x44,0x3D,0x00}, // 'j'
    {0x7F,0x10,0x28,0x44,0x00}, // 'k'
    {0x00,0x41,0x7F,0x40,0x00}, // 'l'
    {0x7C,0x04,0x18,0x04,0x78}, // 'm'
    {0x7C,0x08,0x04,0x04,0x78}, // 'n'
    {0x38,0x44,0x44,0x44,0x38}, // 'o'
    {0x7C,0x14,0x14,0x14,0x08}, // 'p'
    {0x08,0x14,0x14,0x18,0x7C}, // 'q'
    {0x7C,0x08,0x04,0x04,0x08}, // 'r'
    {0x48,0x54,0x54,0x54,0x20}, // 's'
    {0x04,0x3F,0x44,0x40,0x20}, // 't'
    {0x3C,0x40,0x40,0x20,0x7C}, // 'u'
    {0x1C,0x20,0x40,0x20,0x1C}, // 'v'
    {0x3C,0x40,0x30,0x40,0x3C}, // 'w'
    {0x44,0x28,0x10,0x28,0x44}, // 'x'
    {0x0C,0x50,0x50,0x50,0x3C}, // 'y'
    {0x44,0x64,0x54,0x4C,0x44}, // 'z'
    {0x00,0x08,0x36,0x41,0x00}, // '{'
    {0x00,0x00,0x7F,0x00,0x00}, // '|'
    {0x00,0x41,0x36,0x08,0x00}, // '}'
    {0x10,0x08,0x08,0x10,0x08}  // '~'
};

bool angleInArc(double deg, int32_t startAngle, int32_t arcAngle) {
    if (arcAngle >= 360 || arcAngle <= -360) return true;
    if (arcAngle == 0) return false;
    auto norm = [](double a) {
        a = std::fmod(a, 360.0);
        return (a < 0.0) ? (a + 360.0) : a;
    };
    double s = norm(startAngle);
    double d = norm(deg);
    if (arcAngle > 0) {
        double diff = norm(d - s);
        return diff <= static_cast<double>(arcAngle);
    } else {
        double diff = norm(s - d);
        return diff <= static_cast<double>(-arcAngle);
    }
}

} // namespace

void GraphicsPayload::resetClip() {
    if (!target) return;
    clipX = 0;
    clipY = 0;
    clipW = target->width;
    clipH = target->height;
}

void GraphicsPayload::setClip(int32_t x, int32_t y, int32_t w, int32_t h) {
    if (!target) return;
    int32_t x1 = std::max<int32_t>(0, x);
    int32_t y1 = std::max<int32_t>(0, y);
    int32_t x2 = std::min<int32_t>(target->width, x + w);
    int32_t y2 = std::min<int32_t>(target->height, y + h);
    if (x2 <= x1 || y2 <= y1) {
        clipX = 0; clipY = 0; clipW = 0; clipH = 0;
    } else {
        clipX = x1; clipY = y1; clipW = x2 - x1; clipH = y2 - y1;
    }
}

void GraphicsPayload::setColor(int32_t rgb) {
    color = 0xFF000000u | (static_cast<uint32_t>(rgb) & 0x00FFFFFFu);
}

void GraphicsPayload::putPixel(int32_t x, int32_t y, uint32_t argb) {
    if (!target) return;
    if (x < clipX || y < clipY || x >= clipX + clipW || y >= clipY + clipH) return;
    target->pixels[static_cast<size_t>(y * target->width + x)] = argb;
}

void GraphicsPayload::blendPixel(int32_t x, int32_t y, uint32_t argb) {
    if (!target) return;
    if (x < clipX || y < clipY || x >= clipX + clipW || y >= clipY + clipH) return;
    uint32_t& dst = target->pixels[static_cast<size_t>(y * target->width + x)];
    dst = alphaBlend(dst, argb);
}

void GraphicsPayload::fillRect(int32_t x, int32_t y, int32_t w, int32_t h) {
    if (!target || w <= 0 || h <= 0) return;
    int32_t x1 = std::max(x, clipX);
    int32_t y1 = std::max(y, clipY);
    int32_t x2 = std::min(x + w, clipX + clipW);
    int32_t y2 = std::min(y + h, clipY + clipH);
    if (x2 <= x1 || y2 <= y1) return;

    for (int32_t py = y1; py < y2; ++py) {
        uint32_t* row = &target->pixels[static_cast<size_t>(py * target->width)];
        for (int32_t px = x1; px < x2; ++px) {
            row[px] = color;
        }
    }
}

void GraphicsPayload::drawRect(int32_t x, int32_t y, int32_t w, int32_t h) {
    if (!target || w < 0 || h < 0) return;
    fillRect(x, y, w + 1, 1);
    fillRect(x, y + h, w + 1, 1);
    fillRect(x, y, 1, h + 1);
    fillRect(x + w, y, 1, h + 1);
}

void GraphicsPayload::drawLine(int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
    if (!target) return;
    int32_t dx = std::abs(x2 - x1);
    int32_t sx = (x1 < x2) ? 1 : -1;
    int32_t dy = -std::abs(y2 - y1);
    int32_t sy = (y1 < y2) ? 1 : -1;
    int32_t err = dx + dy;
    while (true) {
        putPixel(x1, y1, color);
        if (x1 == x2 && y1 == y2) break;
        int32_t e2 = 2 * err;
        if (e2 >= dy) { err += dy; x1 += sx; }
        if (e2 <= dx) { err += dx; y1 += sy; }
    }
}

void GraphicsPayload::drawArc(int32_t x, int32_t y, int32_t w, int32_t h, int32_t startAngle, int32_t arcAngle) {
    if (!target || w <= 0 || h <= 0 || arcAngle == 0) return;
    double rx = w * 0.5;
    double ry = h * 0.5;
    double cx = x + rx;
    double cy = y + ry;
    int steps = std::max(16, static_cast<int>(std::abs(arcAngle) * 2));
    double startRad = startAngle * 3.141592653589793 / 180.0;
    double sweepRad = arcAngle * 3.141592653589793 / 180.0;
    for (int i = 0; i <= steps; ++i) {
        double a = startRad + sweepRad * (static_cast<double>(i) / steps);
        int32_t px = static_cast<int32_t>(std::round(cx + std::cos(a) * rx));
        int32_t py = static_cast<int32_t>(std::round(cy - std::sin(a) * ry));
        putPixel(px, py, color);
    }
}

void GraphicsPayload::fillArc(int32_t x, int32_t y, int32_t w, int32_t h, int32_t startAngle, int32_t arcAngle) {
    if (!target || w <= 0 || h <= 0 || arcAngle == 0) return;
    double rx = w * 0.5;
    double ry = h * 0.5;
    double cx = x + rx;
    double cy = y + ry;
    int32_t y1 = std::max(y, clipY);
    int32_t y2 = std::min(y + h, clipY + clipH);
    int32_t x1 = std::max(x, clipX);
    int32_t x2 = std::min(x + w, clipX + clipW);
    for (int32_t py = y1; py < y2; ++py) {
        double dy = (py + 0.5 - cy) / ry;
        if (dy * dy > 1.0) continue;
        for (int32_t px = x1; px < x2; ++px) {
            double dx = (px + 0.5 - cx) / rx;
            if (dx * dx + dy * dy <= 1.0) {
                if (std::abs(arcAngle) >= 360) {
                    target->pixels[static_cast<size_t>(py * target->width + px)] = color;
                } else {
                    double deg = std::atan2(-dy, dx) * 180.0 / 3.141592653589793;
                    if (angleInArc(deg, startAngle, arcAngle)) {
                        target->pixels[static_cast<size_t>(py * target->width + px)] = color;
                    }
                }
            }
        }
    }
}

void GraphicsPayload::fillTriangle(int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t x3, int32_t y3) {
    if (!target) return;
    int32_t minX = std::max(clipX, std::min({x1, x2, x3}));
    int32_t maxX = std::min(clipX + clipW - 1, std::max({x1, x2, x3}));
    int32_t minY = std::max(clipY, std::min({y1, y2, y3}));
    int32_t maxY = std::min(clipY + clipH - 1, std::max({y1, y2, y3}));
    if (minX > maxX || minY > maxY) return;

    auto edge = [](int32_t ax, int32_t ay, int32_t bx, int32_t by, int32_t px, int32_t py) -> int64_t {
        return static_cast<int64_t>(px - ax) * (by - ay) - static_cast<int64_t>(py - ay) * (bx - ax);
    };
    int64_t area = edge(x1, y1, x2, y2, x3, y3);
    if (area == 0) return;

    for (int32_t py = minY; py <= maxY; ++py) {
        uint32_t* row = &target->pixels[static_cast<size_t>(py * target->width)];
        for (int32_t px = minX; px <= maxX; ++px) {
            int64_t w0 = edge(x2, y2, x3, y3, px, py);
            int64_t w1 = edge(x3, y3, x1, y1, px, py);
            int64_t w2 = edge(x1, y1, x2, y2, px, py);
            if (area > 0) {
                if (w0 >= 0 && w1 >= 0 && w2 >= 0) row[px] = color;
            } else {
                if (w0 <= 0 && w1 <= 0 && w2 <= 0) row[px] = color;
            }
        }
    }
}

void GraphicsPayload::drawImage(const ImagePayload* src, int32_t x, int32_t y, int32_t anchor) {
    if (!target || !src || src->width <= 0 || src->height <= 0) return;
    drawRegion(src, 0, 0, src->width, src->height, 0, x, y, anchor);
}

void GraphicsPayload::drawRegion(const ImagePayload* src, int32_t xSrc, int32_t ySrc, int32_t w, int32_t h,
                                 int32_t transform, int32_t xDest, int32_t yDest, int32_t anchor) {
    if (!target || !src || w <= 0 || h <= 0) return;

    bool swapped = (transform == 4 || transform == 5 || transform == 6 || transform == 7);
    int32_t dstW = swapped ? h : w;
    int32_t dstH = swapped ? w : h;

    applyAnchor(xDest, yDest, dstW, dstH, anchor, false);

    // Clip destination rectangle
    int32_t startDx = std::max<int32_t>(0, clipX - xDest);
    int32_t startDy = std::max<int32_t>(0, clipY - yDest);
    int32_t endDx = std::min<int32_t>(dstW, clipX + clipW - xDest);
    int32_t endDy = std::min<int32_t>(dstH, clipY + clipH - yDest);
    if (startDx >= endDx || startDy >= endDy) return;

    const uint32_t* srcPix = src->pixels.data();
    uint32_t* dstPix = target->pixels.data();
    const int32_t sw = src->width;
    const int32_t sh = src->height;
    const int32_t tw = target->width;
    const bool useAlpha = src->hasAlpha;

    // Fast path for TRANS_NONE (0)
    if (transform == 0) {
        for (int32_t dy = startDy; dy < endDy; ++dy) {
            int32_t sy = ySrc + dy;
            if (sy < 0 || sy >= sh) continue;
            const uint32_t* sRow = srcPix + sy * sw;
            uint32_t* dRow = dstPix + (yDest + dy) * tw + xDest;
            for (int32_t dx = startDx; dx < endDx; ++dx) {
                int32_t sx = xSrc + dx;
                if (sx < 0 || sx >= sw) continue;
                uint32_t p = sRow[sx];
                if (!useAlpha) {
                    dRow[dx] = p | 0xFF000000u;
                } else {
                    uint32_t a = p >> 24;
                    if (a == 255) dRow[dx] = p;
                    else if (a > 0) dRow[dx] = alphaBlend(dRow[dx], p);
                }
            }
        }
        return;
    }

    for (int32_t dy = startDy; dy < endDy; ++dy) {
        uint32_t* dRow = dstPix + (yDest + dy) * tw + xDest;
        for (int32_t dx = startDx; dx < endDx; ++dx) {
            int32_t lx = 0, ly = 0;
            switch (transform) {
                case 1: lx = dx; ly = h - 1 - dy; break;             // TRANS_MIRROR_ROT180 (flip V)
                case 2: lx = w - 1 - dx; ly = dy; break;             // TRANS_MIRROR (flip H)
                case 3: lx = w - 1 - dx; ly = h - 1 - dy; break;     // TRANS_ROT180
                case 4: lx = dy; ly = dx; break;                     // TRANS_MIRROR_ROT270
                case 5: lx = dy; ly = h - 1 - dx; break;             // TRANS_ROT90
                case 6: lx = w - 1 - dy; ly = dx; break;             // TRANS_ROT270
                case 7: lx = w - 1 - dy; ly = h - 1 - dx; break;     // TRANS_MIRROR_ROT90
                default: lx = dx; ly = dy; break;
            }
            int32_t sx = xSrc + lx;
            int32_t sy = ySrc + ly;
            if (sx < 0 || sy < 0 || sx >= sw || sy >= sh) continue;
            uint32_t p = srcPix[sy * sw + sx];
            if (!useAlpha) {
                dRow[dx] = p | 0xFF000000u;
            } else {
                uint32_t a = p >> 24;
                if (a == 255) dRow[dx] = p;
                else if (a > 0) dRow[dx] = alphaBlend(dRow[dx], p);
            }
        }
    }
}

void GraphicsPayload::drawString(const std::u16string& str, int32_t x, int32_t y, int32_t anchor) {
    if (!target || str.empty()) return;
    int32_t totalW = static_cast<int32_t>(str.size()) * 6;
    int32_t totalH = 8;
    applyAnchor(x, y, totalW, totalH, anchor, true);

    for (size_t i = 0; i < str.size(); ++i) {
        char16_t ch = str[i];
        int idx = (ch >= 32 && ch <= 126) ? static_cast<int>(ch - 32) : ('?' - 32);
        const uint8_t* cols = kFont5x7[idx];
        int32_t gx = x + static_cast<int32_t>(i) * 6;
        for (int c = 0; c < 5; ++c) {
            uint8_t bits = cols[c];
            for (int r = 0; r < 7; ++r) {
                if (bits & (1u << r)) {
                    putPixel(gx + c, y + r, color);
                }
            }
        }
    }
}

} // namespace j2me
