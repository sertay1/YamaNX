#pragma once
#include <SDL2/SDL.h>
#include <SDL2/SDL_image.h>
#include <SDL2/SDL2_gfxPrimitives.h>
#include <cmath>
#include <cstdint>
#include <vector>
#include <algorithm>

// Zero-exception, GPU-accelerated Anti-Aliased SDF 9-Slice UI & Real Gaussian Blur Engine
namespace UiGfx {

static SDL_Texture* texAASolid = nullptr;
static SDL_Texture* texAABorderThin = nullptr;
static SDL_Texture* texAABorderThick = nullptr;
static SDL_Texture* texAAGlow = nullptr;
static SDL_Texture* texTopFade = nullptr;
static SDL_Texture* texBotFade = nullptr;
static SDL_Texture* texVignette = nullptr;
static SDL_Texture* texHeroGrad = nullptr;
static SDL_Texture* texBlurpleGrad = nullptr;
static SDL_Texture* texEmeraldGrad = nullptr;
static SDL_Texture* texLogoGlow = nullptr;
static SDL_Texture* texLogoShadow = nullptr;
static SDL_Texture* texBattFrame = nullptr;
static SDL_Texture* texMoodBg[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
static SDL_Texture* texGridCanvas = nullptr;
static SDL_Texture* texGridMask = nullptr;
static SDL_Texture* texModalScene = nullptr;
static SDL_Texture* texBlur1 = nullptr;
static SDL_Texture* texBlur2 = nullptr;
static SDL_Texture* texBlur3 = nullptr;
static SDL_Texture* prevGridTarget = nullptr;
static bool hasModalBlurTargets = false;
static SDL_BlendMode maskBlendMode = SDL_BLENDMODE_NONE;
static bool hasGridAlphaMask = false;
static int gridMaskW = 0;
static int gridMaskH = 0;
static int logoGlowPadX = 0;
static int logoGlowPadY = 0;

static constexpr int AA_SZ = 64;
static constexpr int AA_R = 24;
static constexpr int GLOW_SZ = 96;
static constexpr int GLOW_PAD = 24;

static inline float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float smoothstepf(float e0, float e1, float x) {
    float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

static inline Uint32 packRGBA(Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    return ((Uint32)r << 24) | ((Uint32)g << 16) | ((Uint32)b << 8) | (Uint32)a;
}

// Signed distance to centered rounded box of half-extents (bx, by) with corner radius r
static inline float sdRoundedBox(float px, float py, float bx, float by, float r) {
    float qx = fabsf(px) - bx + r;
    float qy = fabsf(py) - by + r;
    float mx = qx > 0.0f ? qx : 0.0f;
    float my = qy > 0.0f ? qy : 0.0f;
    float inside = (qx > qy ? qx : qy);
    if (inside > 0.0f) inside = 0.0f;
    return sqrtf(mx * mx + my * my) + inside - r;
}

static SDL_Texture* makeGradientTex(SDL_Renderer* ren, int w, int h,
                                    Uint8 r1, Uint8 g1, Uint8 b1, Uint8 a1,
                                    Uint8 r2, Uint8 g2, Uint8 b2, Uint8 a2,
                                    Uint8 r3, Uint8 g3, Uint8 b3, Uint8 a3) {
    std::vector<Uint32> px((size_t)(w * h));
    for (int y = 0; y < h; y++) {
        float fy = (float)y / (float)(h - 1);
        for (int x = 0; x < w; x++) {
            float fx = (float)x / (float)(w - 1);
            float t = clampf(fx * 0.65f + fy * 0.35f, 0.0f, 1.0f);
            float r, g, b, a;
            if (t < 0.5f) {
                float u = t * 2.0f;
                r = r1 + (r2 - r1) * u;
                g = g1 + (g2 - g1) * u;
                b = b1 + (b2 - b1) * u;
                a = a1 + (a2 - a1) * u;
            } else {
                float u = (t - 0.5f) * 2.0f;
                r = r2 + (r3 - r2) * u;
                g = g2 + (g3 - g2) * u;
                b = b2 + (b3 - b2) * u;
                a = a2 + (a3 - a2) * u;
            }
            px[(size_t)(y * w + x)] = packRGBA((Uint8)r, (Uint8)g, (Uint8)b, (Uint8)a);
        }
    }
    SDL_Texture* tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, w, h);
    if (tex) {
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        SDL_UpdateTexture(tex, nullptr, px.data(), w * (int)sizeof(Uint32));
    }
    return tex;
}

// Fast 3-pass separable box blur on RGBA float/byte buffer -> smooth Gaussian approximation
static void boxBlurRGBA(std::vector<float>& buf, int w, int h, int radius, int passes) {
    std::vector<float> tmp(buf.size());
    float inv = 1.0f / (float)(radius * 2 + 1);
    for (int pass = 0; pass < passes; pass++) {
        // Horizontal
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                float sr = 0, sg = 0, sb = 0, sa = 0;
                for (int k = -radius; k <= radius; k++) {
                    int sx = x + k;
                    if (sx < 0) sx = 0;
                    if (sx >= w) sx = w - 1;
                    size_t idx = (size_t)((y * w + sx) * 4);
                    sr += buf[idx + 0];
                    sg += buf[idx + 1];
                    sb += buf[idx + 2];
                    sa += buf[idx + 3];
                }
                size_t oidx = (size_t)((y * w + x) * 4);
                tmp[oidx + 0] = sr * inv;
                tmp[oidx + 1] = sg * inv;
                tmp[oidx + 2] = sb * inv;
                tmp[oidx + 3] = sa * inv;
            }
        }
        // Vertical
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                float sr = 0, sg = 0, sb = 0, sa = 0;
                for (int k = -radius; k <= radius; k++) {
                    int sy = y + k;
                    if (sy < 0) sy = 0;
                    if (sy >= h) sy = h - 1;
                    size_t idx = (size_t)((sy * w + x) * 4);
                    sr += tmp[idx + 0];
                    sg += tmp[idx + 1];
                    sb += tmp[idx + 2];
                    sa += tmp[idx + 3];
                }
                size_t oidx = (size_t)((y * w + x) * 4);
                buf[oidx + 0] = sr * inv;
                buf[oidx + 1] = sg * inv;
                buf[oidx + 2] = sb * inv;
                buf[oidx + 3] = sa * inv;
            }
        }
    }
}

