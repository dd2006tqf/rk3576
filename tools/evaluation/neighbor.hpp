#pragma once
#include "common/types.hpp"

namespace iv {
class NeighborImages {
public:
    explicit NeighborImages(const Json& cfg);
    ~NeighborImages();
    Json save(const fs::path& dir,const cv::Mat& aligned,const Json& bankEvidence);
private:
    struct Sources;
    Json config;
    std::unique_ptr<Sources> sources;
};
}
