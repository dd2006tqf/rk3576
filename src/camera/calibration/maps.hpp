#pragma once
#include "common/types.hpp"

namespace iv {
void cameraMaps(const Json& calibration,cv::Size size,cv::Mat& rectify,cv::Mat* distort=nullptr);
} // namespace iv