// Create a TRUE Gaussian-blurred, saturation-boosted (1.65x) PS5 cover backdrop texture (48x27)
static SDL_Texture* createBlurredCoverTexture(SDL_Renderer* ren, SDL_Surface* srcSurf) {
    if (!ren || !srcSurf) return nullptr;
    SDL_Surface* rgba = SDL_ConvertSurfaceFormat(srcSurf, SDL_PIXELFORMAT_RGBA32, 0);
    if (!rgba) return nullptr;

    const int bw = 48, bh = 27;
    std::vector<float> buf((size_t)(bw * bh * 4), 0.0f);
    const Uint8* srcPx = (const Uint8*)rgba->pixels;
    int pitch = rgba->pitch;
    int sw = rgba->w, sh = rgba->h;

    for (int y = 0; y < bh; y++) {
        int y0 = (y * sh) / bh;
        int y1 = std::max(y0 + 1, ((y + 1) * sh) / bh);
        for (int x = 0; x < bw; x++) {
            int x0 = (x * sw) / bw;
            int x1 = std::max(x0 + 1, ((x + 1) * sw) / bw);
            float sr = 0, sg = 0, sb = 0;
            int cnt = 0;
            for (int sy = y0; sy < y1; sy++) {
                const Uint8* row = srcPx + sy * pitch;
                for (int sx = x0; sx < x1; sx++) {
                    sr += row[sx * 4 + 0];
                    sg += row[sx * 4 + 1];
                    sb += row[sx * 4 + 2];
                    cnt++;
                }
            }
            if (cnt > 0) {
                float r = sr / (float)cnt;
                float g = sg / (float)cnt;
                float b = sb / (float)cnt;
                // Vivid HTML PS5 color wash: saturation 1.95x + gentle brightness boost 1.06x
                float lum = 0.299f * r + 0.587f * g + 0.114f * b;
                r = clampf((lum + (r - lum) * 1.95f) * 1.06f, 0.0f, 255.0f);
                g = clampf((lum + (g - lum) * 1.95f) * 1.06f, 0.0f, 255.0f);
                b = clampf((lum + (b - lum) * 1.95f) * 1.06f, 0.0f, 255.0f);
                size_t idx = (size_t)((y * bw + x) * 4);
                buf[idx + 0] = r;
                buf[idx + 1] = g;
                buf[idx + 2] = b;
                buf[idx + 3] = 255.0f;
            }
        }
    }
    SDL_FreeSurface(rgba);

    // 3 passes of radius-3 box blur on 48x27 -> silky smooth PS5 Gaussian color wash!
    boxBlurRGBA(buf, bw, bh, 3, 3);

    std::vector<Uint32> outPx((size_t)(bw * bh));
    for (int i = 0; i < bw * bh; i++) {
        outPx[(size_t)i] = packRGBA(
            (Uint8)clampf(buf[(size_t)(i * 4 + 0)], 0.0f, 255.0f),
            (Uint8)clampf(buf[(size_t)(i * 4 + 1)], 0.0f, 255.0f),
            (Uint8)clampf(buf[(size_t)(i * 4 + 2)], 0.0f, 255.0f),
            255
        );
    }
    SDL_Texture* tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, bw, bh);
    if (tex) {
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        SDL_UpdateTexture(tex, nullptr, outPx.data(), bw * (int)sizeof(Uint32));
    }
    return tex;
}

