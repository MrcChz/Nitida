// Estimate the lens distortion the OEM camera corrects: find the radial model that maps an
// image from the OEM app (corrected) onto Nitida's uncorrected render of the same scene.
// For each OEM pixel p (centred, normalised by the half-diagonal, r = |p|):
//   src = s * R(theta) * p * (1 + k1 r^2 + k2 r^4) + t      (in Nitida's normalised coordinates)
// Scored by normalised cross-correlation of gradient magnitudes (robust to tone differences).
// Usage: nitida-distfit nitida.ppm oem.ppm [k1 k2]   (same orientation, P6, any size)
//        with k1 k2 given they stay fixed (to check a model on another pair).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

struct Img {
    int w = 0, h = 0;
    std::vector<float> d;
    float at(int x, int y) const { return d[(size_t)y * w + x]; }
};

static bool readGray(const char *p, Img &im, int down) {
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    int w, h, mx;
    if (fscanf(f, "P6 %d %d %d", &w, &h, &mx) != 3) return false;
    fgetc(f);
    std::vector<unsigned char> b((size_t)w * h * 3);
    if (fread(b.data(), 1, b.size(), f) != b.size()) return false;
    fclose(f);
    im.w = w / down;
    im.h = h / down;
    im.d.assign((size_t)im.w * im.h, 0);
    for (int y = 0; y < im.h; ++y)
        for (int x = 0; x < im.w; ++x) {
            float acc = 0;
            for (int j = 0; j < down; ++j)
                for (int i = 0; i < down; ++i) {
                    const unsigned char *q = &b[(((size_t)(y * down + j)) * w + x * down + i) * 3];
                    acc += 0.3f * q[0] + 0.59f * q[1] + 0.11f * q[2];
                }
            im.d[(size_t)y * im.w + x] = acc / (down * down);
        }
    return true;
}

static Img gradMag(const Img &a) {
    Img g;
    g.w = a.w;
    g.h = a.h;
    g.d.assign(a.d.size(), 0);
    for (int y = 1; y < a.h - 1; ++y)
        for (int x = 1; x < a.w - 1; ++x) {
            float gx = a.at(x + 1, y) - a.at(x - 1, y), gy = a.at(x, y + 1) - a.at(x, y - 1);
            g.d[(size_t)y * a.w + x] = std::sqrt(gx * gx + gy * gy);
        }
    // light blur so the score is smooth in the parameters
    Img o = g;
    for (int y = 1; y < a.h - 1; ++y)
        for (int x = 1; x < a.w - 1; ++x) {
            float s = 0;
            for (int j = -1; j <= 1; ++j)
                for (int i = -1; i <= 1; ++i) s += g.at(x + i, y + j);
            o.d[(size_t)y * a.w + x] = s / 9;
        }
    return o;
}

static float bilin(const Img &im, float x, float y, bool &ok) {
    if (x < 1 || y < 1 || x > im.w - 2 || y > im.h - 2) {
        ok = false;
        return 0;
    }
    ok = true;
    int x0 = (int)x, y0 = (int)y;
    float ax = x - x0, ay = y - y0;
    return (im.at(x0, y0) * (1 - ax) + im.at(x0 + 1, y0) * ax) * (1 - ay) +
           (im.at(x0, y0 + 1) * (1 - ax) + im.at(x0 + 1, y0 + 1) * ax) * ay;
}

// p = {s, theta, k1, k2, tx, ty}
static double score(const Img &src, const Img &dst, const double *p, int step) {
    const double cxS = src.w / 2.0, cyS = src.h / 2.0, nS = std::sqrt(cxS * cxS + cyS * cyS);
    const double cxD = dst.w / 2.0, cyD = dst.h / 2.0, nD = std::sqrt(cxD * cxD + cyD * cyD);
    const double c = std::cos(p[1]), sn = std::sin(p[1]);
    double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
    long n = 0;
    for (int y = 4; y < dst.h - 4; y += step)
        for (int x = 4; x < dst.w - 4; x += step) {
            double u = (x - cxD) / nD, v = (y - cyD) / nD;
            double r2 = u * u + v * v;
            double f = 1 + p[2] * r2 + p[3] * r2 * r2;
            double X = p[0] * (c * u - sn * v) * f + p[4], Y = p[0] * (sn * u + c * v) * f + p[5];
            bool ok;
            float a = bilin(src, (float)(X * nS + cxS), (float)(Y * nS + cyS), ok);
            if (!ok) continue;
            float b = dst.at(x, y);
            sa += a;
            sb += b;
            saa += a * a;
            sbb += b * b;
            sab += a * b;
            ++n;
        }
    if (n < 1000) return -1;
    double ma = sa / n, mb = sb / n;
    double va = saa / n - ma * ma, vb = sbb / n - mb * mb, cov = sab / n - ma * mb;
    return cov / std::sqrt(va * vb + 1e-12);
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s nitida.ppm oem.ppm\n", argv[0]);
        return 1;
    }
    double p[6] = {0.9, 0, 0, 0, 0, 0};
    const bool fixedK = argc >= 5;
    if (fixedK) {
        p[2] = atof(argv[3]);
        p[3] = atof(argv[4]);
    }
    const char *names[6] = {"s", "theta", "k1", "k2", "tx", "ty"};
    // Coarse to fine: 1/8 then 1/4 resolution.
    for (int down : {8, 4}) {
        Img a, b;
        if (!readGray(argv[1], a, down) || !readGray(argv[2], b, down)) return 1;
        Img ga = gradMag(a), gb = gradMag(b);
        double stepSz[6] = {0.02, 0.005, 0.02, 0.02, 0.01, 0.01};
        if (down == 4)
            for (double &v : stepSz) v /= 4;
        if (down == 8) {
            // Scale is the dominant unknown: scan it first.
            double best = -2, bs = p[0];
            for (double s = 0.70; s <= 1.10; s += 0.005) {
                p[0] = s;
                double sc = score(ga, gb, p, 2);
                if (sc > best) {
                    best = sc;
                    bs = s;
                }
            }
            p[0] = bs;
        }
        double cur = score(ga, gb, p, 1);
        for (int round = 0; round < 60; ++round) {
            bool improved = false;
            for (int k = 0; k < 6; ++k)
                for (int dir : {-1, 1}) {
                    if (fixedK && (k == 2 || k == 3)) continue;
                    double q[6];
                    for (int i = 0; i < 6; ++i) q[i] = p[i];
                    q[k] += dir * stepSz[k];
                    double sc = score(ga, gb, q, 1);
                    if (sc > cur) {
                        cur = sc;
                        for (int i = 0; i < 6; ++i) p[i] = q[i];
                        improved = true;
                    }
                }
            if (!improved) {
                for (double &v : stepSz) v /= 2;
                if (stepSz[0] < 1e-5) break;
            }
        }
        // Baseline: same fit with no distortion, to see what k1/k2 buy.
        double q[6] = {p[0], p[1], 0, 0, p[4], p[5]};
        double base = score(ga, gb, q, 1);
        printf("1/%d: NCC %.4f (without k1,k2: %.4f)", down, cur, base);
        for (int i = 0; i < 6; ++i) printf("  %s=%.5f", names[i], p[i]);
        printf("\n");
    }
    // Where does the OEM frame's corner land in ours, and how far does a straight edge bow?
    double r2 = 1.0;
    printf("corner radial factor %.4f, edge midpoint (r=%.3f) factor %.4f\n", 1 + p[2] * r2 + p[3] * r2 * r2, 0.8,
           1 + p[2] * 0.64 + p[3] * 0.4096);
    return 0;
}
