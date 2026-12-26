#include "vision/background/desk_sample.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>

namespace iv {
namespace {
cv::Rect deskRegion(const cv::Mat& image,const Json& cfg) {
    const auto& camera=cfg.at("camera");
    if(image.empty() || image.type()!=CV_8UC3 || image.cols!=camera.at("width") ||
       image.rows!=camera.at("height")) return {};
    const auto r=cfg.at("roi_xywh").get<std::vector<int>>();
    int pad=0;
    for(const auto& spec:cfg.at("bench_specs")) {
        const int margin=spec.value("padding_px",0);
        if(margin<0 || margin>64) return {};
        pad=std::max(pad,margin);
    }
    if(r.size()!=4 || r[2]<3 || r[3]<3 || r[0]<pad || r[1]<pad ||
       r[0]>image.cols-pad-r[2] || r[1]>image.rows-pad-r[3]) return {};
    return {r[0]-pad,r[1]-pad,r[2]+2*pad,r[3]+2*pad};
}

bool hasPatch(const cv::Mat& mask,int area) {
    if(cv::countNonZero(mask)<area) return false;
    cv::Mat labels,stats,centers;
    const int n=cv::connectedComponentsWithStats(mask,labels,stats,centers);
    for(int i=1;i<n;++i)
        if(stats.at<int>(i,cv::CC_STAT_AREA)>=area) return true;
    return false;
}

// A median alone would learn a stationary nut. Reject compact highlights,
// strong structures and coloured obstructions without using the old desktop.
// Blur only the tests, never the stored image. The local contrast window
// covers a metal rim while following slow illumination gradients.
std::string checkDesk(const cv::Mat& roi,const Json& cfg,cv::Mat& luma) {
    cv::Mat smooth,ycc;
    cv::blur(roi,smooth,{5,5},cv::Point(-1,-1),cv::BORDER_REPLICATE|cv::BORDER_ISOLATED);
    cv::cvtColor(smooth,ycc,cv::COLOR_BGR2YCrCb);
    cv::extractChannel(ycc,luma,0);
    const auto mean=cv::mean(luma)[0];
    if(mean<12 || cv::countNonZero(luma<5)>.05*luma.total())
        return "底板过暗，请增加散射光后再学习";
    if(mean>165 || hasPatch(luma>cfg.at("alignment").at("segmentation").at("threshold").get<double>(),96))
        return "请取走螺母，避开反光或过亮的底板";
    cv::Mat local,delta,channels[3];
    cv::blur(ycc,local,{45,45});
    cv::absdiff(local,ycc,delta);
    cv::split(delta,channels);
    // Even a low-contrast metal ring leaves a large coherent departure
    // from its surroundings. Allow short, disconnected wood grain instead.
    if(hasPatch((channels[0]>18)|(channels[1]>12)|(channels[2]>12),144) ||
       hasPatch(channels[0]>10,600) ||
       hasPatch((luma<mean-42)|(luma>mean+42),256))
        return "青框或周边有明显遮挡、阴影或杂物，请清空后再学习";
    cv::Mat warm;
    cv::inRange(ycc,cv::Scalar(0,143,0),cv::Scalar(255,255,116),warm);
    // Brown wood itself can be warm. Compare it to the surrounding rim
    // so a stationary hand on a neutral support is still rejected.
    if(cv::countNonZero(warm)>=512) {
        const int pad=std::max(1,std::min(ycc.cols,ycc.rows)/10);
        cv::Mat border(ycc.size(),CV_8U,cv::Scalar(255));
        border(cv::Rect(pad,pad,ycc.cols-2*pad,ycc.rows-2*pad)).setTo(0);
        const auto baseline=cv::mean(ycc,border);
        cv::absdiff(ycc,baseline,delta);
        cv::split(delta,channels);
        if(hasPatch(warm & ((channels[1]>10)|(channels[2]>10)),512))
            return "检测到大块偏色，请移开手和有色物品后再学习";
    }
    return {};
}
}

std::string deskIssue(const cv::Mat& bgr,const Json& cfg) {
    const auto rect=deskRegion(bgr,cfg);
    if(rect.empty()) return "背景图尺寸或检测区与当前配方不符";
    cv::Mat luma;
    return checkDesk(bgr(rect),cfg,luma);
}

cv::Mat learnDesk(const std::vector<cv::Mat>& frames,const Json& cfg) {
    if(frames.size()!=deskSampleCount) throw std::runtime_error("空台采样未完成，请重新学习");
    const auto rect=deskRegion(frames.front(),cfg);
    cv::Mat first;
    std::array<cv::Mat,deskSampleCount> images;
    for(int i=0;i<deskSampleCount;++i) {
        if(rect.empty() || deskRegion(frames[i],cfg)!=rect)
            throw std::runtime_error("空台采样图像或检测区尺寸异常");
        images[i]=frames[i](rect);
        cv::Mat gray;
        auto issue=checkDesk(images[i],cfg,gray);
        if(!issue.empty()) throw std::runtime_error(issue);
        if(!i) first=gray;
        else {
            // Compare to the first frame, not the previous frame. A slowly
            // moving hand or exposure ramp can pass every adjacent pair.
            cv::Mat change;
            cv::absdiff(first,gray,change);
            if(cv::mean(change)[0]>6 || hasPatch(change>16,96))
                throw std::runtime_error("画面或亮度仍在变化，请保持空台，稳定后重新学习");
        }
    }
    cv::Mat result=cv::Mat::zeros(frames.front().size(),CV_8UC3);
    auto out=result(rect);
    for(int y=0;y<rect.height;++y) {
        std::array<const uchar*,deskSampleCount> row;
        for(int i=0;i<deskSampleCount;++i) row[i]=images[i].ptr(y);
        auto* dst=out.ptr(y);
        for(int x=0;x<3*rect.width;++x) {
            std::array<uchar,deskSampleCount> values;
            for(int i=0;i<deskSampleCount;++i) values[i]=row[i][x];
            auto mid=values.begin()+deskSampleCount/2;
            std::nth_element(values.begin(),mid,values.end());
            dst[x]=*mid;
        }
    }
    auto issue=deskIssue(result,cfg);
    if(!issue.empty()) throw std::runtime_error(issue);
    return result;
}
}
