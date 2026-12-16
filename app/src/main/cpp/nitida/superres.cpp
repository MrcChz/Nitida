// Zoom by multi-frame super-resolution (after Wronski et al., "Handheld Multi-Frame
// Super-Resolution", SIGGRAPH 2019, simplified): every RAW sample of every frame is
// placed at its sub-pixel aligned position on a finer output grid and splatted with a
// Gaussian kernel per colour channel. Natural hand shake fills the gaps between the
// sensor's samples, which a plain crop + upscale cannot recover. Isotropic kernels only.
#include <algorithm>
#include <cmath>

#include "align.h"
#include "internal.h"
#include "parallel.h"

namespace nitida {

using namespace detail;

bool kForceWeight = false;
bool kUseAffine = true;
float kSnapTol = 0.35f;
const std::vector<float> *kOracleShift = nullptr;  // test hook: per frame (dx, dy) in raw px

namespace {

struct Flow {
    int nx = 0, ny = 0;            // tile grid, centres at gray (8*tx, 8*ty)
    std::vector<float> dx, dy, w;  // displacement (gray px) and robustness per tile
    std::vector<float> conf;       // LK confidence (smallest eigenvalue of the structure tensor)
    // Displacement and weight at gray coordinates (gx, gy), bilinear between tile centres.
    void at(float gx, float gy, float &ox, float &oy, float &ow) const {
        float fx = std::min(std::max(gx / 8.0f, 0.0f), nx - 1.001f);
        float fy = std::min(std::max(gy / 8.0f, 0.0f), ny - 1.001f);
        int x0 = (int)fx, y0 = (int)fy;
        float ax = fx - x0, ay = fy - y0;
        size_t i00 = (size_t)y0 * nx + x0, i01 = i00 + 1, i10 = i00 + nx, i11 = i10 + 1;
        float w00 = (1 - ax) * (1 - ay), w01 = ax * (1 - ay), w10 = (1 - ax) * ay, w11 = ax * ay;
        ox = dx[i00] * w00 + dx[i01] * w01 + dx[i10] * w10 + dx[i11] * w11;
        oy = dy[i00] * w00 + dy[i01] * w01 + dy[i10] * w10 + dy[i11] * w11;
        ow = w[i00] * w00 + w[i01] * w01 + w[i10] * w10 + w[i11] * w11;
    }
};

inline float bilin(const ImgF &im, float x, float y) {
    x = std::min(std::max(x, 0.0f), im.w - 1.001f);
    y = std::min(std::max(y, 0.0f), im.h - 1.001f);
    int x0 = (int)x, y0 = (int)y;
    float ax = x - x0, ay = y - y0;
    const float *r0 = im.row(y0), *r1 = im.row(y0 + 1);
    return (r0[x0] * (1 - ax) + r0[x0 + 1] * ax) * (1 - ay) + (r1[x0] * (1 - ax) + r1[x0 + 1] * ax) * ay;
}

// Lucas-Kanade refinement of the integer tile displacements, plus a robustness weight
// from the aligned residual compared with the expected noise.
Flow refine(const ImgF &ref, const ImgF &alt, const Grid &g, float noiseS, float noiseO, int tx0, int tx1, int ty0,
            int ty1) {
    Flow f;
    f.nx = g.nx;
    f.ny = g.ny;
    f.dx.assign((size_t)g.nx * g.ny, 0);
    f.dy.assign((size_t)g.nx * g.ny, 0);
    f.w.assign((size_t)g.nx * g.ny, 0);
    f.conf.assign((size_t)g.nx * g.ny, 0);
    for (size_t i = 0; i < f.dx.size(); ++i) {
        f.dx[i] = (float)g.d[i].x;
        f.dy[i] = (float)g.d[i].y;
    }
    parallelFor(ty0, ty1, [&](int ty) {
        for (int tx = tx0; tx < tx1; ++tx) {
            size_t idx = (size_t)ty * g.nx + tx;
            const int X0 = tx * 8 - 8, Y0 = ty * 8 - 8;
            double hxx = 0, hxy = 0, hyy = 0, mean = 0;
            for (int j = 0; j < 16; ++j)
                for (int i = 0; i < 16; ++i) {
                    int x = X0 + i, y = Y0 + j;
                    float gx = 0.5f * (ref.clamped(x + 1, y) - ref.clamped(x - 1, y));
                    float gy = 0.5f * (ref.clamped(x, y + 1) - ref.clamped(x, y - 1));
                    hxx += gx * gx;
                    hxy += gx * gy;
                    hyy += gy * gy;
                    mean += ref.clamped(x, y);
                }
            mean = std::max(0.0, mean / 256);
            // Gray = mean of 4 samples: variance / 4.
            const double sigma2 = (noiseS * mean + noiseO) / 4.0;
            double det = hxx * hyy - hxy * hxy;
            {
                double tr = hxx + hyy, disc = std::sqrt(std::max(0.0, (hxx - hyy) * (hxx - hyy) / 4 + hxy * hxy));
                // Confidence relative to the noise: a flat tile has eigenvalues ~ noise only.
                f.conf[idx] = (float)std::max(0.0, (tr / 2 - disc) / (256 * sigma2 + 1e-12));
            }
            float dx = f.dx[idx], dy = f.dy[idx];
            const float ix = dx, iy = dy;
            if (det > 1e-12 && det > 1e-4 * (hxx + hyy) * (hxx + hyy)) {
                for (int it = 0; it < 3; ++it) {
                    double bx = 0, by = 0;
                    for (int j = 0; j < 16; ++j)
                        for (int i = 0; i < 16; ++i) {
                            int x = X0 + i, y = Y0 + j;
                            float gx = 0.5f * (ref.clamped(x + 1, y) - ref.clamped(x - 1, y));
                            float gy = 0.5f * (ref.clamped(x, y + 1) - ref.clamped(x, y - 1));
                            float e = bilin(alt, x + dx, y + dy) - ref.clamped(x, y);
                            bx += gx * e;
                            by += gy * e;
                        }
                    float sx = (float)(-(hyy * bx - hxy * by) / det);
                    float sy = (float)(-(-hxy * bx + hxx * by) / det);
                    dx += sx;
                    dy += sy;
                    if (std::fabs(sx) < 0.01f && std::fabs(sy) < 0.01f) break;
                }
                // A refinement that runs away is not trustworthy.
                if (std::fabs(dx - ix) > 1.5f || std::fabs(dy - iy) > 1.5f) {
                    dx = ix;
                    dy = iy;
                }
            }
            double ssd = 0;
            for (int j = 0; j < 16; ++j)
                for (int i = 0; i < 16; ++i) {
                    int x = X0 + i, y = Y0 + j;
                    float e = bilin(alt, x + dx, y + dy) - ref.clamped(x, y);
                    ssd += e * e;
                }
            // Expected residual of two aligned noisy tiles: 2 sigma^2 (+ interpolation loss).
            double r = (ssd / 256) / (2 * sigma2 + 1e-12);
            f.dx[idx] = dx;
            f.dy[idx] = dy;
            f.w[idx] = r < 3.0 ? 1.0f : (float)std::exp(-(r - 3.0) * 0.5);
            if (kForceWeight) f.w[idx] = 1.0f;
        }
    });
    return f;
}

// Handheld motion is mostly global: fit an affine model to the tile flows (IRLS, weighted by
// LK confidence) and snap every tile that agrees with it within `tol` gray px to the model.
// Individual tiles are biased by aliasing; the model averages hundreds of them.
void regularize(Flow &f, int tx0, int tx1, int ty0, int ty1, std::string &log, int frame) {
    double a[6] = {0, 1, 0, 0, 0, 1};  // dx = a0 + a1' x + a2 y ; dy = a3 + a4 x + a5' y  (a1, a5 hold the slope)
    double px[3] = {0, 0, 0}, py[3] = {0, 0, 0};
    const float tol = kSnapTol;
    int used = 0;
    for (int it = 0; it < 4; ++it) {
        // Normal equations for [1, x, y] -> dx and dy separately.
        double M[3][3] = {{0}}, bx[3] = {0}, by[3] = {0};
        used = 0;
        for (int ty = ty0; ty < ty1; ++ty)
            for (int tx = tx0; tx < tx1; ++tx) {
                size_t i = (size_t)ty * f.nx + tx;
                double w = std::min(f.conf[i], 4.0f);
                if (w < 0.05) continue;
                double X = tx * 8.0, Y = ty * 8.0;
                if (it > 0) {
                    double ex = f.dx[i] - (px[0] + px[1] * X + px[2] * Y), ey = f.dy[i] - (py[0] + py[1] * X + py[2] * Y);
                    double r = std::sqrt(ex * ex + ey * ey);
                    double lim = it == 1 ? 1.5 : tol * 1.5;
                    if (r > lim) continue;
                }
                double v[3] = {1, X, Y};
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c) M[r][c] += w * v[r] * v[c];
                    bx[r] += w * v[r] * f.dx[i];
                    by[r] += w * v[r] * f.dy[i];
                }
                ++used;
            }
        if (used < 12) return;
        // Solve 3x3 (Cramer).
        auto det3 = [](double m[3][3]) {
            return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                   m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
        };
        double D = det3(M);
        if (std::fabs(D) < 1e-30) return;
        for (int k = 0; k < 3; ++k) {
            double Mx[3][3], My[3][3];
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c) {
                    Mx[r][c] = c == k ? bx[r] : M[r][c];
                    My[r][c] = c == k ? by[r] : M[r][c];
                }
            px[k] = det3(Mx) / D;
            py[k] = det3(My) / D;
        }
    }
    (void)a;
    // Final flow = model + median of the residuals over a 7x7 tile neighbourhood: keeps smooth
    // non-affine motion (rolling shutter, parallax), drops the scattered per-tile errors.
    const int R = 3;
    std::vector<float> rx((size_t)f.nx * f.ny), ry((size_t)f.nx * f.ny);
    std::vector<char> ok((size_t)f.nx * f.ny, 0);
    auto model = [&](int tx, int ty, float &mx, float &my) {
        double X = tx * 8.0, Y = ty * 8.0;
        mx = (float)(px[0] + px[1] * X + px[2] * Y);
        my = (float)(py[0] + py[1] * X + py[2] * Y);
    };
    for (int ty = 0; ty < f.ny; ++ty)
        for (int tx = 0; tx < f.nx; ++tx) {
            size_t i = (size_t)ty * f.nx + tx;
            float mx, my;
            model(tx, ty, mx, my);
            rx[i] = f.dx[i] - mx;
            ry[i] = f.dy[i] - my;
            ok[i] = tx >= tx0 && tx < tx1 && ty >= ty0 && ty < ty1 && f.conf[i] >= 0.05f;
        }
    double corr = 0;
    int nc = 0;
    for (int ty = 0; ty < f.ny; ++ty) {
        std::vector<float> vx, vy;
        for (int tx = 0; tx < f.nx; ++tx) {
            size_t i = (size_t)ty * f.nx + tx;
            vx.clear();
            vy.clear();
            for (int j = std::max(0, ty - R); j <= std::min(f.ny - 1, ty + R); ++j)
                for (int k = std::max(0, tx - R); k <= std::min(f.nx - 1, tx + R); ++k) {
                    size_t q = (size_t)j * f.nx + k;
                    if (!ok[q]) continue;
                    vx.push_back(rx[q]);
                    vy.push_back(ry[q]);
                }
            float mx, my;
            model(tx, ty, mx, my);
            float cx = 0, cy = 0;
            if (vx.size() >= 12) {
                std::nth_element(vx.begin(), vx.begin() + vx.size() / 2, vx.end());
                std::nth_element(vy.begin(), vy.begin() + vy.size() / 2, vy.end());
                cx = std::min(std::max(vx[vx.size() / 2], -2.0f), 2.0f);
                cy = std::min(std::max(vy[vy.size() / 2], -2.0f), 2.0f);
            }
            f.dx[i] = mx + cx;
            f.dy[i] = my + cy;
            corr += std::fabs(cx) + std::fabs(cy);
            ++nc;
        }
    }
    logf(log, "zoom frame %d affine: t=(%.2f,%.2f) gray px, %d tiles fitted, mean local correction %.3f", frame,
         px[0] + px[1] * f.nx * 4 + px[2] * f.ny * 4, py[0] + py[1] * f.nx * 4 + py[2] * f.ny * 4, used,
         corr / std::max(1, nc));
}

