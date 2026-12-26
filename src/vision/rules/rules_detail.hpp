#pragma once
#include "vision/rules/rules.hpp"
#include <array>

namespace iv::rules_detail {
inline constexpr int rays=720;
inline constexpr double step=2*CV_PI/rays;
inline constexpr double center=255.5;
inline constexpr const char* channels[]={"scratch","dent","chip"};
using Profile=std::array<double,rays>;
struct Shape { Profile inner,outer; };

struct FitImage {
    cv::Mat gray,mask;
};

struct ChannelScores {
    double values[3]={};
    double localLimit=0; // 仅局部缺口触发时替换主轮廓阈值。
};

Shape measure(const cv::Mat& mask);
double quantile(Profile values,int index);
double sensorScale(const Json& binding);
void scoreEdges(const AlignedPart& part,const cv::Mat& gray,const Json& bundle,
                int run,double k,ChannelScores& scores,Scores& out);

cv::Mat textureMask(const Json& bundle);
Json pixelThresholds(const std::vector<FitImage>& fit,const cv::Mat& texture,const Json& bundle);
Scores scorePart(const AlignedPart& part,const Json& bundle,const cv::Mat& templ,const cv::Mat& texture);
} // namespace iv::rules_detail
