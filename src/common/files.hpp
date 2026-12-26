#pragma once
#include "common/types.hpp"

namespace iv {
std::string uid();
std::string sha256(const std::string& bytes);
std::string fileHash(const fs::path& path);
Json readJson(const fs::path& path);
void writeAtomic(const fs::path& path, const std::string& bytes);
void syncDir(const fs::path& path);
void writePng(const fs::path& path, const cv::Mat& image);
} // namespace iv
