// Objective test of the zoom super-resolution: a sharp image (PPM, sRGB) is the ground
// truth at 2x; 8 Bayer mosaics at half resolution are simulated with random sub-pixel
// shifts and shot noise, then superResLinear() is compared with demosaic + bicubic 2x.
// Usage: nitida-synth truth.ppm [frames] [noise-scale] [seed]
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

#include "internal.h"
#include "nitida.h"

using namespace nitida;

static bool readPPM(const char *p, int &w, int &h, std::vector<float> &lin) {
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    int mx;
    if (fscanf(f, "P6 %d %d %d", &w, &h, &mx) != 3) return false;
    fgetc(f);
    std::vector<unsigned char> b((size_t)w * h * 3);
    if (fread(b.data(), 1, b.size(), f) != b.size()) return false;
    fclose(f);
    lin.resize(b.size());
    for (size_t i = 0; i < b.size(); ++i) {
        float v = b[i] / 255.f;
        lin[i] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    }
    return true;
}

// Bilinear sample of the truth (linear) at continuous coords (pixel centres at +0.5).
static float sampleT(const std::vector<float> &t, int w, int h, float x, float y, int c) {
    x -= 0.5f;
    y -= 0.5f;
    x = std::min(std::max(x, 0.f), w - 1.001f);
    y = std::min(std::max(y, 0.f), h - 1.001f);
    int x0 = (int)x, y0 = (int)y;
    float ax = x - x0, ay = y - y0;
    auto g = [&](int xx, int yy) { return t[((size_t)yy * w + xx) * 3 + c]; };
    return (g(x0, y0) * (1 - ax) + g(x0 + 1, y0) * ax) * (1 - ay) + (g(x0, y0 + 1) * (1 - ax) + g(x0 + 1, y0 + 1) * ax) * ay;
}

static double psnr(Rgb &a, const std::vector<float> &t, int w, int h, int border) {
    double se = 0;
    size_t n = 0;
    for (int y = border; y < h - border; ++y)
        for (int x = border; x < w - border; ++x)
            for (int c = 0; c < 3; ++c) {
                // compare in gamma space (perceptual)
                float A = std::pow(std::min(std::max(a.px(x, y)[c], 0.f), 1.f), 1 / 2.2f);
                float B = std::pow(t[((size_t)y * w + x) * 3 + c], 1 / 2.2f);
                se += (A - B) * (A - B);
                ++n;
            }
    return 10 * std::log10(1.0 / (se / n));
}

static void writePPM(const char *p, Rgb &a) {
    FILE *f = fopen(p, "wb");
    fprintf(f, "P6 %d %d 255\n", a.w, a.h);
    for (int y = 0; y < a.h; ++y)
        for (int x = 0; x < a.w; ++x)
            for (int c = 0; c < 3; ++c) {
                float v = std::pow(std::min(std::max(a.px(x, y)[c], 0.f), 1.f), 1 / 2.2f);
                fputc((int)(v * 255 + 0.5f), f);
            }
    fclose(f);
}

namespace nitida { extern float kSigmaG, kSigmaRB; extern bool kForceWeight; extern const std::vector<float> *kOracleShift; extern bool kUseAffine; extern float kSnapTol; }