// Create a crisp cover texture with anti-aliased rounded corners so images NEVER poke out of cards!
static SDL_Texture* createRoundedCoverTexture(SDL_Renderer* ren, SDL_Surface* srcSurf, float cornerR, bool roundBottom) {
    if (!ren || !srcSurf) return nullptr;
    SDL_Surface* rgba = SDL_ConvertSurfaceFormat(srcSurf, SDL_PIXELFORMAT_RGBA32, 0);
    if (!rgba) return nullptr;

    Uint8* px = (Uint8*)rgba->pixels;
    int w = rgba->w, h = rgba->h, pitch = rgba->pitch;
    int rInt = (int)ceilf(cornerR) + 2;

    for (int y = 0; y < h; y++) {
        bool inTop = (y < rInt);
        bool inBot = (roundBottom && y >= h - rInt);
        if (!inTop && !inBot) continue;
        Uint8* row = px + y * pitch;
        for (int x = 0; x < w; x++) {
            bool inLeft = (x < rInt);
            bool inRight = (x >= w - rInt);
            if (!inLeft && !inRight) continue;

            float cx = inLeft ? cornerR : ((float)w - 1.0f - cornerR);
            float cy = inTop  ? cornerR : ((float)h - 1.0f - cornerR);
            float dx = (float)x - cx;
            float dy = (float)y - cy;
            // Only apply outside the corner quadrant center
            if ((inLeft && dx < 0.0f) || (inRight && dx > 0.0f)) {
                if ((inTop && dy < 0.0f) || (inBot && dy > 0.0f)) {
                    float dist = sqrtf(dx * dx + dy * dy);
                    float cov = 1.0f - smoothstepf(cornerR - 0.85f, cornerR + 0.65f, dist);
                    row[x * 4 + 3] = (Uint8)((float)row[x * 4 + 3] * cov);
                }
            }
        }
    }

    SDL_Texture* tex = SDL_CreateTextureFromSurface(ren, rgba);
    SDL_FreeSurface(rgba);
    if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    return tex;
}

// Create TRUE contour-hugging CSS drop-shadow glow from logo.png alpha!
static void createLogoGlowFromFile(SDL_Renderer* ren, const char* path) {
    SDL_Surface* raw = IMG_Load(path);
    if (!raw) return;
    SDL_Surface* rgba = SDL_ConvertSurfaceFormat(raw, SDL_PIXELFORMAT_RGBA32, 0);
    SDL_FreeSurface(raw);
    if (!rgba) return;

    // Downsample logo to ~140px wide with generous glow padding for super-fast & velvety blur
    int targetW = 140;
    int targetH = std::max(16, (rgba->h * targetW) / std::max(1, rgba->w));
    int pad = 22;
    int gw = targetW + pad * 2;
    int gh = targetH + pad * 2;
    logoGlowPadX = pad;
    logoGlowPadY = pad;

    std::vector<float> buf((size_t)(gw * gh * 4), 0.0f);
    const Uint8* srcPx = (const Uint8*)rgba->pixels;
    int pitch = rgba->pitch;

    for (int y = 0; y < targetH; y++) {
        int sy = (y * rgba->h) / targetH;
        const Uint8* row = srcPx + sy * pitch;
        for (int x = 0; x < targetW; x++) {
            int sx = (x * rgba->w) / targetW;
            float a = (float)row[sx * 4 + 3];
            if (a > 8.0f) {
                size_t idx = (size_t)(((y + pad) * gw + (x + pad)) * 4);
                // Mix crimson glow + slight white lift for bright halo matching HTML drop-shadow
                buf[idx + 0] = 255.0f;
                buf[idx + 1] = 52.0f;
                buf[idx + 2] = 74.0f;
                buf[idx + 3] = a;
            }
        }
    }
    SDL_FreeSurface(rgba);

    boxBlurRGBA(buf, gw, gh, 5, 3);

    std::vector<Uint32> outPx((size_t)(gw * gh));
    std::vector<Uint32> shdPx((size_t)(gw * gh));
    for (int i = 0; i < gw * gh; i++) {
        float rawA = buf[(size_t)(i * 4 + 3)];
        float a = clampf(rawA * 1.45f, 0.0f, 255.0f);
        float t = a / 255.0f;
        Uint8 r = 255;
        Uint8 g = (Uint8)clampf(36.0f + t * 70.0f, 0.0f, 255.0f);
        Uint8 b = (Uint8)clampf(54.0f + t * 70.0f, 0.0f, 255.0f);
        outPx[(size_t)i] = packRGBA(r, g, b, (Uint8)a);

        // Soft dark drop-shadow silhouette so logo NEVER blends into bright/colorful covers
        float sa = clampf(rawA * 1.65f, 0.0f, 230.0f);
        shdPx[(size_t)i] = packRGBA(4, 5, 10, (Uint8)sa);
    }
    texLogoGlow = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, gw, gh);
    if (texLogoGlow) {
        SDL_SetTextureBlendMode(texLogoGlow, SDL_BLENDMODE_ADD);
        SDL_UpdateTexture(texLogoGlow, nullptr, outPx.data(), gw * (int)sizeof(Uint32));
    }
    texLogoShadow = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, gw, gh);
    if (texLogoShadow) {
        SDL_SetTextureBlendMode(texLogoShadow, SDL_BLENDMODE_BLEND);
        SDL_UpdateTexture(texLogoShadow, nullptr, shdPx.data(), gw * (int)sizeof(Uint32));
    }
}