// Robustness per tile with the final flow. The residual is measured on 4x4 block means of
// the 16x16 tile: aliasing between frames mostly averages out there, real motion does not.
void robustness(const ImgF &ref, const ImgF &alt, Flow &f, float noiseS, float noiseO, int tx0, int tx1, int ty0,
                int ty1) {
    parallelFor(ty0, ty1, [&](int ty) {
        for (int tx = tx0; tx < tx1; ++tx) {
            size_t idx = (size_t)ty * f.nx + tx;
            const int X0 = tx * 8 - 8, Y0 = ty * 8 - 8;
            double ssd = 0, mean = 0;
            for (int bj = 0; bj < 4; ++bj)
                for (int bi = 0; bi < 4; ++bi) {
                    double e = 0;
                    for (int j = 0; j < 4; ++j)
                        for (int i = 0; i < 4; ++i) {
                            int x = X0 + bi * 4 + i, y = Y0 + bj * 4 + j;
                            float r = ref.clamped(x, y);
                            float fx, fy, fw;
                            f.at((float)x, (float)y, fx, fy, fw);
                            e += bilin(alt, x + fx, y + fy) - r;
                            mean += r;
                        }
                    e /= 16;
                    ssd += e * e;
                }
            mean = std::max(0.0, mean / 256);
            // Block mean of 16 gray px (each the mean of 4 samples): variance / 64; two frames: x2.
            const double sigma2 = (noiseS * mean + noiseO) / 64.0;
            double r = (ssd / 16) / (2 * sigma2 + 1e-12);
            f.w[idx] = r < 4.0 ? 1.0f : (float)std::exp(-(r - 4.0) * 0.25);
            if (kForceWeight) f.w[idx] = 1.0f;
        }
    });
}

