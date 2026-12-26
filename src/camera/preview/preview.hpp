#pragma once
#include "common/types.hpp"

namespace iv {
// 配置页只需要校正后的预览图，不持有检测器。
cv::Mat correctedPreview(const cv::Mat& bgr,const Json& roiSection);
// 预览按原图青框测量，与检测时校正、扩边后的区域分开。
std::optional<double> previewGrayMean(const cv::Mat& bgr, const Json& roi);
}
