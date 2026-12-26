#pragma once
#include "common/types.hpp"

class QWidget;
namespace iv {
std::optional<cv::Rect> chooseRoi(QWidget* parent,const cv::Mat& bgr,const Json& area,bool corrected);
}