// Separable [1 4 6 4 1]/16 blur (sigma ~1): sub-pixel LK on raw-ish gray locks onto integer
// positions and is biased by CFA aliasing; a slightly smoothed gray is far more linear.
ImgF smooth5(const ImgF &in) {
    ImgF tmp(in.w, in.h), out(in.w, in.h);
    parallelFor(0, in.h, [&](int y) {
        for (int x = 0; x < in.w; ++x)
            tmp.at(x, y) = (in.clamped(x - 2, y) + 4 * in.clamped(x - 1, y) + 6 * in.at(x, y) + 4 * in.clamped(x + 1, y) +
                            in.clamped(x + 2, y)) / 16.0f;
    });
    parallelFor(0, in.h, [&](int y) {
        for (int x = 0; x < in.w; ++x)
            out.at(x, y) = (tmp.clamped(x, y - 2) + 4 * tmp.clamped(x, y - 1) + 6 * tmp.at(x, y) + 4 * tmp.clamped(x, y + 1) +
                            tmp.clamped(x, y + 2)) / 16.0f;
    });
    return out;
}

float lensGainAt(const RawMeta &m, int p, float x, float y) {
    if (m.lsW < 2 || m.lsH < 2 || m.ls.size() < (size_t)m.lsW * m.lsH * 4) return 1.0f;
    float gx = x / (m.width - 1) * (m.lsW - 1), gy = y / (m.height - 1) * (m.lsH - 1);
    int x0 = std::min((int)gx, m.lsW - 2), y0 = std::min((int)gy, m.lsH - 2);
    float fx = gx - x0, fy = gy - y0;
    auto g = [&](int xx, int yy) { return m.ls[((size_t)yy * m.lsW + xx) * 4 + p]; };
    return (g(x0, y0) * (1 - fx) + g(x0 + 1, y0) * fx) * (1 - fy) + (g(x0, y0 + 1) * (1 - fx) + g(x0 + 1, y0 + 1) * fx) * fy;
}

