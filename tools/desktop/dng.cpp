// Minimal DNG reader for uncompressed 16-bit CFA DNGs as written by Android's
// DngCreator. Fills nitida::RawMeta from the DNG tags.
#include "dng.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>

namespace {

struct Reader {
    const std::vector<uint8_t> &b;
    bool le;
    uint16_t u16(size_t o) const { return le ? (b[o] | b[o + 1] << 8) : (b[o] << 8 | b[o + 1]); }
    uint32_t u32(size_t o) const {
        return le ? (b[o] | b[o + 1] << 8 | b[o + 2] << 16 | (uint32_t)b[o + 3] << 24)
                  : ((uint32_t)b[o] << 24 | b[o + 1] << 16 | b[o + 2] << 8 | b[o + 3]);
    }
};

struct Entry {
    uint16_t type = 0;
    uint32_t count = 0;
    size_t off = 0;  // absolute offset of the value(s)
};
using Ifd = std::map<uint16_t, Entry>;

int typeSize(int t) {
    switch (t) {
        case 1: case 2: case 6: case 7: return 1;
        case 3: case 8: return 2;
        case 4: case 9: case 11: return 4;
        case 5: case 10: case 12: return 8;
        default: return 1;
    }
}

Ifd readIfd(const Reader &r, size_t off) {
    Ifd ifd;
    int n = r.u16(off);
    for (int i = 0; i < n; ++i) {
        size_t e = off + 2 + 12 * i;
        Entry en;
        uint16_t tag = r.u16(e);
        en.type = r.u16(e + 2);
        en.count = r.u32(e + 4);
        size_t sz = (size_t)typeSize(en.type) * en.count;
        en.off = sz <= 4 ? e + 8 : r.u32(e + 8);
        ifd[tag] = en;
    }
    return ifd;
}

double num(const Reader &r, const Entry &e, int i) {
    size_t o = e.off + (size_t)typeSize(e.type) * i;
    switch (e.type) {
        case 1: case 7: return r.b[o];
        case 3: return r.u16(o);
        case 4: return r.u32(o);
        case 9: return (int32_t)r.u32(o);
        case 5: { double d = r.u32(o + 4); return d ? r.u32(o) / d : 0; }
        case 10: { double d = (int32_t)r.u32(o + 4); return d ? (int32_t)r.u32(o) / d : 0; }
        case 11: { uint32_t v = r.u32(o); float f; std::memcpy(&f, &v, 4); return f; }
        case 12: {
            uint64_t v = (uint64_t)r.u32(r.le ? o + 4 : o) << 32 | r.u32(r.le ? o : o + 4);
            double d; std::memcpy(&d, &v, 8); return d;
        }
        default: return 0;
    }
}

uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
double beF64(const uint8_t *p) {
    uint64_t v = (uint64_t)be32(p) << 32 | be32(p + 4);
    double d; std::memcpy(&d, &v, 8); return d;
}
float beF32(const uint8_t *p) {
    uint32_t v = be32(p); float f; std::memcpy(&f, &v, 4); return f;
}

void mat3mul(const double a[9], const double b[9], double o[9]) {
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            o[i * 3 + j] = 0;
            for (int k = 0; k < 3; ++k) o[i * 3 + j] += a[i * 3 + k] * b[k * 3 + j];
        }
}

}  // namespace

