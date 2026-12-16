// Burst alignment shared by the merge (align_merge.cpp) and the zoom super-resolution
// (superres.cpp): gray pyramid, coarse-to-fine tile search, per-burst noise calibration.
#include "align.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "parallel.h"

namespace nitida {
namespace detail {




// Half-resolution gray: average of the 4 normalised samples of each 2x2 block.
ImgF grayOf(const Frame &f, const RawMeta &m, const Norm &n) {
    int w2 = m.width / 2, h2 = m.height / 2;
    ImgF g(w2, h2);
    parallelFor(0, h2, [&](int y) {
        const uint16_t *r0 = f.data + (size_t)(2 * y) * f.rowStride;
        const uint16_t *r1 = r0 + f.rowStride;
        float *o = g.row(y);
        for (int x = 0; x < w2; ++x) {
            float v = (r0[2 * x] - n.black[0]) * n.inv[0] + (r0[2 * x + 1] - n.black[1]) * n.inv[1] +
                      (r1[2 * x] - n.black[2]) * n.inv[2] + (r1[2 * x + 1] - n.black[3]) * n.inv[3];
            o[x] = 0.25f * v;
        }
    });
    return g;
}

ImgF downsample(const ImgF &src, int f) {
    ImgF o(src.w / f, src.h / f);
    const float s = 1.0f / (f * f);
    parallelFor(0, o.h, [&](int y) {
        for (int x = 0; x < o.w; ++x) {
            float acc = 0;
            for (int j = 0; j < f; ++j) {
                const float *r = src.row(y * f + j) + x * f;
                for (int i = 0; i < f; ++i) acc += r[i];
            }
            o.at(x, y) = acc * s;
        }
    });
    return o;
}


static const int kFactors[] = {1, 2, 4, 4};  // downsample factor between level i-1 and i
static const int kHalfTile[] = {8, 8, 4, 4};
static const int kRadius[] = {1, 4, 4, 4};
static const int kLevels = 4;

Pyramid buildPyramid(ImgF gray) {
    Pyramid p;
    p.lv.push_back(std::move(gray));
    for (int l = 1; l < kLevels; ++l) p.lv.push_back(downsample(p.lv.back(), kFactors[l]));
    return p;
}

float tileDistance(const ImgF &ref, const ImgF &alt, int x0, int y0, int ts, int dx, int dy, bool l1, float bound) {
    float acc = 0;
    bool inside = x0 >= 0 && y0 >= 0 && x0 + ts <= ref.w && y0 + ts <= ref.h && x0 + dx >= 0 &&
                  y0 + dy >= 0 && x0 + dx + ts <= alt.w && y0 + dy + ts <= alt.h;
    if (inside) {
        for (int j = 0; j < ts; ++j) {
            const float *a = ref.row(y0 + j) + x0;
            const float *b = alt.row(y0 + j + dy) + x0 + dx;
            if (l1)
                for (int i = 0; i < ts; ++i) acc += std::fabs(a[i] - b[i]);
            else
                for (int i = 0; i < ts; ++i) {
                    float t = a[i] - b[i];
                    acc += t * t;
                }
            // The sum only grows: once it reaches the bound this offset cannot win.
            if (acc >= bound) return acc;
        }
    } else {
        for (int j = 0; j < ts; ++j)
            for (int i = 0; i < ts; ++i) {
                float t = ref.clamped(x0 + i, y0 + j) - alt.clamped(x0 + i + dx, y0 + j + dy);
                acc += l1 ? std::fabs(t) : t * t;
            }
    }
    return acc;
}

Grid alignLevel(const ImgF &ref, const ImgF &alt, int st, int radius, bool l1, const Grid *coarse, int factor) {
    Grid g;
    g.st = st;
    g.nx = (ref.w + st - 1) / st + 1;
    g.ny = (ref.h + st - 1) / st + 1;
    g.d.resize((size_t)g.nx * g.ny);
    const int ts = 2 * st;
    std::vector<Disp> order;
    for (int dy = -radius; dy <= radius; ++dy)
        for (int dx = -radius; dx <= radius; ++dx) order.push_back({dx, dy});
    std::stable_sort(order.begin(), order.end(),
                     [](const Disp &a, const Disp &b) { return a.x * a.x + a.y * a.y < b.x * b.x + b.y * b.y; });
    parallelFor(0, g.ny, [&](int ty) {
        for (int tx = 0; tx < g.nx; ++tx) {
            Disp guess;
            if (coarse) {
                // Tile centre in this level -> nearest coarse tile.
                int kx = (int)std::lround((double)tx * st / factor / coarse->st);
                int ky = (int)std::lround((double)ty * st / factor / coarse->st);
                kx = std::min(std::max(kx, 0), coarse->nx - 1);
                ky = std::min(std::max(ky, 0), coarse->ny - 1);
                guess.x = coarse->at(kx, ky).x * factor;
                guess.y = coarse->at(kx, ky).y * factor;
            }
            int x0 = tx * st - st, y0 = ty * st - st;
            float best = 1e30f;
            Disp bd = guess;
            // Offsets nearest the guess first: a good match found early lets the others stop
            // at the first rows (and an exact tie keeps the smaller correction).
            for (const Disp &o : order) {
                const int dx = o.x, dy = o.y;
                // Slight bias towards small corrections keeps flat areas stable.
                const float bias = 1.0f + 0.002f * (dx * dx + dy * dy);
                float dist = tileDistance(ref, alt, x0, y0, ts, guess.x + dx, guess.y + dy, l1, best / bias * 1.000001f);
                dist *= bias;
                if (dist < best) {
                    best = dist;
                    bd.x = guess.x + dx;
                    bd.y = guess.y + dy;
                }
            }
            g.at(tx, ty) = bd;
        }
    });
    return g;
}

Grid alignFrame(const Pyramid &ref, const Pyramid &alt) {
    Grid g;
    for (int l = kLevels - 1; l >= 0; --l) {
        bool hasCoarse = l < kLevels - 1;
        g = alignLevel(ref.lv[l], alt.lv[l], kHalfTile[l], kRadius[l], /*l1=*/l == 0, hasCoarse ? &g : nullptr,
                       hasCoarse ? kFactors[l + 1] : 1);
    }
    return g;
}

float sharpness(const ImgF &g) {
    double acc = 0;
    for (int y = 1; y < g.h; ++y) {
        const float *r = g.row(y), *u = g.row(y - 1);
        for (int x = 1; x < g.w; ++x) acc += std::fabs(r[x] - r[x - 1]) + std::fabs(r[x] - u[x]);
    }
    return (float)acc;
}


// Per-burst noise calibration: the noise profile reported by the HAL can be far off
// (measured 3x-300x too low on MediaTek). Compare the reference with an aligned
// alternate frame on 8x8 blocks of each CFA plane: var(diff)/2 = S * mean + O.
// Per log-mean bin take the median (moving blocks are outliers), then fit S, O.
void calibrateNoise(const Frame &ref, const Frame &alt, const Grid &grid, const RawMeta &meta, const Norm &norm,
                    float &S, float &O, std::string &log) {
    const int w2 = meta.width / 2, h2 = meta.height / 2;
    const int NB = 24;
    std::vector<std::vector<float>> binVar(NB), binMean(NB);
    for (int by = 8; by + 8 < h2; by += 16) {
        for (int bx = 8; bx + 8 < w2; bx += 16) {
            const Disp &d = grid.at(std::min(bx / 8, grid.nx - 1), std::min(by / 8, grid.ny - 1));
            if (bx + d.x < 0 || by + d.y < 0 || bx + d.x + 8 > w2 || by + d.y + 8 > h2) continue;
            for (int p = 0; p < 4; ++p) {
                const int px = p & 1, py = p >> 1;
                double s = 0, s2 = 0, mu = 0;
                for (int j = 0; j < 8; ++j)
                    for (int i = 0; i < 8; ++i) {
                        float a = (ref.data[(size_t)(2 * (by + j) + py) * ref.rowStride + 2 * (bx + i) + px] - norm.black[p]) * norm.inv[p];
                        float b = (alt.data[(size_t)(2 * (by + j + d.y) + py) * alt.rowStride + 2 * (bx + i + d.x) + px] -
                                   norm.black[p]) * norm.inv[p];
                        double df = a - b;
                        s += df;
                        s2 += df * df;
                        mu += 0.5 * (a + b);
                    }
                mu /= 64;
                double var = (s2 / 64 - (s / 64) * (s / 64)) * 0.5;
                int bin = (int)std::floor(std::log2(std::max(mu, 1e-6)) * 2) + 34;  // half-stop bins from 2^-17
                if (bin < 0 || bin >= NB || mu > 0.9) continue;
                binVar[bin].push_back((float)var);
                binMean[bin].push_back((float)mu);
            }
        }
    }
    // Weighted least squares on bin medians.
    double sw = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
    int used = 0;
    for (int b = 0; b < NB; ++b) {
        size_t n = binVar[b].size();
        if (n < 40) continue;
        std::vector<float> v = binVar[b], m = binMean[b];
        std::nth_element(v.begin(), v.begin() + n / 2, v.end());
        std::nth_element(m.begin(), m.begin() + n / 2, m.end());
        // median of a chi-square-ish variance estimate underestimates its mean (63 dof: ~1%)
        double y = v[n / 2] * 1.01, x = std::max(0.0f, m[n / 2]);
        double w = std::sqrt((double)n) / (y * y + 1e-18);  // relative error weighting
        sw += w; sx += w * x; sy += w * y; sxx += w * x * x; sxy += w * x * y;
        ++used;
    }
    if (used < 2) {
        logf(log, "noise calibration: not enough data, keeping S=%.3g O=%.3g", S, O);
        return;
    }
    double den = sw * sxx - sx * sx;
    double fs = den > 0 ? (sw * sxy - sx * sy) / den : 0;
    double fo = (sy - fs * sx) / sw;
    if (fs < 0) { fs = 0; fo = sy / sw; }
    if (fo < 0) fo = 0;
    logf(log, "noise calibration (%d bins): S %.3g -> %.3g, O %.3g -> %.3g", used, S, fs, O, fo);
    S = std::max(S, (float)fs);
    O = std::max(O, (float)fo);
}

}  // namespace detail
}  // namespace nitida
