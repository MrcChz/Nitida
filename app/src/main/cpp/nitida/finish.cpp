// Finishing: merged CFA planes -> 8-bit sRGB.
// Order: white balance + highlight clip, lens shading, demosaic (Malvar-He-Cutler),
// colour matrix, local tone mapping (exposure fusion of synthetic exposures,
// computed at low resolution and applied as a smooth gain map), highlight
// roll-off, sRGB gamma + S-curve + saturation, chroma denoise, luma sharpening.
#include <cmath>

#include "align.h"
#include "internal.h"
#include "parallel.h"

namespace nitida {
namespace {

inline float clampf(float v, float lo, float hi) { return std::min(std::max(v, lo), hi); }

float lensGain(const RawMeta &m, int p, float x, float y) {
    if (m.lsW < 2 || m.lsH < 2 || m.ls.size() < (size_t)m.lsW * m.lsH * 4) return 1.0f;
    float gx = x / (m.width - 1) * (m.lsW - 1), gy = y / (m.height - 1) * (m.lsH - 1);
    int x0 = std::min((int)gx, m.lsW - 2), y0 = std::min((int)gy, m.lsH - 2);
    float fx = gx - x0, fy = gy - y0;
    auto g = [&](int xx, int yy) { return m.ls[((size_t)yy * m.lsW + xx) * 4 + p]; };
    return (g(x0, y0) * (1 - fx) + g(x0 + 1, y0) * fx) * (1 - fy) + (g(x0, y0 + 1) * (1 - fx) + g(x0 + 1, y0 + 1) * fx) * fy;
}

// Mirror that preserves CFA parity.
inline int mir(int v, int n) {
    if (v < 0) return -v;
    if (v >= n) return 2 * n - 2 - v;
    return v;
}

}  // namespace

void demosaicMHC(const ImgF &M, const RawMeta &meta, Rgb &out) {
    const int W = M.w, H = M.h;
    out = Rgb(W, H);
    parallelFor(0, H, [&](int y) {
        auto at = [&](int xx, int yy) { return M.at(mir(xx, W), mir(yy, H)); };
        for (int x = 0; x < W; ++x) {
            const int p = (y & 1) * 2 + (x & 1);
            const int col = meta.cfa[p];
            const float c = M.at(x, y);
            float *o = out.px(x, y);
            if (col == G) {
                // Colour of the horizontal neighbours decides which kernel is "row".
                const int hcol = meta.cfa[(y & 1) * 2 + (1 - (x & 1))];
                float diag = at(x - 1, y - 1) + at(x + 1, y - 1) + at(x - 1, y + 1) + at(x + 1, y + 1);
                float hRow = (5 * c + 4 * (at(x - 1, y) + at(x + 1, y)) - diag - (at(x - 2, y) + at(x + 2, y)) +
                              0.5f * (at(x, y - 2) + at(x, y + 2))) / 8;
                float vCol = (5 * c + 4 * (at(x, y - 1) + at(x, y + 1)) - diag - (at(x, y - 2) + at(x, y + 2)) +
                              0.5f * (at(x - 2, y) + at(x + 2, y))) / 8;
                o[1] = c;
                if (hcol == R) {
                    o[0] = hRow;
                    o[2] = vCol;
                } else {
                    o[2] = hRow;
                    o[0] = vCol;
                }
            } else {
                float cross = at(x - 1, y) + at(x + 1, y) + at(x, y - 1) + at(x, y + 1);
                float far = at(x - 2, y) + at(x + 2, y) + at(x, y - 2) + at(x, y + 2);
                float g = (4 * c + 2 * cross - far) / 8;
                float diag = at(x - 1, y - 1) + at(x + 1, y - 1) + at(x - 1, y + 1) + at(x + 1, y + 1);
                float other = (6 * c + 2 * diag - 1.5f * far) / 8;
                o[1] = g;
                if (col == R) {
                    o[0] = c;
                    o[2] = other;
                } else {
                    o[2] = c;
                    o[0] = other;
                }
            }
        }
    });
}

namespace {

// --- small pyramid toolkit for exposure fusion (low resolution only) ---
ImgF pyrDown(const ImgF &s) {
    // 5-tap binomial blur then decimate.
    const float k[5] = {1 / 16.f, 4 / 16.f, 6 / 16.f, 4 / 16.f, 1 / 16.f};
    ImgF tmp(s.w, s.h);
    for (int y = 0; y < s.h; ++y)
        for (int x = 0; x < s.w; ++x) {
            float a = 0;
            for (int i = -2; i <= 2; ++i) a += k[i + 2] * s.clamped(x + i, y);
            tmp.at(x, y) = a;
        }
    ImgF o((s.w + 1) / 2, (s.h + 1) / 2);
    for (int y = 0; y < o.h; ++y)
        for (int x = 0; x < o.w; ++x) {
            float a = 0;
            for (int j = -2; j <= 2; ++j) a += k[j + 2] * tmp.clamped(2 * x, 2 * y + j);
            o.at(x, y) = a;
        }
    return o;
}

ImgF pyrUp(const ImgF &s, int w, int h) {
    ImgF o(w, h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float fx = (x - 0.5f) * 0.5f, fy = (y - 0.5f) * 0.5f;
            fx = clampf(fx, 0, s.w - 1.f);
            fy = clampf(fy, 0, s.h - 1.f);
            int x0 = std::min((int)fx, s.w - 1), y0 = std::min((int)fy, s.h - 1);
            int x1 = std::min(x0 + 1, s.w - 1), y1 = std::min(y0 + 1, s.h - 1);
            float ax = fx - x0, ay = fy - y0;
            o.at(x, y) = (s.at(x0, y0) * (1 - ax) + s.at(x1, y0) * ax) * (1 - ay) +
                         (s.at(x0, y1) * (1 - ax) + s.at(x1, y1) * ax) * ay;
        }
    return o;
}

// Mertens exposure fusion of gamma-encoded luma images.
ImgF fuse(const std::vector<ImgF> &imgs, float sigma, float center) {
    const int K = (int)imgs.size();
    const int W = imgs[0].w, H = imgs[0].h;
    std::vector<ImgF> wts(K, ImgF(W, H));
    for (int i = 0; i < W * H; ++i) {
        float sum = 1e-12f;
        for (int k = 0; k < K; ++k) {
            float v = imgs[k].d[i] - center;
            float w = std::exp(-v * v / (2 * sigma * sigma)) + 1e-6f;
            wts[k].d[i] = w;
            sum += w;
        }
        for (int k = 0; k < K; ++k) wts[k].d[i] /= sum;
    }
    int levels = 1;
    for (int m = std::min(W, H); m > 16 && levels < 9; m /= 2) ++levels;
    std::vector<ImgF> result;  // Laplacian pyramid of the result
    for (int k = 0; k < K; ++k) {
        std::vector<ImgF> gI{imgs[k]}, gW{wts[k]};
        for (int l = 1; l < levels; ++l) {
            gI.push_back(pyrDown(gI.back()));
            gW.push_back(pyrDown(gW.back()));
        }
        for (int l = 0; l < levels; ++l) {
            ImgF lap = gI[l];
            if (l + 1 < levels) {
                ImgF up = pyrUp(gI[l + 1], lap.w, lap.h);
                for (size_t i = 0; i < lap.d.size(); ++i) lap.d[i] -= up.d[i];
            }
            if (k == 0) result.push_back(ImgF(lap.w, lap.h));
            for (size_t i = 0; i < lap.d.size(); ++i) result[l].d[i] += lap.d[i] * gW[l].d[i];
        }
    }
    ImgF acc = result[levels - 1];
    for (int l = levels - 2; l >= 0; --l) {
        ImgF up = pyrUp(acc, result[l].w, result[l].h);
        for (size_t i = 0; i < up.d.size(); ++i) up.d[i] += result[l].d[i];
        acc = std::move(up);
    }
    return acc;
}

inline float srgbEnc(float v) {
    v = clampf(v, 0, 1);
    return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f;
}

// Separable box blur, radius r, in place. Both passes run along memory: the vertical one works on
// strips of columns, each copied out once, with one running sum per column (a column-by-column walk
// touched a new cache line at every pixel and was most of the finishing time on the phone).
void boxBlur(ImgF &img, int r) {
    if (r <= 0) return;
    const int W = img.w, H = img.h;
    const float inv = 1.0f / (2 * r + 1);
    parallelFor(0, H, [&](int y) {
        std::vector<float> line(img.row(y), img.row(y) + W);
        float *o = img.row(y);
        float acc = 0;
        for (int i = -r; i <= r; ++i) acc += line[mir(i, W)];
        for (int x = 0; x < W; ++x) {
            o[x] = acc * inv;
            acc += line[mir(x + r + 1, W)] - line[mir(x - r, W)];
        }
    });
    constexpr int kStrip = 64;
    parallelFor(0, (W + kStrip - 1) / kStrip, [&](int s) {
        const int x0 = s * kStrip, sw = std::min(W, x0 + kStrip) - x0;
        std::vector<float> src((size_t)H * kStrip);
        for (int y = 0; y < H; ++y) std::copy(img.row(y) + x0, img.row(y) + x0 + sw, &src[(size_t)y * kStrip]);
        float acc[kStrip] = {0};
        for (int i = -r; i <= r; ++i) {
            const float *a = &src[(size_t)mir(i, H) * kStrip];
            for (int k = 0; k < sw; ++k) acc[k] += a[k];
        }
        for (int y = 0; y < H; ++y) {
            float *o = img.row(y) + x0;
            const float *add = &src[(size_t)mir(y + r + 1, H) * kStrip];
            const float *sub = &src[(size_t)mir(y - r, H) * kStrip];
            for (int k = 0; k < sw; ++k) {
                o[k] = acc[k] * inv;
                acc[k] += add[k] - sub[k];
            }
        }
    });
}

void gaussianish(ImgF &img, float sigma) {
    if (sigma < 0.5f) return;
    // Three box passes of radius r give variance r * (r + 1).
    int r = std::max(1, (int)std::lround(sigma - 0.5f));
    for (int i = 0; i < 3; ++i) boxBlur(img, r);
}

// Row y of `s` (an image downsampled by f with box averaging) brought back to full resolution W
// by bilinear interpolation between block centres.
void upsampleRow(const ImgF &s, int f, int y, int W, float *out) {
    float fy = clampf((y + 0.5f) / f - 0.5f, 0.0f, s.h - 1.0f);
    int y0 = std::min((int)fy, s.h - 1), y1 = std::min(y0 + 1, s.h - 1);
    float ay = fy - y0;
    const float *r0 = s.row(y0), *r1 = s.row(y1);
    for (int x = 0; x < W; ++x) {
        float fx = clampf((x + 0.5f) / f - 0.5f, 0.0f, s.w - 1.0f);
        int x0 = std::min((int)fx, s.w - 1), x1 = std::min(x0 + 1, s.w - 1);
        float ax = fx - x0;
        float a = r0[x0] + (r0[x1] - r0[x0]) * ax, b = r1[x0] + (r1[x1] - r1[x0]) * ax;
        out[x] = a + (b - a) * ay;
    }
}

}  // namespace

void finish(ImgF planes[4], const RawMeta &meta, const Params &params, int effectiveFrames, Output &out) {
    Timer t;
    const int W = meta.width, H = meta.height;
    const int w2 = W / 2;

    // 0. Hot / stuck pixels survive the merge (same in every frame): a sample far above
    //    all 8 same-colour neighbours is replaced by their median.
    {
        const int h2 = H / 2;
        for (int p = 0; p < 4; ++p) {
            ImgF &pl = planes[p];
            ImgF src = pl;
            int fixed = 0;
            std::vector<int> fixedRow(h2, 0);
            parallelFor(1, h2 - 1, [&](int y) {
                float nb[8];
                for (int x = 1; x < w2 - 1; ++x) {
                    float v = src.at(x, y), mx = -1e9f;
                    int k = 0;
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx) {
                            if (!dx && !dy) continue;
                            nb[k] = src.at(x + dx, y + dy);
                            mx = std::max(mx, nb[k]);
                            ++k;
                        }
                    float sigma = std::sqrt(meta.noiseS * std::max(mx, 0.f) + meta.noiseO);
                    if (v > mx * 1.5f + 6.0f * sigma) {
                        std::nth_element(nb, nb + 4, nb + 8);
                        pl.at(x, y) = nb[4];
                        ++fixedRow[y];
                    }
                }
            });
            for (int f : fixedRow) fixed += f;
            if (p == 0) logf(out.log, "hot pixels fixed (plane 0): %d", fixed);
        }
    }

