#pragma once
#include "common/types.hpp"

namespace iv {
struct Sample;
namespace detail {struct LayerTrace;}
class Bank {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    explicit Bank(const Json& cfg);
    Bank(const Json& cfg,const Bank& full);
    ~Bank();
    struct Query {
        cv::Mat rows;
        double extractMs=0;
        std::string featureKey;
    };
    Query extract(const AlignedPart& part,detail::LayerTrace* trace=nullptr);
    Scores search(const Query& query) const;
    Scores infer(const AlignedPart& part);
    std::string hash() const;
    int keepPercent() const;
};

Json bankBinding(const Json& cfg);
Json sampledRecipe(Json cfg,const fs::path& directory,const std::string& sampling);
void buildBank(const Json& cfg,const std::vector<Sample>& samples,const fs::path& quarterDir={},
               const cv::Mat& textureArea={},const fs::path& farthestDir={});
} // namespace iv