bool readDng(const std::string &path, DngImage &img, std::string &err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "cannot open " + path; return false; }
    std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (b.size() < 16) { err = "too small"; return false; }
    Reader r{b, b[0] == 'I'};
    Ifd ifd0 = readIfd(r, r.u32(4));

    // Find the CFA IFD: IFD0 itself or one of its SubIFDs.
    std::vector<Ifd> cands{ifd0};
    if (ifd0.count(330)) {
        const Entry &e = ifd0[330];
        for (uint32_t i = 0; i < e.count; ++i) cands.push_back(readIfd(r, (size_t)num(r, e, i)));
    }
    const Ifd *raw = nullptr;
    for (auto &c : cands)
        if (c.count(262) && num(r, c.at(262), 0) == 32803) { raw = &c; break; }
    if (!raw) { err = "no CFA image"; return false; }
    auto get = [&](uint16_t tag) -> const Entry * {
        if (raw->count(tag)) return &raw->at(tag);
        if (ifd0.count(tag)) return &ifd0.at(tag);
        return nullptr;
    };
    nitida::RawMeta &m = img.meta;
    m.width = (int)num(r, *get(256), 0);
    m.height = (int)num(r, *get(257), 0);
    int bps = (int)num(r, *get(258), 0);
    int comp = get(259) ? (int)num(r, *get(259), 0) : 1;
    if (bps != 16 || comp != 1) { err = "unsupported bps/compression " + std::to_string(bps) + "/" + std::to_string(comp); return false; }

    // Pixels (strips).
    img.pixels.resize((size_t)m.width * m.height);
    {
        const Entry *so = get(273), *sc = get(279);
        size_t dst = 0;
        for (uint32_t s = 0; s < so->count; ++s) {
            size_t o = (size_t)num(r, *so, s), n = (size_t)num(r, *sc, s) / 2;
            for (size_t i = 0; i < n && dst < img.pixels.size(); ++i) img.pixels[dst++] = r.u16(o + 2 * i);
        }
        if (dst != img.pixels.size()) { err = "short pixel data"; return false; }
    }

    // CFA pattern: 0=R 1=G 2=B.
    if (const Entry *e = get(33422))
        for (int i = 0; i < 4; ++i) m.cfa[i] = (int)num(r, *e, i);
    if (const Entry *e = get(50714)) {
        for (int i = 0; i < 4; ++i) m.black[i] = (float)num(r, *e, e->count >= 4 ? i : 0);
    }
    if (const Entry *e = get(50717)) m.white = (float)num(r, *e, 0);
    double neutral[3] = {1, 1, 1};
    if (const Entry *e = get(50728))
        for (int i = 0; i < 3; ++i) neutral[i] = num(r, *e, i);
    for (int i = 0; i < 3; ++i) m.wb[i] = (float)(neutral[1] / neutral[i]);

    // Forward matrix (WB camera -> XYZ D50), prefer the D65 calibration.
    int ill1 = get(50778) ? (int)num(r, *get(50778), 0) : 0;
    int ill2 = get(50779) ? (int)num(r, *get(50779), 0) : 0;
    const Entry *fm = nullptr;
    if (get(50965) && ill2 == 21) fm = get(50965);
    else if (get(50964) && ill1 == 21) fm = get(50964);
    else fm = get(50965) ? get(50965) : get(50964);
    if (fm) {
        double F[9], o[9];
        for (int i = 0; i < 9; ++i) F[i] = num(r, *fm, i);
        static const double xyzD50toSrgb[9] = {3.1338561, -1.6168667, -0.4906146, -0.9787684, 1.9161415,
                                               0.0334540,  0.0719453,  -0.2289914, 1.4052427};
        mat3mul(xyzD50toSrgb, F, o);
        for (int i = 0; i < 9; ++i) m.ccm[i] = (float)o[i];
    } else {
        fprintf(stderr, "warning: no ForwardMatrix, identity colour\n");
    }

    if (const Entry *e = get(51041)) {  // NoiseProfile (S, O) pairs
        double s = 0, o = 0;
        int n = e->count / 2;
        for (int i = 0; i < n; ++i) { s += num(r, *e, 2 * i); o += num(r, *e, 2 * i + 1); }
        m.noiseS = (float)(s / n);
        m.noiseO = (float)(o / n);
    }
    if (const Entry *e = get(33434)) m.exposureS = (float)num(r, *e, 0);
    if (const Entry *e = get(34855)) m.iso = (float)num(r, *e, 0);
    if (const Entry *e = get(274)) img.orientation = (int)num(r, *e, 0);
    // EXIF IFD for exposure/ISO if not in IFD0.
    if (ifd0.count(34665)) {
        Ifd ex = readIfd(r, (size_t)num(r, ifd0.at(34665), 0));
        if (ex.count(33434)) m.exposureS = (float)num(r, ex.at(33434), 0);
        if (ex.count(34855)) m.iso = (float)num(r, ex.at(34855), 0);
    }

    // OpcodeList2 GainMaps (lens shading), one per CFA position.
    if (const Entry *e = get(51009)) {
        const uint8_t *p = b.data() + e->off;
        uint32_t nops = be32(p);
        size_t o = 4;
        for (uint32_t k = 0; k < nops; ++k) {
            uint32_t id = be32(p + o), nbytes = be32(p + o + 12);
            const uint8_t *q = p + o + 16;
            if (id == 9) {
                uint32_t top = be32(q), left = be32(q + 4);
                uint32_t mv = be32(q + 32), mh = be32(q + 36);
                uint32_t mplanes = be32(q + 72);
                (void)beF64;
                int pos = (top & 1) * 2 + (left & 1);
                if (m.lsW == 0) {
                    m.lsW = (int)mh;
                    m.lsH = (int)mv;
                    m.ls.assign((size_t)mh * mv * 4, 1.0f);
                }
                if ((int)mh == m.lsW && (int)mv == m.lsH) {
                    for (uint32_t i = 0; i < mv * mh; ++i)
                        m.ls[(size_t)i * 4 + pos] = beF32(q + 76 + 4 * (size_t)i * mplanes);
                }
            }
            o += 16 + nbytes;
        }
    }
    return true;
}
