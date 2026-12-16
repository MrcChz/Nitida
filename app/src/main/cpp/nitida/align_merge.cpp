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

    auto mergeRow = [&](int ty) {
        Cx ref[256], alt[256], acc[256];
        float tileR[256];
        for (int tx = 0; tx < nx; ++tx) {
            const int X0 = tx * 8 - 8, Y0 = ty * 8 - 8;
            for (int p = 0; p < 4; ++p) {
                const int px = p & 1, py = p >> 1;
                // Mirror (not clamp) outside the image: replicated edge rows/columns would put
                // strong streak energy into the tile spectrum and leak into the merge.
                auto sample = [&](const Frame &f, int X, int Y) {
                    X = X < 0 ? std::min(-X, w2 - 1) : (X >= w2 ? std::max(2 * w2 - 2 - X, 0) : X);
                    Y = Y < 0 ? std::min(-Y, h2 - 1) : (Y >= h2 ? std::max(2 * h2 - 2 - Y, 0) : Y);
                    uint16_t v = f.data[(size_t)(2 * Y + py) * f.rowStride + 2 * X + px];
                    return (v - norm.black[p]) * norm.inv[p];
                };
                const Frame &rf = frames[refIndex];
                float mean = 0;
                for (int j = 0; j < 16; ++j)
                    for (int i = 0; i < 16; ++i) {
                        float v = sample(rf, X0 + i, Y0 + j);
                        tileR[j * 16 + i] = v;
                        mean += v;
                    }
                mean = std::max(mean / 256.0f, 0.0f);
                const float sigma2 = meta.noiseS * mean + meta.noiseO;
                // E|D|^2 for two independent noisy tiles under the unnormalised DFT.
                const float noiseD = 2.0f * 256.0f * sigma2;
                for (int k = 0; k < 256; ++k) ref[k] = {tileR[k], 0};
                fft.run2d(ref, false);
                std::memcpy(acc, ref, sizeof acc);
                float rejected = 0;
                for (int z = 0; z < n; ++z) {
                    if (z == refIndex) continue;
                    const Disp &dd = grids[z].at(tx, ty);
                    for (int j = 0; j < 16; ++j)
                        for (int i = 0; i < 16; ++i) alt[j * 16 + i] = {sample(frames[z], X0 + i + dd.x, Y0 + j + dd.y), 0};
                    fft.run2d(alt, false);
                    for (int k = 0; k < 256; ++k) {
                        float dr = ref[k].r - alt[k].r, di = ref[k].i - alt[k].i;
                        float d2 = dr * dr + di * di;
                        float a = d2 / (d2 + c * noiseD);
                        rejected += a;
                        acc[k].r += alt[k].r + a * dr;
                        acc[k].i += alt[k].i + a * di;
                    }
                }
                if (p == 0 && n > 1) rowRejected[ty] += rejected / (256.0f * (n - 1));
                const float invN = 1.0f / n;
                // Spatial Wiener shrinkage on what remains of the noise (variance ~ sigma2 / n),
                // stronger at high frequencies, DC untouched.
                const float spatial = params.spatialDenoise * 256.0f * sigma2 * invN;
                for (int k = 0; k < 256; ++k) {
                    float r = acc[k].r * invN, i = acc[k].i * invN;
                    if (k != 0 && spatial > 0) {
                        float m2 = r * r + i * i;
                        float nk = spatial * freqWeight[k];
                        float s = m2 / (m2 + nk);
                        r *= s;
                        i *= s;
                    }
                    acc[k] = {r, i};
                }
                fft.run2d(acc, true);
                ImgF &out = planes[p];
                for (int j = 0; j < 16; ++j) {
                    int Y = Y0 + j;
                    if (Y < 0 || Y >= h2) continue;
                    float *o = out.row(Y);
                    for (int i = 0; i < 16; ++i) {
                        int X = X0 + i;
                        if (X < 0 || X >= w2) continue;
                        o[X] += acc[j * 16 + i].r * win[i] * win[j];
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
