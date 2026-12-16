// Internal image types shared by the pipeline stages.
#pragma once
#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

#include "nitida.h"

namespace nitida {

struct ImgF {
    int w = 0, h = 0;
    std::vector<float> d;
    ImgF() = default;
    ImgF(int w_, int h_, float v = 0) : w(w_), h(h_), d((size_t)w_ * h_, v) {}
    float &at(int x, int y) { return d[(size_t)y * w + x]; }
    float at(int x, int y) const { return d[(size_t)y * w + x]; }
    float clamped(int x, int y) const {
        x = std::min(std::max(x, 0), w - 1);
        y = std::min(std::max(y, 0), h - 1);
        return d[(size_t)y * w + x];
    }
    float *row(int y) { return d.data() + (size_t)y * w; }
    const float *row(int y) const { return d.data() + (size_t)y * w; }
};

struct Rgb {
    int w = 0, h = 0;
    std::vector<float> d;  // interleaved
    Rgb() = default;
    Rgb(int w_, int h_) : w(w_), h(h_), d((size_t)w_ * h_ * 3, 0.f) {}
    float *px(int x, int y) { return d.data() + ((size_t)y * w + x) * 3; }
};

struct Timer {
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    double ms() const {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
};

inline void logf(std::string &log, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
inline void logf(std::string &log, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    log += buf;
    log += '\n';
}

// Align + merge: returns the merged mosaic, normalised (black = 0, white = 1),
// as 4 planes (one per 2x2 CFA position), each (width/2) x (height/2).
bool alignAndMerge(const std::vector<Frame> &frames, const RawMeta &meta, const Params &params,
                   ImgF planes[4], int &refIndex, std::string &log, float &noiseS, float &noiseO);

// Malvar-He-Cutler demosaic of a (white-balanced) mosaic; meta.cfa gives the CFA phase of M.
void demosaicMHC(const ImgF &M, const RawMeta &meta, Rgb &out);

// Develop white-balanced, shading-corrected camera RGB (linear) into an 8-bit sRGB image.
// Super-resolution splat only (linear, white-balanced camera RGB at zr.outW x zr.outH).
// meta's noise model is updated by the per-burst calibration; meanWeight = effective frames.
// Returns false with meanWeight < 0 when the frames barely moved (no sub-pixel diversity).
struct ZoomRequest;
bool superResLinear(const std::vector<Frame> &frames, RawMeta &meta, const ZoomRequest &zr, Rgb &rgb, Output &out,
                    double &meanWeight);

// Exposure statistics of the full scene (linear sRGB luminance at 1/8 scale).
struct SceneStats {
    float key, p995;
};
void finishRgb(Rgb &rgb, const RawMeta &meta, const Params &params, int effectiveFrames, Output &out,
               const SceneStats *scene = nullptr, float scale = 1.0f);

// Develop the merged planes into an 8-bit sRGB image.
void finish(ImgF planes[4], const RawMeta &meta, const Params &params, int effectiveFrames, Output &out);

}  // namespace nitida