// Log-average and 99.5th percentile of luminance over the whole frame, as finishRgb would
// measure them on the full 1x image (8x8 raw blocks ~ the same 1/8 scale).
SceneStats sceneStats(const Frame &f, const RawMeta &m, const Norm &norm) {
    const int bw = m.width / 8, bh = m.height / 8;
    std::vector<float> lum((size_t)bw * bh);
    const float *c = m.ccm;
    parallelFor(0, bh, [&](int by) {
        for (int bx = 0; bx < bw; ++bx) {
            float acc[3] = {0, 0, 0};
            for (int j = 0; j < 8; ++j)
                for (int i = 0; i < 8; ++i) {
                    int x = bx * 8 + i, y = by * 8 + j;
                    int p = (y & 1) * 2 + (x & 1);
                    int ch = m.cfa[p];
                    float v = (f.data[(size_t)y * f.rowStride + x] - norm.black[p]) * norm.inv[p];
                    acc[ch] += std::min(v * m.wb[ch], 1.0f) * lensGainAt(m, p, (float)x, (float)y);
                }
            float r = acc[0] / 16, g = acc[1] / 32, b = acc[2] / 16;
            float R = std::max(0.f, c[0] * r + c[1] * g + c[2] * b);
            float G2 = std::max(0.f, c[3] * r + c[4] * g + c[5] * b);
            float B = std::max(0.f, c[6] * r + c[7] * g + c[8] * b);
            lum[(size_t)by * bw + bx] = 0.2126f * R + 0.7152f * G2 + 0.0722f * B;
        }
    });
    double ls = 0;
    for (float v : lum) ls += std::log(std::max(v, 1e-6f));
    SceneStats st;
    st.key = (float)std::exp(ls / lum.size());
    std::sort(lum.begin(), lum.end());
    st.p995 = std::max(1e-4f, lum[(size_t)(lum.size() * 0.995)]);
    return st;
}

}  // namespace

float kSigmaG = 0.25f, kSigmaRB = 0.35f;
float kMaxCoverage = 0.45f;