int main(int argc, char **argv) {
    if (argc < 2) return 1;
    int TW, TH;
    std::vector<float> truth;
    if (!readPPM(argv[1], TW, TH, truth)) return 1;
    const int n = argc > 2 ? atoi(argv[2]) : 8;
    const float noiseScale = argc > 3 ? atof(argv[3]) : 1.0f;
    std::mt19937 rng(argc > 4 ? atoi(argv[4]) : 1);
    if (getenv("SG")) kSigmaG = atof(getenv("SG"));
    if (getenv("FORCEW")) kForceWeight = true;
    if (getenv("NOAFFINE")) kUseAffine = false;
    if (getenv("TOL")) kSnapTol = atof(getenv("TOL"));
    if (getenv("SRB")) kSigmaRB = atof(getenv("SRB"));
    const int W = (TW / 2) & ~1, H = (TH / 2) & ~1;
    const float dark = getenv("DARK") ? atof(getenv("DARK")) : 1.0f;
    RawMeta meta;
    meta.width = W;
    meta.height = H;
    const int cfa[4] = {G, B, R, G};  // GBRG like the Nothing Phone 2a
    for (int p = 0; p < 4; ++p) {
        meta.cfa[p] = cfa[p];
        meta.black[p] = 64;
    }
    meta.white = 1023;
    meta.wb[0] = meta.wb[1] = meta.wb[2] = 1;
    for (int i = 0; i < 9; ++i) meta.ccm[i] = (i % 4 == 0) ? 1 : 0;
    // Daylight-ish noise of the 2a at base ISO (normalised units).
    meta.noiseS = 3e-4f * noiseScale;
    meta.noiseO = 1e-6f * noiseScale;
    std::vector<std::vector<uint16_t>> store(n, std::vector<uint16_t>((size_t)W * H));
    std::vector<Frame> frames(n);
    const float amp = getenv("SHIFT") ? atof(getenv("SHIFT")) : 2.0f;  // hand-shake amplitude (raw px)
    std::uniform_real_distribution<float> U(-amp, amp);
    std::vector<float> offX(n), offY(n);
    std::normal_distribution<float> N(0, 1);
    for (int i = 0; i < n; ++i) {
        float ox = i ? U(rng) : 0, oy = i ? U(rng) : 0;  // raw px; frame i sees scene shifted by (ox, oy)
        offX[i] = ox;
        offY[i] = oy;
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                int p = (y & 1) * 2 + (x & 1);
                // Sensor pixel covers [x, x+1) raw = [2x, 2x+2) truth: box-average 2x2 (pixel aperture).
                float cx = 2 * (x + 0.5f + ox), cy = 2 * (y + 0.5f + oy);
                float v = 0;
                for (int j = 0; j < 2; ++j)
                    for (int k = 0; k < 2; ++k) v += sampleT(truth, TW, TH, cx - 0.5f + k, cy - 0.5f + j, cfa[p]);
                v *= 0.25f * dark;
                v += N(rng) * std::sqrt(meta.noiseS * v + meta.noiseO);
                float dn = 64 + v * (1023 - 64);
                store[i][(size_t)y * W + x] = (uint16_t)std::min(1023.f, std::max(0.f, std::round(dn)));
            }
        frames[i].data = store[i].data();
        frames[i].rowStride = W;
    }
    // Ground truth on the 2x grid of the reference: truth pixel (u, v) <-> raw (u/2, v/2).
    ZoomRequest zr;
    zr.cropX = 0;
    zr.cropY = 0;
    zr.cropW = W;
    zr.cropH = H;
    zr.outW = 2 * W;
    zr.outH = 2 * H;

    Output out;
    Rgb sr;
    double mw;
    RawMeta m2 = meta;
    if (getenv("UNDER")) {  // the HAL under-reports noise; calibration must find it
        m2.noiseS /= 4;
        m2.noiseO /= 30;
    }
    std::vector<float> oracle(2 * n);
    for (int i = 0; i < n; ++i) {
        oracle[2 * i] = -offX[i];
        oracle[2 * i + 1] = -offY[i];
    }
    if (getenv("ORACLE")) kOracleShift = &oracle;
    if (!superResLinear(frames, m2, zr, sr, out, mw)) {
        fprintf(stderr, "%s", out.log.c_str());
        printf("super-res refused (%s)\n", mw < 0 ? "too little motion" : "error");
        return 0;
    }
    fprintf(stderr, "%s", out.log.c_str());
    // Truth in the reference frame's coordinates (the output grid follows the reference).
    auto truthGrid = [&](int ref) {
        std::vector<float> t((size_t)zr.outW * zr.outH * 3);
        for (int y = 0; y < zr.outH; ++y)
            for (int x = 0; x < zr.outW; ++x)
                for (int c = 0; c < 3; ++c)
                    t[((size_t)y * zr.outW + x) * 3 + c] =
                        sampleT(truth, TW, TH, x + 0.5f + 2 * offX[ref], y + 0.5f + 2 * offY[ref], c);
        return t;
    };
    std::vector<float> t2 = truthGrid(out.refIndex), t0 = truthGrid(0);

    // Baseline: MHC demosaic of the reference + bicubic-ish (bilinear on 2x) upscale.
    ImgF M(W, H);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) M.at(x, y) = (frames[0].data[(size_t)y * W + x] - 64) / 959.f;
    Rgb dm;
    demosaicMHC(M, meta, dm);
    auto upscale = [&](Rgb &dm) {
        Rgb up(zr.outW, zr.outH);
    auto cub = [](float t, float a, float b, float c, float d) {
            return b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
        };
        for (int y = 0; y < zr.outH; ++y)
            for (int x = 0; x < zr.outW; ++x) {
                float sx = (x + 0.5f) / 2 - 0.5f, sy = (y + 0.5f) / 2 - 0.5f;
                int x0 = (int)std::floor(sx), y0 = (int)std::floor(sy);
                float fx = sx - x0, fy = sy - y0;
                for (int c = 0; c < 3; ++c) {
                    float r[4];
                    for (int j = 0; j < 4; ++j) {
                        int yy = std::min(std::max(y0 - 1 + j, 0), H - 1);
                        float q[4];
                        for (int i = 0; i < 4; ++i) q[i] = dm.px(std::min(std::max(x0 - 1 + i, 0), W - 1), yy)[c];
                        r[j] = cub(fx, q[0], q[1], q[2], q[3]);
                    }
                    up.px(x, y)[c] = cub(fy, r[0], r[1], r[2], r[3]);
                }
            }
        return up;
    };
    Rgb up = upscale(dm);
    // Second baseline: the 1x Wiener merge (what Nitida does without zoom) + demosaic + bicubic.
    ImgF planes[4];
    int mref = 0;
    std::string mlog;
    RawMeta m3 = meta;
    float nS = m3.noiseS, nO = m3.noiseO;
    Params prm;
    alignAndMerge(frames, m3, prm, planes, mref, mlog, nS, nO);
    ImgF MM(W, H);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) MM.at(x, y) = planes[(y & 1) * 2 + (x & 1)].at(x >> 1, y >> 1);
    Rgb mdm;
    demosaicMHC(MM, meta, mdm);
    Rgb mup = upscale(mdm);
    std::vector<float> tm = truthGrid(mref);
    for (Rgb *im : {&sr, &up, &mup})
        for (float &v : im->d) v /= dark;
    const int border = 16;
    printf("PSNR demosaic+bicubic %.2f dB | merge+bicubic %.2f dB | super-res %.2f dB  (frames %d, noise x%.1f, dark %.2f, sigmaG %.2f)\n",
           psnr(up, t0, zr.outW, zr.outH, border), psnr(mup, tm, zr.outW, zr.outH, border),
           psnr(sr, t2, zr.outW, zr.outH, border), n, noiseScale, dark, kSigmaG);
    writePPM("synth_bicubic.ppm", up);
    writePPM("synth_sr.ppm", sr);
    return 0;
}