// Create 6 rich blurred ambient mood backgrounds for tabs with no selected game
static void createMoodBackdrops(SDL_Renderer* ren) {
    struct MoodDef {
        Uint8 c1[3]; // top-left glow
        Uint8 c2[3]; // center-right glow
        Uint8 c3[3]; // deep base
    };
    static const MoodDef moods[6] = {
        { {210, 20, 48},  {110, 35, 190}, {16, 12, 28} }, // Obsidian Crimson & Violet
        { {45, 95, 235},  {125, 45, 220}, {12, 16, 36} }, // Royal Indigo & Blue
        { {18, 175, 120}, {24, 110, 180}, {10, 22, 26} }, // Emerald & Deep Teal
        { {230, 100, 32}, {190, 28, 86},  {24, 14, 22} }, // Sunset Amber & Crimson
        { {14, 165, 225}, {92, 62, 225},  {12, 18, 34} }, // Cyber Cyan & Violet
        { {195, 38, 145}, {76, 48, 210},  {20, 12, 30} }  // Magenta & Deep Plum
    };

    const int bw = 48, bh = 27;
    for (int m = 0; m < 6; m++) {
        std::vector<float> buf((size_t)(bw * bh * 4), 0.0f);
        for (int y = 0; y < bh; y++) {
            float ny = (float)y / (float)(bh - 1);
            for (int x = 0; x < bw; x++) {
                float nx = (float)x / (float)(bw - 1);
                float d1 = sqrtf((nx - 0.24f) * (nx - 0.24f) + (ny - 0.28f) * (ny - 0.28f) * 1.4f);
                float w1 = clampf(1.0f - d1 * 1.45f, 0.0f, 1.0f);
                w1 = w1 * w1;

                float d2 = sqrtf((nx - 0.78f) * (nx - 0.78f) + (ny - 0.68f) * (ny - 0.68f) * 1.4f);
                float w2 = clampf(1.0f - d2 * 1.40f, 0.0f, 1.0f);
                w2 = w2 * w2;

                float r = moods[m].c3[0] + (moods[m].c1[0] - moods[m].c3[0]) * w1 + (moods[m].c2[0] - moods[m].c3[0]) * w2 * 0.85f;
                float g = moods[m].c3[1] + (moods[m].c1[1] - moods[m].c3[1]) * w1 + (moods[m].c2[1] - moods[m].c3[1]) * w2 * 0.85f;
                float b = moods[m].c3[2] + (moods[m].c1[2] - moods[m].c3[2]) * w1 + (moods[m].c2[2] - moods[m].c3[2]) * w2 * 0.85f;

                size_t idx = (size_t)((y * bw + x) * 4);
                buf[idx + 0] = clampf(r, 0.0f, 255.0f);
                buf[idx + 1] = clampf(g, 0.0f, 255.0f);
                buf[idx + 2] = clampf(b, 0.0f, 255.0f);
                buf[idx + 3] = 255.0f;
            }
        }
        boxBlurRGBA(buf, bw, bh, 3, 2);
        std::vector<Uint32> outPx((size_t)(bw * bh));
        for (int i = 0; i < bw * bh; i++) {
            outPx[(size_t)i] = packRGBA(
                (Uint8)buf[(size_t)(i * 4 + 0)],
                (Uint8)buf[(size_t)(i * 4 + 1)],
                (Uint8)buf[(size_t)(i * 4 + 2)],
                255
            );
        }
        texMoodBg[m] = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, bw, bh);
        if (texMoodBg[m]) {
            SDL_SetTextureBlendMode(texMoodBg[m], SDL_BLENDMODE_BLEND);
            SDL_UpdateTexture(texMoodBg[m], nullptr, outPx.data(), bw * (int)sizeof(Uint32));
        }
    }
}