bool superResLinear(const std::vector<Frame> &frames, RawMeta &meta, const ZoomRequest &zr, Rgb &rgb, Output &out,
                    double &meanWeight) {
    Timer t;
    const int n = (int)frames.size();
    const int W = meta.width, H = meta.height;
    if (n < 1 || zr.cropW < 16 || zr.cropH < 16 || zr.outW < 16 || zr.outH < 16 || zr.cropX < 0 || zr.cropY < 0 ||
        zr.cropX + zr.cropW > W || zr.cropY + zr.cropH > H) {
        logf(out.log, "invalid zoom request");
        return false;
    }
    const Norm norm(meta);

    // Reference: sharpest of the first three.
    int refIndex = 0;
    {
        float best = -1;
        for (int i = 0; i < std::min(n, 3); ++i) {
            float s = sharpness(downsample(grayOf(frames[i], meta, norm), 2));
            if (s > best) {
                best = s;
                refIndex = i;
            }
        }
    }
    out.refIndex = refIndex;

    // Tiles covering the crop (gray coordinates), with a margin for the kernels.
    const int margin = 12;
    int tx0 = std::max(0, (int)(zr.cropX / 2 - margin) / 8), tx1 = std::min((W / 2 + 7) / 8 + 1, (int)((zr.cropX + zr.cropW) / 2 + margin) / 8 + 2);
    int ty0 = std::max(0, (int)(zr.cropY / 2 - margin) / 8), ty1 = std::min((H / 2 + 7) / 8 + 1, (int)((zr.cropY + zr.cropH) / 2 + margin) / 8 + 2);

    Pyramid refPyr = buildPyramid(grayOf(frames[refIndex], meta, norm));
    const ImgF refSmooth = smooth5(refPyr.lv[0]);
    std::vector<Flow> flows(n);
    for (int i = 0; i < n; ++i) {
        if (i == refIndex) continue;
        Pyramid altPyr = buildPyramid(grayOf(frames[i], meta, norm));
        Grid g = alignFrame(refPyr, altPyr);
        if (i == (refIndex == 0 ? 1 : refIndex - 1))
            calibrateNoise(frames[refIndex], frames[i], g, meta, norm, meta.noiseS, meta.noiseO, out.log);
        tx1 = std::min(tx1, g.nx);
        ty1 = std::min(ty1, g.ny);
        const ImgF altSmooth = smooth5(altPyr.lv[0]);
        // Smoothing divides the noise variance by ~(sum of squared weights)^-1 = 1 / 0.074^... ~ 5x.
        flows[i] = refine(refSmooth, altSmooth, g, meta.noiseS / 5, meta.noiseO / 5, tx0, tx1, ty0, ty1);
        if (kUseAffine) regularize(flows[i], tx0, tx1, ty0, ty1, out.log, i);
        robustness(refPyr.lv[0], altPyr.lv[0], flows[i], meta.noiseS, meta.noiseO, tx0, tx1, ty0, ty1);
        if (kOracleShift)
            for (size_t k = 0; k < flows[i].dx.size(); ++k) {
                flows[i].dx[k] = (*kOracleShift)[2 * i] / 2;
                flows[i].dy[k] = (*kOracleShift)[2 * i + 1] / 2;
            }
    }
    // Sub-pixel coverage: median displacement of each frame over the crop (raw px).
    std::vector<std::pair<float, float>> offs = {{0.f, 0.f}};
    float coverage = 0;
    for (int i = 0; i < n; ++i) {
        if (i == refIndex) continue;
        std::vector<float> xs, ys;
        for (int ty = ty0; ty < ty1; ++ty)
            for (int tx = tx0; tx < tx1; ++tx) {
                xs.push_back(2 * flows[i].dx[(size_t)ty * flows[i].nx + tx]);
                ys.push_back(2 * flows[i].dy[(size_t)ty * flows[i].nx + tx]);
            }
        std::nth_element(xs.begin(), xs.begin() + xs.size() / 2, xs.end());
        std::nth_element(ys.begin(), ys.begin() + ys.size() / 2, ys.end());
        logf(out.log, "zoom frame %d shift %.2f,%.2f raw px", i, xs[xs.size() / 2], ys[ys.size() / 2]);
        offs.push_back({xs[xs.size() / 2], ys[ys.size() / 2]});
    }
    // Sub-pixel coverage: the CFA repeats every 2 raw px, so what matters is each frame's shift
    // modulo 2. Mean distance from a 4x4 lattice of positions in that 2x2 cell to the nearest
    // frame: ~0.3 px for a handheld burst, ~0.77 for a phone that did not move (tripod, table).
    {
        double sum = 0;
        for (int a = 0; a < 4; ++a)
            for (int b = 0; b < 4; ++b) {
                float gx = 0.25f + 0.5f * a, gy = 0.25f + 0.5f * b, best = 1e9f;
                for (auto &o : offs) {
                    float dx = std::fmod(std::fabs(std::fmod(o.first, 2.0f) + 2.0f - gx), 2.0f);
                    float dy = std::fmod(std::fabs(std::fmod(o.second, 2.0f) + 2.0f - gy), 2.0f);
                    dx = std::min(dx, 2 - dx);
                    dy = std::min(dy, 2 - dy);
                    best = std::min(best, std::sqrt(dx * dx + dy * dy));
                }
                sum += best;
            }
        coverage = (float)(sum / 16);
        logf(out.log, "zoom: sub-pixel coverage %.2f raw px (super-res up to %.2f)", coverage, kMaxCoverage);
    }
    if (coverage > kMaxCoverage) {  // caller falls back to merge + resample
        meanWeight = -1;
        return false;
    }
    double wsum = 1;
    int wcount = 1;
    for (int i = 0; i < n; ++i) {
        if (i == refIndex) continue;
        double s = 0;
        int c = 0;
        for (int ty = ty0; ty < ty1; ++ty)
            for (int tx = tx0; tx < tx1; ++tx) {
                s += flows[i].w[(size_t)ty * flows[i].nx + tx];
                ++c;
            }
        wsum += c ? s / c : 0;
        ++wcount;
    }
    logf(out.log, "zoom: crop %.0fx%.0f at %.0f,%.0f -> %dx%d, align+refine (%.0f ms), mean weight %.2f", zr.cropW, zr.cropH,
         zr.cropX, zr.cropY, zr.outW, zr.outH, t.ms(), wsum / wcount);

    // Fallback image: MHC demosaic of the reference crop (prior where samples are sparse).
    const int bx0 = ((int)zr.cropX - 4) & ~1, by0 = ((int)zr.cropY - 4) & ~1;
    const int bw = std::min(W - std::max(bx0, 0), ((int)zr.cropW + 10) & ~1), bh = std::min(H - std::max(by0, 0), ((int)zr.cropH + 10) & ~1);
    const int cbx = std::max(bx0, 0), cby = std::max(by0, 0);
    Rgb base;
    {
        ImgF M(bw, bh);
        const Frame &rf = frames[refIndex];
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x) {
                int sx = cbx + x, sy = cby + y;
                int p = (sy & 1) * 2 + (sx & 1);
                float v = (rf.data[(size_t)sy * rf.rowStride + sx] - norm.black[p]) * norm.inv[p];
                v = std::min(v * meta.wb[meta.cfa[p]], 1.0f);
                M.at(x, y) = v * lensGainAt(meta, p, (float)sx, (float)sy);
            }
        RawMeta shifted = meta;  // demosaic needs the CFA phase of the crop origin
        for (int p = 0; p < 4; ++p) {
            int sp = (((cby + (p >> 1)) & 1) * 2) + ((cbx + (p & 1)) & 1);
            shifted.cfa[p] = meta.cfa[sp];
        }
        demosaicMHC(M, shifted, base);
    }

    // Splat. Output pixel (u, v) centre maps to raw (cropX + (u + 0.5) / s, cropY + (v + 0.5) / s).
    const float sx = zr.outW / zr.cropW, sy = zr.outH / zr.cropH;
    const float sigmaG = kSigmaG, sigmaRB = kSigmaRB;  // raw pixels
    const float radG = 2.0f * sigmaG, radRB = 2.0f * sigmaRB;
    const float lambda = 0.04f;  // weight of the fallback prior
    // Signed displacement bounds per frame (raw px): an alt sample at y lands at y - 2 dy, so
    // only alt rows/cols within these bounds of the band can contribute.
    std::vector<float> fxMin(n, 0), fxMax(n, 0), fyMin(n, 0), fyMax(n, 0);
    for (int i = 0; i < n; ++i) {
        if (i == refIndex) continue;
        fxMin[i] = fyMin[i] = 1e9f;
        fxMax[i] = fyMax[i] = -1e9f;
        for (size_t k = 0; k < flows[i].dx.size(); ++k) {
            fxMin[i] = std::min(fxMin[i], 2 * flows[i].dx[k]);
            fxMax[i] = std::max(fxMax[i], 2 * flows[i].dx[k]);
            fyMin[i] = std::min(fyMin[i], 2 * flows[i].dy[k]);
            fyMax[i] = std::max(fyMax[i], 2 * flows[i].dy[k]);
        }
        fxMin[i] = std::max(fxMin[i], -200.f);
        fyMin[i] = std::max(fyMin[i], -200.f);
        fxMax[i] = std::min(fxMax[i], 200.f);
        fyMax[i] = std::min(fyMax[i], 200.f);
    }
    // Lens shading gain per raw pixel over the region any frame reads.
    int gx0 = W, gy0 = H, gx1 = 0, gy1 = 0;
    {
        const float m = 2 * radRB + 2;
        for (int i = 0; i < n; ++i) {
            gx0 = std::min(gx0, std::max(0, (int)std::floor(zr.cropX - m + fxMin[i])));
            gy0 = std::min(gy0, std::max(0, (int)std::floor(zr.cropY - m + fyMin[i])));
            gx1 = std::max(gx1, std::min(W - 1, (int)std::ceil(zr.cropX + zr.cropW + m + fxMax[i])));
            gy1 = std::max(gy1, std::min(H - 1, (int)std::ceil(zr.cropY + zr.cropH + m + fyMax[i])));
        }
    }
    ImgF lens(gx1 - gx0 + 1, gy1 - gy0 + 1);
    parallelFor(0, lens.h, [&](int y) {
        for (int x = 0; x < lens.w; ++x) {
            int X = gx0 + x, Y = gy0 + y;
            lens.at(x, y) = lensGainAt(meta, (Y & 1) * 2 + (X & 1), (float)X, (float)Y);
        }
    });
    // Gaussian lookup over d2 / (2 sigma^2) in [0, 2] (the kernels stop at 2 sigma).
    const int kLut = 1024;
    std::vector<float> gaussLut(kLut + 2);
    for (int i = 0; i <= kLut + 1; ++i) gaussLut[i] = std::exp(-2.0f * i / kLut);

    rgb = Rgb(zr.outW, zr.outH);
    const int band = 64;
    const int nb = (zr.outH + band - 1) / band;
    parallelFor(0, nb, [&](int b) {
        const int v0 = b * band, v1 = std::min(zr.outH, v0 + band);
        const int ow = zr.outW, oh = v1 - v0;
        std::vector<float> num((size_t)ow * oh * 3, 0.f), den((size_t)ow * oh * 3, 0.f);
        // Reference-space raw rows that land in this band.
        const float ry0 = zr.cropY + v0 / sy - radRB - 1, ry1 = zr.cropY + v1 / sy + radRB + 1;
        const float rx0 = zr.cropX - radRB - 1, rx1 = zr.cropX + zr.cropW + radRB + 1;
        for (int z = 0; z < n; ++z) {
            const Frame &f = frames[z];
            const bool isRef = z == refIndex;
            int ys = std::max(gy0, (int)std::floor(ry0 + fyMin[z]));
            int ye = std::min(gy1, (int)std::ceil(ry1 + fyMax[z]));
            int xs = std::max(gx0, (int)std::floor(rx0 + fxMin[z]));
            int xe = std::min(gx1, (int)std::ceil(rx1 + fxMax[z]));
            for (int y = ys; y <= ye; ++y) {
                const uint16_t *row = f.data + (size_t)y * f.rowStride;
                const float *lrow = lens.row(y - gy0) - gx0;
                for (int x = xs; x <= xe; ++x) {
                    float fx = 0, fy = 0, w = 1;
                    if (!isRef) {
                        // alt(Xg + d) ~ ref(Xg): an alt sample sits at ref position x - 2d (raw px).
                        flows[z].at((x - 0.5f) * 0.5f, (y - 0.5f) * 0.5f, fx, fy, w);
                        if (w < 0.02f) continue;
                    }
                    // Continuous raw coordinates: pixel x covers [x, x + 1).
                    const float rx = x + 0.5f - 2 * fx, ry = y + 0.5f - 2 * fy;
                    if (ry < ry0 || ry > ry1 || rx < rx0 || rx > rx1) continue;
                    const int p = (y & 1) * 2 + (x & 1);
                    const int c = meta.cfa[p];
                    float v = (row[x] - norm.black[p]) * norm.inv[p];
                    v = std::min(v * meta.wb[c], 1.0f) * lrow[x];
                    const float sig = c == G ? sigmaG : sigmaRB, rad = c == G ? radG : radRB;
                    const float lutScale = kLut / (2 * sig * sig) / 2.0f;  // d2 -> LUT index
                    // Output pixels whose raw-space centre is within rad of (rx, ry).
                    int u0 = std::max(0, (int)std::ceil((rx - rad - zr.cropX) * sx - 0.5f));
                    int u1 = std::min(ow - 1, (int)std::floor((rx + rad - zr.cropX) * sx - 0.5f));
                    int w0 = std::max(v0, (int)std::ceil((ry - rad - zr.cropY) * sy - 0.5f));
                    int w1 = std::min(v1 - 1, (int)std::floor((ry + rad - zr.cropY) * sy - 0.5f));
                    for (int vv = w0; vv <= w1; ++vv) {
                        float dyr = zr.cropY + (vv + 0.5f) / sy - ry;
                        float* nrow = &num[((size_t)(vv - v0) * ow) * 3];
                        float* drow = &den[((size_t)(vv - v0) * ow) * 3];
                        for (int uu = u0; uu <= u1; ++uu) {
                            float dxr = zr.cropX + (uu + 0.5f) / sx - rx;
                            float d2 = dxr * dxr + dyr * dyr;
                            int li = (int)(d2 * lutScale);
                            if (li > kLut) continue;
                            float k = w * gaussLut[li];
                            nrow[uu * 3 + c] += k * v;
                            drow[uu * 3 + c] += k;
                        }
                    }
                }
            }
        }
        for (int vv = v0; vv < v1; ++vv) {
            float by = zr.cropY + (vv + 0.5f) / sy - cby - 0.5f;
            for (int uu = 0; uu < ow; ++uu) {
                float bxp = zr.cropX + (uu + 0.5f) / sx - cbx - 0.5f;
                bxp = std::min(std::max(bxp, 0.0f), base.w - 1.001f);
                float byp = std::min(std::max(by, 0.0f), base.h - 1.001f);
                int x0 = (int)bxp, y0 = (int)byp;
                float ax = bxp - x0, ay = byp - y0;
                float *o = rgb.px(uu, vv);
                const float *nn = &num[((size_t)(vv - v0) * ow + uu) * 3];
                const float *dd = &den[((size_t)(vv - v0) * ow + uu) * 3];
                for (int c = 0; c < 3; ++c) {
                    float b00 = base.px(x0, y0)[c], b01 = base.px(x0 + 1, y0)[c];
                    float b10 = base.px(x0, y0 + 1)[c], b11 = base.px(x0 + 1, y0 + 1)[c];
                    float bv = (b00 * (1 - ax) + b01 * ax) * (1 - ay) + (b10 * (1 - ax) + b11 * ax) * ay;
                    o[c] = (nn[c] + lambda * bv) / (dd[c] + lambda);
                }
            }
        }
    });
    logf(out.log, "zoom splat (%.0f ms)", t.ms());
    meanWeight = wsum;  // sum of per-frame weights (ref counts 1)
    return true;
}

