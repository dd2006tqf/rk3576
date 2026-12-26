#pragma once
#include "inference/features/tiles.hpp"
#include <array>
#include <utility>

namespace iv::bank_detail {
struct Settings {
    fs::path directory;
    std::string backend, network, method, sampling;
    int input, band, keep, minFit, minVal;
    unsigned seed;
    Json binding;
    detail::TileLayout layout;

    explicit Settings(const Json& cfg);
    std::array<std::string,7> artifacts() const;

    // 校准和运行时必须用相同的阈值边界，尤其是分数恰好等于阈值时。
    const char* comparison() const { return method=="MAD" ? ">=" : ">"; }
    bool rejects(double score,double threshold) const {
        return method=="MAD" ? score>=threshold : score>threshold;
    }
};

struct SpatialBank {
    cv::Mat mask, rows;
    detail::TileCells geometry;
    Json index = Json::array();

    SpatialBank(cv::Mat region,const detail::TileLayout& layout)
        :mask(std::move(region)),geometry(layout,mask) {}

    SpatialBank quarter(const Settings& s,Json& trace) const;
    void checkSelection(const Json& trace,unsigned seed,size_t fitCount) const;

    void prepare();
    Scores search(const cv::Mat& features) const;

private:
    std::vector<double> norms;
    std::vector<int> stratified(unsigned seed) const;
    std::vector<int> farthest(unsigned seed,Json& trace) const;
};

Json calibrate(const Settings& s,const Json& scores,const Json& counts);
} // namespace iv::bank_detail
