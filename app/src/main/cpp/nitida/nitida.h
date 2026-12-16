// Nitida: burst RAW pipeline (HDR+-style align & merge, then finishing).
// Portable C++17, no platform dependencies: used by the Android JNI bridge and by
// the desktop tuning tool (tools/desktop).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace nitida {

// Colour of each 2x2 CFA position: index = (y & 1) * 2 + (x & 1).
enum Color : int { R = 0, G = 1, B = 2 };

struct RawMeta {
    int width = 0, height = 0;          // raw mosaic size (even)
    int cfa[4] = {R, G, G, B};          // colour per 2x2 position
    float black[4] = {64, 64, 64, 64};  // black level per 2x2 position
    float white = 1023;                 // saturation level
    float wb[3] = {2, 1, 1.6f};         // white-balance multipliers R,G,B (G = 1)
    // camera RGB (after white balance) -> linear sRGB, row-major 3x3
    float ccm[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    // Lens shading gain map: lsH x lsW grid spanning the whole mosaic, 4 gains per
    // node, one per 2x2 position. Empty = no correction.
    int lsW = 0, lsH = 0;
    std::vector<float> ls;
    // Noise model on normalised signal x in [0,1]: variance = noiseS * x + noiseO.
    float noiseS = 2e-4f, noiseO = 1e-6f;
    float iso = 100, exposureS = 0.01f;
    // Exposure compensation applied at capture (EV, usually <= 0 to protect
    // highlights); finishing brightens the shadows back.
    float captureEv = 0;
};

struct Params {
    float wienerC = 8.0f;        // temporal merge strength (higher = more denoise, more ghosting risk)
    float spatialDenoise = 2.0f;  // post-merge spatial Wiener strength (0 = off)
    float shadowsBoost = 0.8f;    // local tone mapping strength (0 = global only)
    float contrast = 0.45f;       // global S-curve strength
    float saturation = 1.25f;
    float skinSaturation = 1.0f;  // saturation in skin hues (blended in by hue and chroma)
    float sharpen = 1.3f;         // unsharp mask amount (fine detail, radius ~1 px)
    float clarity = 0.5f;        // local contrast boost at mid scale (~20 px)
    // Daylight look (16 Dec 2026, tuned on a daylight room against the Nothing camera app). Each value is reached
    // at scene luminance >= 1 and blends to the night value above at <= 0.1 (evening interiors stay as tuned).
    float dayKey = 0.21f;         // exposure target (night 0.11)
    float dayMid = 0.58f;         // tone-mapping well-exposedness centre, gamma 2.2 (night 0.5)
    float dayHighlight = 0.55f;   // highlight-safe exposure puts p99.5 here (night 0.9)
    float dayShadows = 1.2f;      // replaces shadowsBoost
    float dayContrast = 0.35f;    // replaces contrast
    float dayGainCap = 1.0f;      // brightest pixel of a block may reach this linear luminance at most
    float dayKnee = 0.75f;        // linear luminance where the highlight shoulder starts (night: none)
    float chromaDenoise = 1.0f;   // chroma blur strength (scaled by ISO)
    bool verbose = false;
};

struct Frame {
    const uint16_t *data;  // width*height mosaic, row stride = rowStride (in pixels)
    int rowStride;
};

struct Output {
    int width = 0, height = 0;
    std::vector<uint8_t> rgb;  // interleaved RGB8
    int refIndex = 0;
    std::string log;           // timings and stats
};

// Zoom: region of the raw mosaic (pixel units, any sub-pixel origin) rendered at outW x outH
// by multi-frame super-resolution.
struct ZoomRequest {
    float cropX = 0, cropY = 0, cropW = 0, cropH = 0;
    int outW = 0, outH = 0;
};

// Full pipeline. frames[0..n) must share meta (same size/settings).
// Returns false and fills out.log on error.
// The "Style" setting: one strength for the whole look. 1 = as tuned; below softer (natural), above
// punchier. Scales the departure from neutral of saturation, contrast, clarity and sharpening.
inline void applyLook(Params &p, float look) {
    p.saturation = 1.0f + (p.saturation - 1.0f) * look;
    p.skinSaturation = 1.0f + (p.skinSaturation - 1.0f) * look;
    p.contrast *= look;
    p.dayContrast *= look;
    p.clarity *= look;
    p.sharpen *= look;
}

bool processBurst(const std::vector<Frame> &frames, const RawMeta &meta, const Params &params, Output &out);

// Zoomed variant (superres.cpp): same inputs plus the region to render.
bool processBurstZoom(const std::vector<Frame> &frames, const RawMeta &meta, const Params &params, const ZoomRequest &zoom,
                      Output &out);

}  // namespace nitida