static void init(SDL_Renderer* ren) {
    // 1) Anti-aliased SDF Solid Rounded Box (64x64, R=24)
    {
        std::vector<Uint32> solidPx(AA_SZ * AA_SZ);
        std::vector<Uint32> thinPx(AA_SZ * AA_SZ);
        std::vector<Uint32> thickPx(AA_SZ * AA_SZ);
        float half = (float)AA_SZ * 0.5f;
        float boxHalf = half - 1.0f;
        for (int y = 0; y < AA_SZ; y++) {
            for (int x = 0; x < AA_SZ; x++) {
                float px = ((float)x + 0.5f) - half;
                float py = ((float)y + 0.5f) - half;
                float d = sdRoundedBox(px, py, boxHalf, boxHalf, (float)AA_R);
                float aSolid = 1.0f - smoothstepf(-0.75f, 0.75f, d);
                float aThin  = (1.0f - smoothstepf(-0.75f, 0.75f, d)) * smoothstepf(-2.6f, -1.0f, d);
                float aThick = (1.0f - smoothstepf(-0.75f, 0.75f, d)) * smoothstepf(-4.4f, -2.8f, d);
                solidPx[(size_t)(y * AA_SZ + x)] = packRGBA(255, 255, 255, (Uint8)(aSolid * 255.0f));
                thinPx[(size_t)(y * AA_SZ + x)]  = packRGBA(255, 255, 255, (Uint8)(aThin * 255.0f));
                thickPx[(size_t)(y * AA_SZ + x)] = packRGBA(255, 255, 255, (Uint8)(aThick * 255.0f));
            }
        }
        texAASolid = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, AA_SZ, AA_SZ);
        texAABorderThin = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, AA_SZ, AA_SZ);
        texAABorderThick = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, AA_SZ, AA_SZ);
        if (texAASolid) { SDL_SetTextureBlendMode(texAASolid, SDL_BLENDMODE_BLEND); SDL_UpdateTexture(texAASolid, nullptr, solidPx.data(), AA_SZ * 4); }
        if (texAABorderThin) { SDL_SetTextureBlendMode(texAABorderThin, SDL_BLENDMODE_BLEND); SDL_UpdateTexture(texAABorderThin, nullptr, thinPx.data(), AA_SZ * 4); }
        if (texAABorderThick) { SDL_SetTextureBlendMode(texAABorderThick, SDL_BLENDMODE_BLEND); SDL_UpdateTexture(texAABorderThick, nullptr, thickPx.data(), AA_SZ * 4); }
    }

    // 2) Soft Anti-Aliased Drop Shadow / Glow 9-slice (96x96)
    {
        std::vector<Uint32> glowPx(GLOW_SZ * GLOW_SZ);
        float half = (float)GLOW_SZ * 0.5f;
        float boxHalf = half - (float)GLOW_PAD;
        for (int y = 0; y < GLOW_SZ; y++) {
            for (int x = 0; x < GLOW_SZ; x++) {
                float px = ((float)x + 0.5f) - half;
                float py = ((float)y + 0.5f) - half;
                float d = sdRoundedBox(px, py, boxHalf, boxHalf, 14.0f);
                float a = 0.0f;
                if (d <= 0.0f) a = 1.0f;
                else {
                    float t = clampf(1.0f - d / (float)GLOW_PAD, 0.0f, 1.0f);
                    a = t * t * t;
                }
                glowPx[(size_t)(y * GLOW_SZ + x)] = packRGBA(255, 255, 255, (Uint8)(a * 255.0f));
            }
        }
        texAAGlow = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, GLOW_SZ, GLOW_SZ);
        if (texAAGlow) { SDL_SetTextureBlendMode(texAAGlow, SDL_BLENDMODE_BLEND); SDL_UpdateTexture(texAAGlow, nullptr, glowPx.data(), GLOW_SZ * 4); }
    }

    // 3) Smooth Top & Bottom Scroll Edge Fades (subtle transparent dissolve, no heavy dark strip!)
    {
        Uint32 topPx[32], botPx[32];
        for (int i = 0; i < 32; i++) {
            float t = (float)i / 31.0f;
            float eTop = (1.0f - t) * (1.0f - t);
            float eBot = t * t;
            topPx[i] = packRGBA(8, 9, 15, (Uint8)(eTop * 155.0f));
            botPx[i] = packRGBA(8, 9, 15, (Uint8)(eBot * 195.0f));
        }
        texTopFade = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, 1, 32);
        texBotFade = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, 1, 32);
        if (texTopFade) { SDL_SetTextureBlendMode(texTopFade, SDL_BLENDMODE_BLEND); SDL_UpdateTexture(texTopFade, nullptr, topPx, 4); }
        if (texBotFade) { SDL_SetTextureBlendMode(texBotFade, SDL_BLENDMODE_BLEND); SDL_UpdateTexture(texBotFade, nullptr, botPx, 4); }
    }

    // 4) Vivid HTML Two-Layer PS5 Vignette (lets bright saturated cover wash radiate cleanly!)
    {
        const int vw = 64, vh = 36;
        std::vector<Uint32> vigPx(vw * vh);
        for (int y = 0; y < vh; y++) {
            float ny = (float)y / (float)(vh - 1);
            for (int x = 0; x < vw; x++) {
                float nx = (float)x / (float)(vw - 1);
                float dx = (nx - 0.50f) / 0.88f;
                float dy = (ny - 0.28f) / 0.78f;
                float rDist = sqrtf(dx * dx + dy * dy);
                float aRad = (rDist < 0.70f)
                    ? (0.04f + (0.34f - 0.04f) * (rDist / 0.70f))
                    : (0.34f + (0.72f - 0.34f) * clampf((rDist - 0.70f) / 0.30f, 0.0f, 1.0f));

                float aLin = (ny < 0.35f)
                    ? (0.24f + (0.08f - 0.24f) * (ny / 0.35f))
                    : (0.08f + (0.64f - 0.08f) * ((ny - 0.35f) / 0.65f));

                float aComb = aRad + aLin * (1.0f - aRad);
                aComb = clampf(aComb * 0.78f, 0.0f, 0.82f);
                vigPx[(size_t)(y * vw + x)] = packRGBA(7, 8, 14, (Uint8)(aComb * 255.0f));
            }
        }
        texVignette = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, vw, vh);
        if (texVignette) {
            SDL_SetTextureBlendMode(texVignette, SDL_BLENDMODE_BLEND);
            SDL_UpdateTexture(texVignette, nullptr, vigPx.data(), vw * 4);
        }
    }

    // 5) Card Gradient Fills (Hakkında Hero & Discord Cards)
    texHeroGrad    = makeGradientTex(ren, 64, 32, 62, 16, 26, 238, 16, 18, 29, 238, 34, 28, 62, 238);
    texBlurpleGrad = makeGradientTex(ren, 48, 24, 32, 36, 72, 234, 17, 19, 32, 232, 14, 16, 26, 232);
    texEmeraldGrad = makeGradientTex(ren, 48, 24, 18, 48, 36, 234, 16, 22, 28, 232, 14, 16, 26, 232);

    // 6) Contour-hugging logo glow & 6 vibrant ambient mood backdrops
    createLogoGlowFromFile(ren, "romfs:/logo.png");
    createMoodBackdrops(ren);

    // 6b) Pixel-exact 1:1 24x13 HTML-style crisp rounded battery frame (zero scaling distortion!)
    {
        const int bw = 24, bh = 13;
        std::vector<Uint32> bPx((size_t)(bw * bh));
        float cx = (float)bw * 0.5f;
        float cy = (float)bh * 0.5f;
        float bx = cx - 0.8f;
        float by = cy - 0.8f;
        for (int y = 0; y < bh; y++) {
            for (int x = 0; x < bw; x++) {
                float d = sdRoundedBox(((float)x + 0.5f) - cx, ((float)y + 0.5f) - cy, bx, by, 3.0f);
                // Crisp 1.6px anti-aliased stroke matching HTML border-[1.5px] rounded-[3px]
                float outer = 1.0f - smoothstepf(-0.45f, 0.55f, d);
                float inner = smoothstepf(-2.15f, -1.15f, d);
                float a = clampf(outer * inner, 0.0f, 1.0f);
                bPx[(size_t)(y * bw + x)] = packRGBA(255, 255, 255, (Uint8)(a * 255.0f));
            }
        }
        texBattFrame = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, bw, bh);
        if (texBattFrame) {
            SDL_SetTextureBlendMode(texBattFrame, SDL_BLENDMODE_BLEND);
            SDL_UpdateTexture(texBattFrame, nullptr, bPx.data(), bw * 4);
        }
    }

    // 7) Offscreen grid canvas + true alpha-multiply vertical edge mask (identical to CSS mask-image!)
    {
        gridMaskW = 1280;
        gridMaskH = 720 - 92 - 40; // TOP_BAR_H=92, BOT_BAR_H=40 -> 588px
        texGridCanvas = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, gridMaskW, gridMaskH);
        if (texGridCanvas) {
            SDL_SetTextureBlendMode(texGridCanvas, SDL_BLENDMODE_BLEND);
        }
        std::vector<Uint32> maskPx((size_t)gridMaskH);
        int fadeTop = 26;
        int fadeBot = 24;
        for (int y = 0; y < gridMaskH; y++) {
            float a = 1.0f;
            if (y < fadeTop) {
                float t = (float)y / (float)fadeTop;
                a = t * t * (3.0f - 2.0f * t);
            } else if (y >= gridMaskH - fadeBot) {
                float t = (float)(gridMaskH - 1 - y) / (float)fadeBot;
                a = t * t * (3.0f - 2.0f * t);
            }
            maskPx[(size_t)y] = packRGBA(255, 255, 255, (Uint8)(clampf(a, 0.0f, 1.0f) * 255.0f));
        }
        texGridMask = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, 1, gridMaskH);
        if (texGridMask) {
            SDL_UpdateTexture(texGridMask, nullptr, maskPx.data(), 4);
            maskBlendMode = SDL_ComposeCustomBlendMode(
                SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD,
                SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_SRC_ALPHA, SDL_BLENDOPERATION_ADD
            );
            if (SDL_SetTextureBlendMode(texGridMask, maskBlendMode) == 0 && texGridCanvas != nullptr) {
                hasGridAlphaMask = true;
            }
        }
    }

    // 8) GPU-accelerated frosted-glass modal backdrop blur targets (HTML backdrop-filter: blur)
    {
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
        texModalScene = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, 1280, 720);
        texBlur1      = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, 320, 180);
        texBlur2      = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, 128, 72);
        texBlur3      = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, 64, 36);
        if (texModalScene && texBlur1 && texBlur2 && texBlur3) {
            SDL_SetTextureBlendMode(texModalScene, SDL_BLENDMODE_NONE);
            SDL_SetTextureBlendMode(texBlur1, SDL_BLENDMODE_NONE);
            SDL_SetTextureBlendMode(texBlur2, SDL_BLENDMODE_BLEND);
            SDL_SetTextureBlendMode(texBlur3, SDL_BLENDMODE_BLEND);
            hasModalBlurTargets = true;
        }
    }
}

