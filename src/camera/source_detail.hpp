#pragma once
#include "camera/source.hpp"

namespace iv::source_detail {
std::unique_ptr<Source> openUvc(const Json& config);
std::unique_ptr<Source> openReplay(const fs::path& input);
} // namespace iv::source_detail