float kSuperResMaxNoise = 0.15f;

namespace {

// Bicubic resample of an RGB8 region (sx0, sy0, sw, sh in source pixels) to ow x oh.
std::vector<uint8_t> resampleRgb8(const std::vector<uint8_t> &src, int W, int H, float sx0, float sy0, float sw, float sh,
                                  int ow, int oh) {
    std::vector<uint8_t> dst((size_t)ow * oh * 3);
    auto cub = [](float t, float a, float b, float c, float d) {
        return b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
    };
    parallelFor(0, oh, [&](int v) {
        float fy = sy0 + (v + 0.5f) * sh / oh - 0.5f;
        int y0 = (int)std::floor(fy);
        float ty = fy - y0;
        for (int u = 0; u < ow; ++u) {
            float fx = sx0 + (u + 0.5f) * sw / ow - 0.5f;
            int x0 = (int)std::floor(fx);
            float tx = fx - x0;
            for (int c = 0; c < 3; ++c) {
                float r[4];
                for (int j = 0; j < 4; ++j) {
                    int yy = std::min(std::max(y0 - 1 + j, 0), H - 1);
                    float q[4];
                    for (int i = 0; i < 4; ++i)
                        q[i] = src[((size_t)yy * W + std::min(std::max(x0 - 1 + i, 0), W - 1)) * 3 + c];
                    r[j] = cub(tx, q[0], q[1], q[2], q[3]);
                }
                float val = cub(ty, r[0], r[1], r[2], r[3]);
                dst[((size_t)v * ow + u) * 3 + c] = (uint8_t)std::min(255.f, std::max(0.f, val + 0.5f));
            }
        }
    });
    return dst;
}

}  // namespace

