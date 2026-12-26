#pragma once
#include "common/types.hpp"

namespace iv {
struct Sample {
    std::string id, part, split, label, recipe;
    fs::path image, mask;
    bool primary=false;
    double angleDeg=0;
    std::string lighting;
};
} // namespace iv