    // 1. Mosaic with WB, highlight clip (all channels saturate at 1 after WB), lens shading.
    ImgF M(W, H);
    parallelFor(0, H, [&](int y) {
        for (int x = 0; x < W; ++x) {
            int p = (y & 1) * 2 + (x & 1);
            float v = planes[p].at(x >> 1, y >> 1) * meta.wb[meta.cfa[p]];
            v = std::min(v, 1.0f);
            M.at(x, y) = v * lensGain(meta, p, (float)x, (float)y);
        }
    });
    (void)w2;
    for (int p = 0; p < 4; ++p) planes[p] = ImgF();

    // 2. Demosaic.
    Rgb rgb;
    demosaicMHC(M, meta, rgb);
    M = ImgF();
    logf(out.log, "demosaic (%.0f ms)", t.ms());
    finishRgb(rgb, meta, params, effectiveFrames, out);
}

void finishRgb(Rgb &rgb, const RawMeta &meta, const Params &params, int effectiveFrames, Output &out,
               const SceneStats *scene, float scale) {
    Timer t;
    const int W = rgb.w, H = rgb.h;

    // 3. Colour matrix to linear sRGB.
    const float *c = meta.ccm;
    parallelFor(0, H, [&](int y) {
        for (int x = 0; x < W; ++x) {
            float *o = rgb.px(x, y);
            float r = o[0], g = o[1], b = o[2];
            o[0] = std::max(0.f, c[0] * r + c[1] * g + c[2] * b);
            o[1] = std::max(0.f, c[3] * r + c[4] * g + c[5] * b);
            o[2] = std::max(0.f, c[6] * r + c[7] * g + c[8] * b);
        }
    });

    // 4. Local tone mapping at 1/8 resolution -> smooth gain map.
    const int S = 8;
    const int sw = W / S, sh = H / S;
    ImgF ySmall(sw, sh), yMax(sw, sh);  // block mean and block max of luminance
    parallelFor(0, sh, [&](int y) {
        for (int x = 0; x < sw; ++x) {
            float acc = 0, mx = 0;
            for (int j = 0; j < S; ++j)
                for (int i = 0; i < S; ++i) {
                    const float *o = rgb.px(x * S + i, y * S + j);
                    const float l = 0.2126f * o[0] + 0.7152f * o[1] + 0.0722f * o[2];
                    acc += l;
                    mx = std::max(mx, l);
                }
            ySmall.at(x, y) = acc / (S * S);
            yMax.at(x, y) = mx;
        }
    });
    // Base gain: undo capture under-exposure (captureEv also carries the ISP's post-RAW boost).
    float gB = std::pow(2.0f, -meta.captureEv);
    std::vector<float> sorted(ySmall.d);
    std::sort(sorted.begin(), sorted.end());
    float p995 = std::max(1e-4f, sorted[(size_t)(sorted.size() * 0.995)]);
    const float pMed = std::max(1e-5f, sorted[sorted.size() / 2]);
    // Auto exposure on the merged image: bring the log-average luminance to a target.
    // Dark scenes get progressively less than the full correction so night still looks like night.
    double logSum = 0;
    for (float v : ySmall.d) logSum += std::log(std::max(v, 1e-6f));
    float key = (float)std::exp(logSum / ySmall.d.size());
    if (scene) {  // zoom: expose for the whole scene, not the crop, so 1x and 2x match
        key = scene->key;
        p995 = scene->p995;
    }
    // Exposure target: 0.11 (tuned on evening interiors) up to scene luminance 0.1, then towards dayKey at 1.0.
    // Scene luminance = key * 100 / (ISO * t): independent of how the AE set the burst (evening lit room ~0.1,
    // daylight room with window ~1.4, dim rooms ~0.003; measured 15-16 Dec 2026).
    const float sceneLum = key * 100.0f / std::max(meta.iso * meta.exposureS, 1e-6f);
    const float dayT = clampf(std::log10(std::max(sceneLum, 1e-6f) / 0.1f), 0.0f, 1.0f);
    const float targetKey = 0.11f + dayT * (params.dayKey - 0.11f);
    float need = targetKey / std::max(key * gB, 1e-6f);
    if (need > 4.0f) need = 4.0f * std::pow(need / 4.0f, 0.6f);
    need = clampf(need, 1.0f, 48.0f);
    gB *= need;
    const float hlKey = 0.9f + dayT * (params.dayHighlight - 0.9f);
    const float shadowsBoost = params.shadowsBoost + dayT * (params.dayShadows - params.shadowsBoost);
    const float gS = std::min(gB, hlKey / p995);                        // highlight-safe
    const float gL = gB * std::pow(2.0f, 1.2f * shadowsBoost);  // shadows
    logf(out.log, "scene lum=%.3f day=%.2f target=%.3f", sceneLum, dayT, targetKey);
    logf(out.log, "tone: key=%.4f p99.5=%.3f median=%.4f auto=%.2f gB=%.2f gS=%.2f gL=%.2f", key, p995, pMed, need, gB, gS,
         gL);
    const float invG = 1 / 2.2f;
    std::vector<ImgF> exps;
    for (float g : {gS, gB, gL}) {
        ImgF e(sw, sh);
        for (size_t i = 0; i < e.d.size(); ++i) e.d[i] = std::pow(clampf(ySmall.d[i] * g, 0, 1), invG);
        exps.push_back(std::move(e));
    }
    // Well-exposedness centre (gamma 2.2): mid-grey at night, brighter in daylight so light walls stay light.
    const float fuseMid = 0.5f + dayT * (params.dayMid - 0.5f);
    ImgF fused = fuse(exps, 0.22f, fuseMid);
    ImgF gain(sw, sh);
    for (size_t i = 0; i < gain.d.size(); ++i) {
        float yl = std::pow(clampf(fused.d[i], 0, 1), 2.2f);
        gain.d[i] = clampf(yl / std::max(ySmall.d[i], 1e-5f), 0.05f, 64.0f);
    }
    // Smooth in log domain to avoid blocky transitions, then upsample bilinearly.
    for (auto &v : gain.d) v = std::log(v);
    gaussianish(gain, 1.5f);
    for (auto &v : gain.d) v = std::exp(v);
    // Daylight cap: no block may push its brightest pixels past dayGainCap. Exposure fusion works on wide areas, so
    // an overcast sky surrounded by dark trees received ~3x gain and went white (16 Dec 2026). Max over 3x3 blocks
    // covers the bilinear upsampling; blended in log domain by dayT so night output is unchanged.
    if (dayT > 0) {
        for (int y = 0; y < sh; ++y)
            for (int x = 0; x < sw; ++x) {
                float mx = 1e-5f;
                for (int j = -1; j <= 1; ++j)
                    for (int i = -1; i <= 1; ++i)
                        mx = std::max(mx, yMax.at(std::clamp(x + i, 0, sw - 1), std::clamp(y + j, 0, sh - 1)));
                float &g = gain.at(x, y);
                const float gc = std::min(g, params.dayGainCap / mx);
                g = std::exp((1 - dayT) * std::log(g) + dayT * std::log(gc));
            }
    }
    logf(out.log, "tonemap (%.0f ms)", t.ms());

    // 5. Apply gain, roll off highlights, encode sRGB, S-curve, saturation.
    const float knee = 1.0f + dayT * (params.dayKnee - 1.0f);  // 1 = no shoulder (night, as tuned)
    const float contrast = params.contrast + dayT * (params.dayContrast - params.contrast), sat = params.saturation;
    parallelFor(0, H, [&](int y) {
        float gy = clampf((y + 0.5f) / S - 0.5f, 0, sh - 1.f);
        int y0 = std::min((int)gy, sh - 1), y1 = std::min(y0 + 1, sh - 1);
        float ay = gy - y0;
        for (int x = 0; x < W; ++x) {
            float gx = clampf((x + 0.5f) / S - 0.5f, 0, sw - 1.f);
            int x0 = std::min((int)gx, sw - 1), x1 = std::min(x0 + 1, sw - 1);
            float ax = gx - x0;
            float g = (gain.at(x0, y0) * (1 - ax) + gain.at(x1, y0) * ax) * (1 - ay) +
                      (gain.at(x0, y1) * (1 - ax) + gain.at(x1, y1) * ax) * ay;
            float *o = rgb.px(x, y);
            float r = o[0] * g, gg = o[1] * g, b = o[2] * g;
            float Y = 0.2126f * r + 0.7152f * gg + 0.0722f * b;
            // Daylight highlight shoulder: above `knee` luminance is compressed smoothly towards 1 instead of being
            // cut. The 1/8-res gain map lends the gain of dark foliage to the sky between branches; without this an
            // overcast sky went 10% clipped (16 Dec 2026, trees against the sky).
            if (knee < 1.0f && Y > knee) {
                const float Yn = knee + (1.0f - knee) * (1.0f - std::exp(-(Y - knee) / (1.0f - knee)));
                const float k = Yn / Y;
                r *= k; gg *= k; b *= k; Y = Yn;
            }
            float m = std::max(r, std::max(gg, b));
            if (m > 1.0f) {
                if (Y >= 1.0f) {
                    r = gg = b = 1.0f;
                } else {
                    float k = (1.0f - Y) / (m - Y);
                    r = Y + (r - Y) * k;
                    gg = Y + (gg - Y) * k;
                    b = Y + (b - Y) * k;
                }
            }
            float e[3] = {srgbEnc(r), srgbEnc(gg), srgbEnc(b)};
            for (float &v : e) {
                float s = v * v * (3 - 2 * v);
                v = (1 - contrast) * v + contrast * s;
            }
            float ye = 0.299f * e[0] + 0.587f * e[1] + 0.114f * e[2];
            // Skin tones: hue ~15-45 deg (R > G > B) with moderate chroma get less of the saturation boost,
            // otherwise faces go orange-red (16 Dec 2026, against the Nothing app on a face).
            float pxSat = sat;
            if (e[0] > e[1] && e[1] > e[2] && e[0] > 0.08f) {
                const float hue = 60.0f * (e[1] - e[2]) / (e[0] - e[2]);
                const float chroma = (e[0] - e[2]) / e[0];
                const float hw = clampf(1.0f - std::fabs(hue - 28.0f) / 20.0f, 0.0f, 1.0f);
                const float cw = clampf((chroma - 0.08f) / 0.12f, 0.0f, 1.0f) * clampf((0.75f - chroma) / 0.15f, 0.0f, 1.0f);
                const float w = hw * hw * (3 - 2 * hw) * cw;
                pxSat = sat + w * (params.skinSaturation - sat);
            }
            for (int k = 0; k < 3; ++k) o[k] = clampf(ye + (e[k] - ye) * pxSat, 0, 1);
        }
    });
    logf(out.log, "tone apply (%.0f ms)", t.ms());

    // 6. YCbCr: chroma denoise (scaled with ISO and frames merged) + luma sharpening.
    // Chroma is denoised at half resolution (4:2:0, like JPEG): the blur is wider than a pixel
    // anyway, and it halves the finishing time spent on Cb/Cr.
    ImgF Yp(W, H), Cb(W / 2, H / 2), Cr(W / 2, H / 2);
    parallelFor(0, H, [&](int y) {
        float *yr = Yp.row(y);
        for (int x = 0; x < W; ++x) {
            const float *o = rgb.px(x, y);
            yr[x] = 0.299f * o[0] + 0.587f * o[1] + 0.114f * o[2];
        }
    });
    parallelFor(0, H / 2, [&](int y) {
        for (int x = 0; x < W / 2; ++x) {
            float r = 0, g = 0, b = 0;
            for (int j = 0; j < 2; ++j)
                for (int i = 0; i < 2; ++i) {
                    const float *o = rgb.px(2 * x + i, 2 * y + j);
                    r += o[0];
                    g += o[1];
                    b += o[2];
                }
            r *= 0.25f;
            g *= 0.25f;
            b *= 0.25f;
            float Y = 0.299f * r + 0.587f * g + 0.114f * b;
            Cb.at(x, y) = (b - Y) * 0.564f;
            Cr.at(x, y) = (r - Y) * 0.713f;
        }
    });
    rgb = Rgb();
    // Residual relative noise of the merged image at the scene's average level
    // (~0.02 in good light, ~0.3+ in near darkness): drives detail vs. denoise.
    const float relNoise = std::sqrt((meta.noiseS * key + meta.noiseO) / std::max(1, effectiveFrames)) / std::max(key, 1e-5f);
    const float detail = clampf(1.0f - (relNoise - 0.03f) / 0.15f, 0.0f, 1.0f);
    // Filter radii are in sensor pixels: an image rendered at `scale` x needs them scaled.
    const float chromaSigma = scale * params.chromaDenoise * (1.5f + 30.0f * relNoise);
    gaussianish(Cb, chromaSigma * 0.5f);
    gaussianish(Cr, chromaSigma * 0.5f);
    // Daylight: clarity and sharpening may not brighten pixels already close to white (white halos and a clipped
    // sky between branches, 16 Dec 2026). Darkening is untouched, so edges keep their bite. Night: unchanged.
    auto headroom = [&](float yv) { return 1.0f - dayT * (1.0f - clampf((0.97f - yv) / 0.17f, 0.0f, 1.0f)); };
    if (params.clarity > 0) {
        // Mid-scale local contrast, compressed for large differences so edges don't halo.
        // The 20 px blur is computed at quarter resolution and interpolated back: same result, a fraction of the time.
        ImgF wide = detail::downsample(Yp, 4);
        gaussianish(wide, 20.0f * scale / 4.0f);
        const float k = params.clarity * (0.3f + 0.7f * detail);
        parallelFor(0, H, [&](int y) {
            float *yr = Yp.row(y);
            std::vector<float> wrow(W);
            upsampleRow(wide, 4, y, W, wrow.data());
            const float *wr = wrow.data();
            for (int x = 0; x < W; ++x) {
                float d = yr[x] - wr[x];
                float c = k * d / (1.0f + 4.0f * std::fabs(d));
                if (c > 0) c *= headroom(yr[x]);
                yr[x] += c;
            }
        });
    }
    {
        ImgF blur = Yp;
        gaussianish(blur, 1.2f * scale);
        // Less sharpening when the result is still noisy.
        const float amount = params.sharpen * detail;
        const float core = 0.002f + 0.05f * relNoise;  // ignore tiny (noise) differences
        parallelFor(0, H, [&](int y) {
            float *yr = Yp.row(y);
            const float *br = blur.row(y);
            for (int x = 0; x < W; ++x) {
                float d = yr[x] - br[x];
                float ad = std::fabs(d);
                d = ad <= core ? 0 : (d > 0 ? d - core : d + core);
                if (d > 0) d *= headroom(yr[x]);
                yr[x] += amount * d;
            }
        });
    }
    logf(out.log, "relNoise %.3f detail %.2f chroma sigma %.1f (%.0f ms)", relNoise, detail, chromaSigma, t.ms());

    out.width = W;
    out.height = H;
    out.rgb.assign((size_t)W * H * 3, 0);
    parallelFor(0, H, [&](int y) {
        uint8_t *o = out.rgb.data() + (size_t)y * W * 3;
        std::vector<float> cbRow(W), crRow(W);
        upsampleRow(Cb, 2, y, W, cbRow.data());
        upsampleRow(Cr, 2, y, W, crRow.data());
        for (int x = 0; x < W; ++x) {
            float Y = Yp.at(x, y), cb = cbRow[x] / 0.564f, cr = crRow[x] / 0.713f;
            float r = Y + cr, b = Y + cb;
            float g = (Y - 0.299f * r - 0.114f * b) / 0.587f;
            o[3 * x] = (uint8_t)std::lround(clampf(r, 0, 1) * 255);
            o[3 * x + 1] = (uint8_t)std::lround(clampf(g, 0, 1) * 255);
            o[3 * x + 2] = (uint8_t)std::lround(clampf(b, 0, 1) * 255);
        }
    });
    logf(out.log, "finish done (%.0f ms)", t.ms());
}

}  // namespace nitida
