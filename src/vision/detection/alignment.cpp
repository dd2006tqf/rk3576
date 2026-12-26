#include "vision/detection/analysis.hpp"
#include <opencv2/imgproc.hpp>

namespace iv {
using vision_detail::Point;
using vision_detail::deg;
namespace {
const cv::Size canvas(512,512);

Json matrix(const cv::Mat& a) {
    return Json::array({{a.at<double>(0,0),a.at<double>(0,1),a.at<double>(0,2)},
                        {a.at<double>(1,0),a.at<double>(1,1),a.at<double>(1,2)}});
}
} // namespace

cv::Mat Vision::region(const cv::Mat& bgr) const {
    if (rectify_.empty()) return bgr(roi_);
    cv::Mat corrected;
    cv::remap(bgr,corrected,rectify_(roi_),cv::Mat(),cv::INTER_LINEAR);
    return corrected;
}

AlignedPart Vision::fixedCrop(const cv::Mat& bgr,cv::Mat& originalBinary) const {
    if(bgr.type()!=CV_8UC3 || bgr.size()!=size_) throw std::runtime_error("相机图像尺寸或类型错误");
    cv::Mat corrected=region(bgr),gray;
    cv::cvtColor(corrected,gray,cv::COLOR_BGR2GRAY);
    AlignedPart part;
    part.correctedSize=size_;
    originalBinary=foreground(gray,part.evidence);
    const Point full(roi_.x+(roi_.width-1)*.5,roi_.y+(roi_.height-1)*.5);
    part.A=(cv::Mat_<double>(2,3)<<scale_,0.,255.5-scale_*full.x,0.,scale_,255.5-scale_*full.y);
    cv::invertAffineTransform(part.A,part.Ai);
    cv::Mat local=part.A.clone();
    local.at<double>(0,2)+=scale_*roi_.x;
    local.at<double>(1,2)+=scale_*roi_.y;
    cv::warpAffine(originalBinary,part.mask,local,canvas,cv::INTER_NEAREST);
    cv::warpAffine(corrected,part.bgr,local,canvas,cv::INTER_LINEAR);
    part.evidence.update({{"A",matrix(part.A)},{"Ai",matrix(part.Ai)},{"scale",scale_},
                          {"center_px",{full.x,full.y}},{"theta_deg",0.},{"calib_id",calibrationId_},
                          {"px_per_mm_aligned",pixelsPerMm_>0?Json(pixelsPerMm_):Json(nullptr)}});
    return part;
}

std::string Vision::Analysis::align() {
    AlignedPart part;
    part.correctedSize=vision.size_;
    part.A=cv::getRotationMatrix2D(cv::Point2f(full),theta/deg,vision.scale_);
    part.A.at<double>(0,2)+=255.5-full.x;
    part.A.at<double>(1,2)+=255.5-full.y;
    cv::invertAffineTransform(part.A,part.Ai);
    cv::Mat local=part.A.clone();
    for (int row=0;row<2;++row)
        local.at<double>(row,2)+=local.at<double>(row,0)*origin.x+local.at<double>(row,1)*origin.y;
    cv::warpAffine(binary,part.mask,local,canvas,cv::INTER_NEAREST);
    cv::Mat connected=part.mask.clone();
    if (connected.at<uchar>(256,256)!=0) return "hole_not_visible";
    cv::Rect holeBounds;
    cv::floodFill(connected,{256,256},cv::Scalar(128),&holeBounds);
    const bool open=holeBounds.x<=0 || holeBounds.y<=0 || holeBounds.br().x>=512 || holeBounds.br().y>=512;
    if(open!=notch.has_value()) return "open_boundary";
    cv::warpAffine(corrected,part.bgr,local,canvas,cv::INTER_LINEAR);
    ev["A"]=matrix(part.A);
    ev["Ai"]=matrix(part.Ai);
    ev["corrected_size"]={vision.size_.width,vision.size_.height};
    ev["scale"]=vision.scale_;
    ev["calib_id"]=vision.calibrationId_;
    ev["px_per_mm_aligned"]=vision.pixelsPerMm_>0 ? Json(vision.pixelsPerMm_) : Json(nullptr);
    ob.good=true;
    part.evidence=ev;
    ob.part=std::move(part);
    return {};
}

cv::Mat Vision::project(const AlignedPart& p, const cv::Mat& image) const {
    if (image.empty() || image.size()!=canvas || p.correctedSize!=size_)
        throw std::runtime_error("Invalid canvas or projection size");
    cv::Mat corrected,original;
    cv::warpAffine(image,corrected,p.Ai,size_,cv::INTER_LINEAR);
    if (distort_.empty()) return corrected;
    cv::remap(corrected,original,distort_,cv::Mat(),cv::INTER_LINEAR);
    return original;
}

cv::Mat Vision::alignMask(const AlignedPart& p, const cv::Mat& original) const {
    if (original.type()!=CV_8UC1 || original.size()!=size_ || p.correctedSize!=size_)
        throw std::runtime_error("Invalid annotation mask");
    cv::Mat corrected,aligned;
    if (rectify_.empty()) corrected=original;
    else cv::remap(original,corrected,rectify_,cv::Mat(),cv::INTER_NEAREST);
    cv::warpAffine(corrected,aligned,p.A,canvas,cv::INTER_NEAREST);
    return aligned;
}
} // namespace iv
