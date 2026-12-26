#pragma once
#include "common/types.hpp"

namespace iv {
inline constexpr int deskSampleCount=15;

// Input is a full camera frame. Inspect the guide and every profile's margin.
// The caller owns the camera continuity, empty X1 and output-off checks.
std::string deskIssue(const cv::Mat& bgr,const Json& cfg);
// Return the median in camera coordinates. Pixels outside the work area
// are zero so a new background never retains the surroundings of the bench.
cv::Mat learnDesk(const std::vector<cv::Mat>& frames,const Json& cfg);
}
