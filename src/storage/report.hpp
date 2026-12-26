#pragma once
#include <cstdint>
#include <string>

namespace iv {
enum class Report { Inspections,Cycles,Performance,Capture,Rework };
struct Filter {
    int64_t begin=0, end=INT64_MAX;
    std::string result, id, part, version;
    int page=0;
};
} // namespace iv