bool processBurstZoom(const std::vector<Frame> &frames, const RawMeta &metaIn, const Params &params, const ZoomRequest &zr,
                      Output &out) {
    out.log.clear();
    Timer t;
    RawMeta meta = metaIn;
    auto mergeAndResample = [&](const char *why) {
        std::string pre = out.log;
        if (!processBurst(frames, metaIn, params, out)) return false;
        out.rgb = resampleRgb8(out.rgb, out.width, out.height, zr.cropX, zr.cropY, zr.cropW, zr.cropH, zr.outW, zr.outH);
        out.width = zr.outW;
        out.height = zr.outH;
        out.log = pre + out.log;
        logf(out.log, "zoom: %s, merged 1x and resampled the crop (total %.0f ms)", why, t.ms());
        return true;
    };
    // Super-resolution needs light: its small kernels average few samples per pixel. In low light
    // the Wiener merge denoises far better, so render 1x and resample the crop instead.
    {
        const Norm norm(meta);
        if (frames.size() >= 2) {
            Pyramid p0 = buildPyramid(grayOf(frames[0], meta, norm)), p1 = buildPyramid(grayOf(frames[1], meta, norm));
            Grid g = alignFrame(p0, p1);
            std::string clog;
            calibrateNoise(frames[0], frames[1], g, meta, norm, meta.noiseS, meta.noiseO, clog);
        }
        const SceneStats st = sceneStats(frames[0], meta, norm);
        const float rel1 = std::sqrt(meta.noiseS * st.key + meta.noiseO) / std::max(st.key, 1e-5f);
        logf(out.log, "zoom: single-frame relative noise %.3f (super-res up to %.2f)", rel1, kSuperResMaxNoise);
        if (rel1 > kSuperResMaxNoise || frames.size() < 4) return mergeAndResample("low light");
        meta = metaIn;  // superResLinear calibrates again on the reference pair
    }
    Rgb rgb;
    double wsum = 0;
    if (!superResLinear(frames, meta, zr, rgb, out, wsum)) {
        if (wsum < 0) return mergeAndResample("too little hand motion for super-resolution");
        return false;
    }
    const Norm norm(meta);
    const float sx = zr.outW / zr.cropW;
    const SceneStats scene = sceneStats(frames[out.refIndex], meta, norm);
    finishRgb(rgb, meta, params, std::max(1, (int)std::lround(wsum / 2)), out, &scene, sx);
    logf(out.log, "zoom total %.0f ms", t.ms());
    return true;
}

}  // namespace nitida
