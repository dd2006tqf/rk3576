#pragma once
#include "common/types.hpp"
#include <array>

namespace iv::detail {
constexpr int featureWidth = 384;
using Layers = std::array<cv::Mat, 2>; // C × (H*W), CV_32F
// OpenCV 编码 PNG 用 BGR，运行时在此共同采样步骤后再转 RGB。
cv::Mat featureImage(const cv::Mat& bgr,int side);

struct LayerTrace {
    Layers layers; // l2, l3 before pooling, contiguous float32 in CHW order
    Json metadata = Json::object();
};

class FeatureNet {
public:
    virtual ~FeatureNet() = default;
    cv::Mat extract(const cv::Mat& bgr, const std::vector<cv::Point>& cells,
                    LayerTrace* trace = nullptr);
    const Json& info() const { return info_; }

protected:
    using RunTimes = std::array<Clock::time_point,2>;
    FeatureNet(int size, const char* backend) : size_(size), backend_(backend) {}
    int size_;
    Json info_;

private:
    const char* backend_;
    virtual Layers run(const cv::Mat& rgb, RunTimes* times) = 0;
    virtual Json tensorInfo(int layer) const = 0;
};

std::unique_ptr<FeatureNet> loadFeatures(const std::string& backend,
                                        const fs::path& model, int inputPx);
} // namespace iv::detail