static bool beginModalSceneCapture(SDL_Renderer* ren) {
    if (!hasModalBlurTargets || !texModalScene) return false;
    if (SDL_SetRenderTarget(ren, texModalScene) != 0) return false;
    SDL_RenderSetClipRect(ren, nullptr);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(ren, 8, 9, 15, 255);
    SDL_RenderClear(ren);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    return true;
}

static void endModalSceneCaptureAndBlur(SDL_Renderer* ren, float blurAmount) {
    if (!hasModalBlurTargets || !texModalScene) return;
    SDL_RenderSetClipRect(ren, nullptr);

    // Progressive GPU 5-tap Kawase downsample + tent upsample (silky smooth, zero pixel blocks!)
    // Step 1: 1280x720 -> 320x180
    SDL_SetRenderTarget(ren, texBlur1);
    SDL_SetTextureBlendMode(texModalScene, SDL_BLENDMODE_NONE);
    SDL_RenderCopy(ren, texModalScene, nullptr, nullptr);

    // Step 2: 320x180 -> 128x72
    SDL_SetRenderTarget(ren, texBlur2);
    SDL_SetTextureBlendMode(texBlur1, SDL_BLENDMODE_NONE);
    SDL_RenderCopy(ren, texBlur1, nullptr, nullptr);

    // Step 3: 128x72 -> 64x36 (5-tap diagonal Kawase average)
    SDL_SetRenderTarget(ren, texBlur3);
    SDL_SetTextureBlendMode(texBlur2, SDL_BLENDMODE_NONE);
    SDL_SetTextureAlphaMod(texBlur2, 255);
    SDL_RenderCopy(ren, texBlur2, nullptr, nullptr);
    SDL_SetTextureBlendMode(texBlur2, SDL_BLENDMODE_BLEND);
    const int dOx[4] = { -1, 1, -1, 1 };
    const int dOy[4] = { -1, -1, 1, 1 };
    const Uint8 tapA[4] = { 128, 85, 64, 51 };
    for (int t = 0; t < 4; t++) {
        SDL_SetTextureAlphaMod(texBlur2, tapA[t]);
        SDL_Rect dst = { dOx[t], dOy[t], 64, 36 };
        SDL_RenderCopy(ren, texBlur2, nullptr, &dst);
    }

    // Step 4: 64x36 -> 128x72 (5-tap cardinal tent upsample to remove any linear diamond artifacts)
    SDL_SetRenderTarget(ren, texBlur2);
    SDL_SetTextureBlendMode(texBlur3, SDL_BLENDMODE_NONE);
    SDL_SetTextureAlphaMod(texBlur3, 255);
    SDL_RenderCopy(ren, texBlur3, nullptr, nullptr);
    SDL_SetTextureBlendMode(texBlur3, SDL_BLENDMODE_BLEND);
    const int uOx[4] = { -1, 1, 0, 0 };
    const int uOy[4] = { 0, 0, -1, 1 };
    for (int t = 0; t < 4; t++) {
        SDL_SetTextureAlphaMod(texBlur3, tapA[t]);
        SDL_Rect dst = { uOx[t], uOy[t], 128, 72 };
        SDL_RenderCopy(ren, texBlur3, nullptr, &dst);
    }

    // Step 5: Blit sharp scene + crossfade frosted blur onto screen using modal animation curve
    SDL_SetRenderTarget(ren, nullptr);
    SDL_RenderSetClipRect(ren, nullptr);
    SDL_SetTextureBlendMode(texModalScene, SDL_BLENDMODE_NONE);
    SDL_RenderCopy(ren, texModalScene, nullptr, nullptr);

    Uint8 ba = (Uint8)(clampf(blurAmount, 0.0f, 1.0f) * 255.0f);
    if (ba > 0) {
        SDL_SetTextureBlendMode(texBlur2, SDL_BLENDMODE_BLEND);
        SDL_SetTextureAlphaMod(texBlur2, ba);
        SDL_RenderCopy(ren, texBlur2, nullptr, nullptr);
        SDL_SetTextureAlphaMod(texBlur2, 255);
    }
}

