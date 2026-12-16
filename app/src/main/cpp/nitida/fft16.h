// 16-point and 16x16 complex FFT (radix-2, iterative). Unnormalised forward,
// inverse divides by N, so ifft(fft(x)) == x.
#pragma once
#include <cmath>

namespace nitida {

struct Cx {
    float r, i;
};

class Fft16 {
public:
    Fft16() {
        for (int k = 0; k < 8; ++k) {
            double a = -2.0 * M_PI * k / 16.0;
            twr[k] = (float)std::cos(a);
            twi[k] = (float)std::sin(a);
        }
        for (int k = 0; k < 16; ++k) {
            int r = 0;
            for (int b = 0; b < 4; ++b)
                if (k & (1 << b)) r |= 1 << (3 - b);
            rev[k] = r;
        }
    }

    // In place over a[k * stride], k = 0..15.
    void run1d(Cx *a, int stride, bool inverse) const {
        Cx t[16];
        for (int k = 0; k < 16; ++k) t[rev[k]] = a[k * stride];
        for (int len = 2; len <= 16; len <<= 1) {
            int half = len >> 1, step = 16 / len;
            for (int s = 0; s < 16; s += len) {
                for (int j = 0; j < half; ++j) {
                    float wr = twr[j * step], wi = inverse ? -twi[j * step] : twi[j * step];
                    Cx &u = t[s + j], &v = t[s + j + half];
                    float vr = v.r * wr - v.i * wi;
                    float vi = v.r * wi + v.i * wr;
                    v.r = u.r - vr;
                    v.i = u.i - vi;
                    u.r += vr;
                    u.i += vi;
                }
            }
        }
        for (int k = 0; k < 16; ++k) a[k * stride] = t[k];
    }

    // 16x16 row-major block.
    void run2d(Cx *a, bool inverse) const {
        for (int y = 0; y < 16; ++y) run1d(a + y * 16, 1, inverse);
        for (int x = 0; x < 16; ++x) run1d(a + x, 16, inverse);
        if (inverse) {
            const float s = 1.0f / 256.0f;
            for (int k = 0; k < 256; ++k) {
                a[k].r *= s;
                a[k].i *= s;
            }
        }
    }

private:
    float twr[8], twi[8];
    int rev[16];
};

}  // namespace nitida
