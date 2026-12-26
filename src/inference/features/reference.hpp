#pragma once
#include "common/types.hpp"

namespace iv {
void registerReference(const fs::path& directory);

class Reference {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    explicit Reference(const fs::path& directory);
    ~Reference();
    static std::vector<float> input(const cv::Mat& fullBgr);
    Scores infer(const cv::Mat& fullBgr);
    Scores inferTensor(std::vector<float> rgb);
};
} // namespace iv