static bool beginMaskedGrid(SDL_Renderer* ren) {
    if (!hasGridAlphaMask || !texGridCanvas) return false;
    prevGridTarget = SDL_GetRenderTarget(ren);
    if (SDL_SetRenderTarget(ren, texGridCanvas) != 0) {
        prevGridTarget = nullptr;
        return false;
    }
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 0);
    SDL_RenderClear(ren);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    return true;
}

static void endMaskedGrid(SDL_Renderer* ren, int dstY, bool fadeTopEdge) {
    if (!hasGridAlphaMask || !texGridCanvas || !texGridMask) return;
    if (fadeTopEdge) {
        SDL_Rect fullMask = { 0, 0, gridMaskW, gridMaskH };
        SDL_RenderCopy(ren, texGridMask, nullptr, &fullMask);
    } else {
        // Only apply bottom fade when scrolled at very top so row 1 stays 100% crisp
        int botH = 30;
        SDL_Rect srcBot = { 0, gridMaskH - botH, 1, botH };
        SDL_Rect dstBot = { 0, gridMaskH - botH, gridMaskW, botH };
        SDL_RenderCopy(ren, texGridMask, &srcBot, &dstBot);
    }
    SDL_SetRenderTarget(ren, prevGridTarget);
    prevGridTarget = nullptr;
    SDL_Rect dstR = { 0, dstY, gridMaskW, gridMaskH };
    SDL_RenderCopy(ren, texGridCanvas, nullptr, &dstR);
}

static void shutdown() {
    auto destroy = [](SDL_Texture*& t) { if (t) { SDL_DestroyTexture(t); t = nullptr; } };
    destroy(texAASolid);
    destroy(texAABorderThin);
    destroy(texAABorderThick);
    destroy(texAAGlow);
    destroy(texTopFade);
    destroy(texBotFade);
    destroy(texVignette);
    destroy(texHeroGrad);
    destroy(texBlurpleGrad);
    destroy(texEmeraldGrad);
    destroy(texLogoGlow);
    destroy(texLogoShadow);
    destroy(texBattFrame);
    destroy(texGridCanvas);
    destroy(texGridMask);
    destroy(texModalScene);
    destroy(texBlur1);
    destroy(texBlur2);
    destroy(texBlur3);
    hasGridAlphaMask = false;
    hasModalBlurTargets = false;
    for (int i = 0; i < 6; i++) destroy(texMoodBg[i]);
}

