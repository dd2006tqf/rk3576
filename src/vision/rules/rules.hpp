#pragma once
#include "common/types.hpp"

namespace iv {
struct Sample;
struct NeedsReview : std::runtime_error { using std::runtime_error::runtime_error; };

class Rules {
public:
    explicit Rules(const Json& cfg);
    Scores infer(const AlignedPart& part);
    struct Radius { double expectedInner,inner,expectedOuter,outer; };
    std::vector<Radius> edgeRadii(const cv::Mat& mask) const;
    std::string hash() const { return hash_; }

private:
    Json bundle_;
    std::string hash_;
    cv::Mat template_, texture_;
};

void buildRules(const Json& cfg,const std::vector<Sample>& samples,const cv::Mat& textureArea={});
} // namespace iv
