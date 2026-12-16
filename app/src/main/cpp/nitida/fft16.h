// 16-point and 16x16 complex FFT: 16 = 4 x 4, two radix-4 stages with fixed twiddles, so the
// compiler unrolls it completely (about twice as fast as the radix-2 loop it replaced).
// Unnormalised forward, inverse divides by N, so ifft(fft(x)) == x.
#pragma once

namespace nitida {

struct Cx {
    float r, i;
};

class Fft16 {
public:
    // In place over a[k * stride], k = 0..15.
    template <bool Inverse>
    static void run1d(Cx *a, int stride) {
        // cos/sin of 2*pi*m/16, m = 0..9 (largest n2*k1 is 3*3).
        static constexpr float C[10] = {1.0f, 0.92387953f, 0.70710678f, 0.38268343f, 0.0f,
                                        -0.38268343f, -0.70710678f, -0.92387953f, -1.0f, -0.92387953f};
        static constexpr float S[10] = {0.0f, 0.38268343f, 0.70710678f, 0.92387953f, 1.0f,
                                        0.92387953f, 0.70710678f, 0.38268343f, 0.0f, -0.38268343f};
        Cx y[4][4];
        // Stage 1: 4-point DFTs over n1 for each n2 (input index 4*n1 + n2), then twiddle W16^(n2*k1).
        for (int n2 = 0; n2 < 4; ++n2) {
            Cx x0 = a[(n2)*stride], x1 = a[(4 + n2) * stride], x2 = a[(8 + n2) * stride], x3 = a[(12 + n2) * stride];
            Cx a0 = {x0.r + x2.r, x0.i + x2.i}, a1 = {x0.r - x2.r, x0.i - x2.i};
            Cx b0 = {x1.r + x3.r, x1.i + x3.i}, b1 = {x1.r - x3.r, x1.i - x3.i};
            // Forward: W4 = -i, so (-i)*b1 = (b1.i, -b1.r); inverse: (+i)*b1 = (-b1.i, b1.r).
            Cx jb = Inverse ? Cx{-b1.i, b1.r} : Cx{b1.i, -b1.r};
            Cx v[4] = {{a0.r + b0.r, a0.i + b0.i}, {a1.r + jb.r, a1.i + jb.i}, {a0.r - b0.r, a0.i - b0.i}, {a1.r - jb.r, a1.i - jb.i}};
            for (int k1 = 0; k1 < 4; ++k1) {
                const int m = n2 * k1;
                const float wr = C[m], wi = Inverse ? S[m] : -S[m];
                y[n2][k1] = {v[k1].r * wr - v[k1].i * wi, v[k1].r * wi + v[k1].i * wr};
            }
        }
        // Stage 2: 4-point DFTs over n2 for each k1, output index k1 + 4*k2.
        for (int k1 = 0; k1 < 4; ++k1) {
            Cx x0 = y[0][k1], x1 = y[1][k1], x2 = y[2][k1], x3 = y[3][k1];
            Cx a0 = {x0.r + x2.r, x0.i + x2.i}, a1 = {x0.r - x2.r, x0.i - x2.i};
            Cx b0 = {x1.r + x3.r, x1.i + x3.i}, b1 = {x1.r - x3.r, x1.i - x3.i};
            Cx jb = Inverse ? Cx{-b1.i, b1.r} : Cx{b1.i, -b1.r};
            a[(k1)*stride] = {a0.r + b0.r, a0.i + b0.i};
            a[(k1 + 4) * stride] = {a1.r + jb.r, a1.i + jb.i};
            a[(k1 + 8) * stride] = {a0.r - b0.r, a0.i - b0.i};
            a[(k1 + 12) * stride] = {a1.r - jb.r, a1.i - jb.i};
        }
    }

    // 16x16 row-major block.
    void run2d(Cx *a, bool inverse) const {
        if (inverse) {
            for (int y = 0; y < 16; ++y) run1d<true>(a + y * 16, 1);
            for (int x = 0; x < 16; ++x) run1d<true>(a + x, 16);
            const float s = 1.0f / 256.0f;
            for (int k = 0; k < 256; ++k) {
                a[k].r *= s;
                a[k].i *= s;
            }
        } else {
            for (int y = 0; y < 16; ++y) run1d<false>(a + y * 16, 1);
            for (int x = 0; x < 16; ++x) run1d<false>(a + x, 16);
        }
    }
};

}  // namespace nitida