// Generic 9-slice draw helper
static void draw9Slice(SDL_Renderer* ren, SDL_Texture* tex, int texSz, int srcBorder,
                       int x, int y, int w, int h, int dstR,
                       Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    if (!tex || w <= 0 || h <= 0 || a == 0) return;
    int cr = dstR;
    if (cr * 2 > w) cr = w / 2;
    if (cr * 2 > h) cr = h / 2;
    if (cr < 1) cr = 1;

    SDL_SetTextureColorMod(tex, r, g, b);
    SDL_SetTextureAlphaMod(tex, a);

    int sb = srcBorder;
    int sm = texSz - sb * 2;
    int dw = w - cr * 2;
    int dh = h - cr * 2;

    SDL_Rect s[9] = {
        { 0,       0,       sb, sb }, { sb, 0,       sm, sb }, { texSz - sb, 0,       sb, sb },
        { 0,       sb,      sb, sm }, { sb, sb,      sm, sm }, { texSz - sb, sb,      sb, sm },
        { 0,       texSz-sb,sb, sb }, { sb, texSz-sb,sm, sb }, { texSz - sb, texSz-sb,sb, sb }
    };
    SDL_Rect d[9] = {
        { x,        y,        cr, cr }, { x + cr, y,        dw, cr }, { x + w - cr, y,        cr, cr },
        { x,        y + cr,   cr, dh }, { x + cr, y + cr,   dw, dh }, { x + w - cr, y + cr,   cr, dh },
        { x,        y + h-cr, cr, cr }, { x + cr, y + h-cr, dw, cr }, { x + w - cr, y + h-cr, cr, cr }
    };
    for (int i = 0; i < 9; i++) {
        if (d[i].w > 0 && d[i].h > 0) SDL_RenderCopy(ren, tex, &s[i], &d[i]);
    }
}

static inline void drawAARoundedBox(SDL_Renderer* ren, int x, int y, int w, int h, int r,
                                    Uint8 R, Uint8 G, Uint8 B, Uint8 A) {
    draw9Slice(ren, texAASolid, AA_SZ, AA_R + 2, x, y, w, h, r, R, G, B, A);
}

static inline void drawAARoundedBorder(SDL_Renderer* ren, int x, int y, int w, int h, int r,
                                       bool thick, Uint8 R, Uint8 G, Uint8 B, Uint8 A) {
    draw9Slice(ren, thick ? texAABorderThick : texAABorderThin, AA_SZ, AA_R + 2, x, y, w, h, r, R, G, B, A);
}

static inline void drawAAGlow(SDL_Renderer* ren, int x, int y, int w, int h, int spread,
                              Uint8 R, Uint8 G, Uint8 B, Uint8 A) {
    int gx = x - spread;
    int gy = y - spread;
    int gw = w + spread * 2;
    int gh = h + spread * 2;
    draw9Slice(ren, texAAGlow, GLOW_SZ, GLOW_PAD + 14, gx, gy, gw, gh, spread + 10, R, G, B, A);
}

// Draw logo with subtle static dark drop-shadow (keeps logo crisp over bright/colorful backdrops, no flashing)
static void drawLogoWithShadow(SDL_Renderer* ren, SDL_Texture* texLogo, int x, int y, int targetH) {
    if (!texLogo) return;
    int lw = 1, lh = 1;
    SDL_QueryTexture(texLogo, nullptr, nullptr, &lw, &lh);
    int w = (lh > 0) ? (int)((float)lw * (float)targetH / (float)lh) : (targetH * 3);

    if (texLogoShadow) {
        int gw = 1, gh = 1;
        SDL_QueryTexture(texLogoShadow, nullptr, nullptr, &gw, &gh);
        float scaleX = (float)w / (float)std::max(1, gw - logoGlowPadX * 2);
        float scaleY = (float)targetH / (float)std::max(1, gh - logoGlowPadY * 2);
        int padX = (int)(logoGlowPadX * scaleX);
        int padY = (int)(logoGlowPadY * scaleY);
        SDL_Rect shdR = { x - padX, y - padY + 2, w + padX * 2, targetH + padY * 2 };
        SDL_SetTextureAlphaMod(texLogoShadow, 210);
        SDL_RenderCopy(ren, texLogoShadow, nullptr, &shdR);
        SDL_SetTextureAlphaMod(texLogoShadow, 255);
    }
    SDL_Rect dst = { x, y, w, targetH };
    SDL_RenderCopy(ren, texLogo, nullptr, &dst);
}

// Draw logo with TRUE silhouette drop-shadow glow (kept available if needed)
[[maybe_unused]] static void drawGlowingLogo(SDL_Renderer* ren, SDL_Texture* texLogo, int x, int y, int targetH, float pulse01) {
    if (!texLogo) return;
    int lw = 1, lh = 1;
    SDL_QueryTexture(texLogo, nullptr, nullptr, &lw, &lh);
    int w = (lh > 0) ? (int)((float)lw * (float)targetH / (float)lh) : (targetH * 3);

    if (texLogoGlow) {
        int gw = 1, gh = 1;
        SDL_QueryTexture(texLogoGlow, nullptr, nullptr, &gw, &gh);
        float scaleX = (float)w / (float)std::max(1, gw - logoGlowPadX * 2);
        float scaleY = (float)targetH / (float)std::max(1, gh - logoGlowPadY * 2);
        int padX = (int)(logoGlowPadX * scaleX);
        int padY = (int)(logoGlowPadY * scaleY);
        SDL_Rect glowR = { x - padX, y - padY, w + padX * 2, targetH + padY * 2 };
        Uint8 a = (Uint8)(125.0f + pulse01 * 115.0f);
        SDL_SetTextureAlphaMod(texLogoGlow, a);
        SDL_RenderCopy(ren, texLogoGlow, nullptr, &glowR);
        SDL_SetTextureAlphaMod(texLogoGlow, 255);
    }
    SDL_Rect dst = { x, y, w, targetH };
    SDL_RenderCopy(ren, texLogo, nullptr, &dst);
}

} // namespace UiGfx
