#pragma once
#include "vision/vision.hpp"

namespace iv {
cv::Mat drawPose(const cv::Mat& raw,const Vision& vision,const AlignedPart& part);
void markDefects(Result& result,const Vision& vision,const AlignedPart& part);
}
