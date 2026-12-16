// Burst alignment shared by the merge and the zoom super-resolution.
#pragma once
#include <string>
#include <vector>

#include "internal.h"

namespace nitida {
namespace detail {

struct Disp {
    int x = 0, y = 0;
};

// Tile k of a grid with half-size st covers [k*st - st, k*st + st).
struct Grid {
    int nx = 0, ny = 0, st = 0;
    std::vector<Disp> d;
    Disp &at(int x, int y) { return d[(size_t)y * nx + x]; }
    const Disp &at(int x, int y) const { return d[(size_t)y * nx + x]; }
};

struct Norm {
    float black[4], inv[4];
    Norm(const RawMeta &m) {
        for (int p = 0; p < 4; ++p) {
            black[p] = m.black[p];
            inv[p] = 1.0f / std::max(1.0f, m.white - m.black[p]);
        }
    }
};

struct Pyramid {
    std::vector<ImgF> lv;  // lv[0] = half-res gray
};

// Half-resolution gray: average of the 4 normalised samples of each 2x2 block.
ImgF grayOf(const Frame &f, const RawMeta &m, const Norm &n);
ImgF downsample(const ImgF &src, int f);
Pyramid buildPyramid(ImgF gray);
// Integer displacement (gray pixels) per tile of the level-0 grid (half-size 8).
Grid alignFrame(const Pyramid &ref, const Pyramid &alt);
float sharpness(const ImgF &g);
void calibrateNoise(const Frame &ref, const Frame &alt, const Grid &grid, const RawMeta &meta, const Norm &norm,
                    float &S, float &O, std::string &log);

}  // namespace detail
}  // namespace nitida
