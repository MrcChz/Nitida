#pragma once
#include <string>
#include <vector>

#include "nitida.h"

struct DngImage {
    nitida::RawMeta meta;
    std::vector<uint16_t> pixels;
    int orientation = 1;  // TIFF orientation
};

bool readDng(const std::string &path, DngImage &img, std::string &err);
