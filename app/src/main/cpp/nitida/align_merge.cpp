// HDR+-style burst alignment (coarse-to-fine tile search on a gray pyramid) and
// robust temporal merge (pairwise Wiener filter in the 2D DFT domain), after
// Hasinoff et al., "Burst photography for high dynamic range and low-light
// imaging on mobile cameras", SIGGRAPH Asia 2016.
#include <cmath>
#include <cstring>

#include "align.h"
#include "fft16.h"
#include "internal.h"
#include "parallel.h"

namespace nitida {
using namespace detail;

bool alignAndMerge(const std::vector<Frame> &frames, const RawMeta &metaIn, const Params &params, ImgF planes[4],
                   int &refIndex, std::string &log, float &noiseS, float &noiseO) {
    RawMeta meta = metaIn;
    const int n = (int)frames.size();
    const int w2 = meta.width / 2, h2 = meta.height / 2;
    const Norm norm(meta);
    Timer t;

    // 1. Reference = sharpest of the first three frames (least shake / motion blur).
    refIndex = 0;
    {
        float best = -1;
        for (int i = 0; i < std::min(n, 3); ++i) {
            ImgF g = downsample(grayOf(frames[i], meta, norm), 2);
            float s = sharpness(g);
            logf(log, "frame %d sharpness %.0f", i, s);
            if (s > best) {
                best = s;
                refIndex = i;
            }
        }
    }
    logf(log, "reference frame %d (%.0f ms)", refIndex, t.ms());

    // 2. Align each alternate frame to the reference.
    Pyramid refPyr = buildPyramid(grayOf(frames[refIndex], meta, norm));
    std::vector<Grid> grids(n);
    for (int i = 0; i < n; ++i) {
        if (i == refIndex) continue;
        Pyramid altPyr = buildPyramid(grayOf(frames[i], meta, norm));
        grids[i] = alignFrame(refPyr, altPyr);
    }
    const int nx = (w2 + 8 - 1) / 8 + 1, ny = (h2 + 8 - 1) / 8 + 1;
    if (n > 1) {
        const Grid &any = grids[refIndex == 0 ? 1 : 0];
        if (any.nx != nx || any.ny != ny) {
            logf(log, "grid mismatch %dx%d vs %dx%d", any.nx, any.ny, nx, ny);
            return false;
        }
    }
    refPyr.lv.clear();
    logf(log, "align done (%.0f ms)", t.ms());
    if (n > 1) {
        int alt = refIndex == 0 ? 1 : refIndex - 1;  // temporally adjacent: least motion
        calibrateNoise(frames[refIndex], frames[alt], grids[alt], meta, norm, meta.noiseS, meta.noiseO, log);
    }
    noiseS = meta.noiseS;
    noiseO = meta.noiseO;

    // 3. Merge: per tile, per CFA plane, robust Wiener merge in the DFT domain,
    //    then raised-cosine overlap-add (windows at 50% overlap sum to 1).
    for (int p = 0; p < 4; ++p) planes[p] = ImgF(w2, h2);
    float win[16];
    for (int i = 0; i < 16; ++i) win[i] = 0.5f - 0.5f * std::cos(2.0f * (float)M_PI * (i + 0.5f) / 16.0f);
    float freqWeight[256];  // |omega| / omega_max, DC = 0
    for (int v = 0; v < 16; ++v)
        for (int u = 0; u < 16; ++u) {
            float fu = (float)(u <= 8 ? u : u - 16), fv = (float)(v <= 8 ? v : v - 16);
            freqWeight[v * 16 + u] = std::sqrt(fu * fu + fv * fv) / (8.0f * std::sqrt(2.0f));
        }
    static const Fft16 fft;
    const float c = params.wienerC;
    std::vector<double> rowRejected(ny, 0.0);

    // Two real CFA planes of the same row parity share one complex FFT (plane a in the real part, plane b in
    // the imaginary part) and are separated by conjugate symmetry; their merged spectra stay Hermitian, so one
    // inverse FFT returns both. Half the FFTs of transforming each plane on its own, same result.
    int mirK[256];
    for (int v = 0; v < 16; ++v)
        for (int u = 0; u < 16; ++u) mirK[v * 16 + u] = ((16 - v) & 15) * 16 + ((16 - u) & 15);
    auto split = [&](const Cx *z, Cx *A, Cx *B) {
        for (int k = 0; k < 256; ++k) {
            const Cx &p = z[k], &q = z[mirK[k]];
            A[k] = {0.5f * (p.r + q.r), 0.5f * (p.i - q.i)};
            B[k] = {0.5f * (p.i + q.i), -0.5f * (p.r - q.r)};
        }
    };
    auto mergeRow = [&](int ty) {
        Cx zbuf[256], ref[2][256], alt[2][256], acc[2][256];
        for (int tx = 0; tx < nx; ++tx) {
            const int X0 = tx * 8 - 8, Y0 = ty * 8 - 8;
            for (int py = 0; py < 2; ++py) {
                // Mirror (not clamp) outside the image: replicated edge rows/columns would put
                // strong streak energy into the tile spectrum and leak into the merge.
                auto sample = [&](const Frame &f, int X, int Y, int px) {
                    X = X < 0 ? std::min(-X, w2 - 1) : (X >= w2 ? std::max(2 * w2 - 2 - X, 0) : X);
                    Y = Y < 0 ? std::min(-Y, h2 - 1) : (Y >= h2 ? std::max(2 * h2 - 2 - Y, 0) : Y);
                    const int p = py * 2 + px;
                    uint16_t v = f.data[(size_t)(2 * Y + py) * f.rowStride + 2 * X + px];
                    return (v - norm.black[p]) * norm.inv[p];
                };
                const Frame &rf = frames[refIndex];
                // Tile at (x0, y0) of both planes into zbuf: direct reads inside the image, mirrored at the borders.
                const int pa = py * 2, pb = py * 2 + 1;
                auto load = [&](const Frame &f, int x0, int y0) {
                    if (x0 >= 0 && y0 >= 0 && x0 + 16 <= w2 && y0 + 16 <= h2) {
                        const float ba = norm.black[pa], ia = norm.inv[pa], bb = norm.black[pb], ib = norm.inv[pb];
                        for (int j = 0; j < 16; ++j) {
                            const uint16_t *r = f.data + (size_t)(2 * (y0 + j) + py) * f.rowStride + 2 * x0;
                            Cx *zr = zbuf + j * 16;
                            for (int i = 0; i < 16; ++i) zr[i] = {(r[2 * i] - ba) * ia, (r[2 * i + 1] - bb) * ib};
                        }
                    } else {
                        for (int j = 0; j < 16; ++j)
                            for (int i = 0; i < 16; ++i) zbuf[j * 16 + i] = {sample(f, x0 + i, y0 + j, 0), sample(f, x0 + i, y0 + j, 1)};
                    }
                };
                load(rf, X0, Y0);
                float mean[2] = {0, 0};
                for (int k = 0; k < 256; ++k) {
                    mean[0] += zbuf[k].r;
                    mean[1] += zbuf[k].i;
                }
                fft.run2d(zbuf, false);
                split(zbuf, ref[0], ref[1]);
                float sigma2[2], noiseD[2];
                for (int h = 0; h < 2; ++h) {
                    float m = std::max(mean[h] / 256.0f, 0.0f);
                    sigma2[h] = meta.noiseS * m + meta.noiseO;
                    // E|D|^2 for two independent noisy tiles under the unnormalised DFT.
                    noiseD[h] = 2.0f * 256.0f * sigma2[h];
                    std::memcpy(acc[h], ref[h], sizeof acc[h]);
                }
                float rejected = 0;
                for (int z = 0; z < n; ++z) {
                    if (z == refIndex) continue;
                    const Disp &dd = grids[z].at(tx, ty);
                    load(frames[z], X0 + dd.x, Y0 + dd.y);
                    fft.run2d(zbuf, false);
                    split(zbuf, alt[0], alt[1]);
                    for (int h = 0; h < 2; ++h) {
                        const float cn = c * noiseD[h];
                        const Cx *R = ref[h], *A = alt[h];
                        Cx *S = acc[h];
                        float rej = 0;
                        for (int k = 0; k < 256; ++k) {
                            float dr = R[k].r - A[k].r, di = R[k].i - A[k].i;
                            float d2 = dr * dr + di * di;
                            float a = d2 / (d2 + cn);
                            rej += a;
                            S[k].r += A[k].r + a * dr;
                            S[k].i += A[k].i + a * di;
                        }
                        if (h == 0) rejected += rej;
                    }
                }
                if (py == 0 && n > 1) rowRejected[ty] += rejected / (256.0f * (n - 1));
                const float invN = 1.0f / n;
                for (int h = 0; h < 2; ++h) {
                    // Spatial Wiener shrinkage on what remains of the noise (variance ~ sigma2 / n),
                    // stronger at high frequencies, DC untouched.
                    const float spatial = params.spatialDenoise * 256.0f * sigma2[h] * invN;
                    Cx *S = acc[h];
                    for (int k = 0; k < 256; ++k) {
                        float r = S[k].r * invN, i = S[k].i * invN;
                        if (k != 0 && spatial > 0) {
                            float m2 = r * r + i * i;
                            float nk = spatial * freqWeight[k];
                            float s = m2 / (m2 + nk);
                            r *= s;
                            i *= s;
                        }
                        S[k] = {r, i};
                    }
                }
                // Both spectra are Hermitian: ifft(Sa + i Sb) = sa + i sb.
                for (int k = 0; k < 256; ++k) zbuf[k] = {acc[0][k].r - acc[1][k].i, acc[0][k].i + acc[1][k].r};
                fft.run2d(zbuf, true);
                ImgF &outA = planes[py * 2], &outB = planes[py * 2 + 1];
                for (int j = 0; j < 16; ++j) {
                    int Y = Y0 + j;
                    if (Y < 0 || Y >= h2) continue;
                    float *oa = outA.row(Y), *ob = outB.row(Y);
                    for (int i = 0; i < 16; ++i) {
                        int X = X0 + i;
                        if (X < 0 || X >= w2) continue;
                        const float wgt = win[i] * win[j];
                        oa[X] += zbuf[j * 16 + i].r * wgt;
                        ob[X] += zbuf[j * 16 + i].i * wgt;
                    }
                }
            }
        }
    };
    // Tile rows two apart never overlap: even rows in parallel, then odd rows.
    for (int parity = 0; parity < 2; ++parity) {
        int cnt = (ny - parity + 1) / 2;
        parallelFor(0, cnt, [&](int k) { mergeRow(2 * k + parity); });
    }
    double rej = 0;
    for (double r : rowRejected) rej += r;
    if (n > 1) logf(log, "merge done (%.0f ms), mean rejection %.3f", t.ms(), rej / (nx * ny));
    return true;
}

bool processBurst(const std::vector<Frame> &frames, const RawMeta &meta, const Params &params, Output &out) {
    out.log.clear();
    if (frames.empty() || meta.width < 64 || meta.height < 64 || (meta.width & 1) || (meta.height & 1)) {
        logf(out.log, "invalid input: %zu frames, %dx%d", frames.size(), meta.width, meta.height);
        return false;
    }
    Timer t;
    ImgF planes[4];
    int ref = 0;
    RawMeta m = meta;
    if (!alignAndMerge(frames, meta, params, planes, ref, out.log, m.noiseS, m.noiseO)) return false;
    out.refIndex = ref;
    finish(planes, m, params, (int)frames.size(), out);
    logf(out.log, "total %.0f ms", t.ms());
    return true;
}

}  // namespace nitida
