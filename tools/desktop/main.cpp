// Desktop tuning tool: run the Nitida pipeline on a burst of DNG files.
//   nitida-desktop [options] out.ppm frame0.dng frame1.dng ...
// Options: --c <wienerC> --spatial <s> --shadows <s> --contrast <c> --sat <s>
//          --sharpen <a> --chroma <c> --ev <captureEv> --max <n frames> --look <0.6|1|1.35>
//          --daykey --daymid --dayhl --dayshadows --daycontrast (luce del giorno, vedi Params)
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "dng.h"
#include "nitida.h"

namespace nitida { extern float kSigmaG, kSigmaRB; }

int main(int argc, char **argv) {
    nitida::Params p;
    p.verbose = true;
    float ev = 0, zoom = 1, look = 1;
    int maxFrames = 100;
    int i = 1;
    for (; i < argc && strncmp(argv[i], "--", 2) == 0; i += 2) {
        std::string k = argv[i];
        float v = (float)atof(argv[i + 1]);
        if (k == "--c") p.wienerC = v;
        else if (k == "--spatial") p.spatialDenoise = v;
        else if (k == "--shadows") p.shadowsBoost = v;
        else if (k == "--contrast") p.contrast = v;
        else if (k == "--sat") p.saturation = v;
        else if (k == "--skinsat") p.skinSaturation = v;
        else if (k == "--sharpen") p.sharpen = v;
        else if (k == "--chroma") p.chromaDenoise = v;
        else if (k == "--clarity") p.clarity = v;
        else if (k == "--daykey") p.dayKey = v;
        else if (k == "--dayhl") p.dayHighlight = v;
        else if (k == "--dayshadows") p.dayShadows = v;
        else if (k == "--daycontrast") p.dayContrast = v;
        else if (k == "--dayknee") p.dayKnee = v;
        else if (k == "--daycap") p.dayGainCap = v;
        else if (k == "--daymid") p.dayMid = v;
        else if (k == "--look") look = v;
        else if (k == "--ev") ev = v;
        else if (k == "--max") maxFrames = (int)v;
        else if (k == "--zoom") zoom = v;
        else if (k == "--sg") nitida::kSigmaG = v;
        else if (k == "--srb") nitida::kSigmaRB = v;
        else { fprintf(stderr, "unknown option %s\n", k.c_str()); return 2; }
    }
    if (argc - i < 2) {
        fprintf(stderr, "usage: %s [options] out.ppm a.dng [b.dng ...]\n", argv[0]);
        return 2;
    }
    std::string out = argv[i++];
    std::vector<DngImage> imgs;
    for (; i < argc && (int)imgs.size() < maxFrames; ++i) {
        DngImage d;
        std::string err;
        if (!readDng(argv[i], d, err)) {
            fprintf(stderr, "%s: %s\n", argv[i], err.c_str());
            return 1;
        }
        imgs.push_back(std::move(d));
    }
    nitida::RawMeta meta = imgs[0].meta;
    meta.captureEv = ev;
    fprintf(stderr, "%zu frames %dx%d cfa=%d%d%d%d black=%.0f white=%.0f wb=%.3f,%.3f,%.3f iso=%.0f exp=%.4fs\n",
            imgs.size(), meta.width, meta.height, meta.cfa[0], meta.cfa[1], meta.cfa[2], meta.cfa[3], meta.black[0],
            meta.white, meta.wb[0], meta.wb[1], meta.wb[2], meta.iso, meta.exposureS);
    fprintf(stderr, "noise S=%.3g O=%.3g, lens shading %dx%d, ccm row0 %.3f %.3f %.3f\n", meta.noiseS, meta.noiseO,
            meta.lsW, meta.lsH, meta.ccm[0], meta.ccm[1], meta.ccm[2]);
    std::vector<nitida::Frame> frames;
    for (auto &d : imgs) frames.push_back({d.pixels.data(), meta.width});
    nitida::Output o;
    bool ok;
    nitida::applyLook(p, look);
    if (zoom > 1.01f) {
        nitida::ZoomRequest z;
        z.cropW = meta.width / zoom;
        z.cropH = meta.height / zoom;
        z.cropX = (meta.width - z.cropW) / 2;
        z.cropY = (meta.height - z.cropH) / 2;
        float s = std::min(zoom, 2.0f);
        z.outW = ((int)(z.cropW * s)) & ~1;
        z.outH = ((int)(z.cropH * s)) & ~1;
        ok = nitida::processBurstZoom(frames, meta, p, z, o);
    } else {
        ok = nitida::processBurst(frames, meta, p, o);
    }
    fprintf(stderr, "%s", o.log.c_str());
    if (!ok) return 1;
    FILE *f = fopen(out.c_str(), "wb");
    fprintf(f, "P6\n%d %d\n255\n", o.width, o.height);
    fwrite(o.rgb.data(), 1, o.rgb.size(), f);
    fclose(f);
    fprintf(stderr, "wrote %s (orientation tag %d)\n", out.c_str(), imgs[0].orientation);
    return 0;
}
