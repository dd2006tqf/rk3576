#include "vision/recipe.hpp"
#include "common/files.hpp"
#include "camera/calibration/maps.hpp"
#include "vision/detection/analysis.hpp"
#include "common/config.hpp"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>

namespace iv {
using vision_detail::within;
namespace {
double value(const Json& config, const char* field, double lo, double hi) {
    auto it=config.find(field);
    if (it==config.end() || !it->is_number() ||
        !(it->get<double>()>=lo && it->get<double>()<=hi))
        throw std::runtime_error(std::string("Missing or invalid imaging parameter ")+field);
    return it->get<double>();
}

void requireRange(const Json& j, const char* key, double lo, double hi) {
    const auto& r=j.at(key);
    if (!r.is_array() || r.size()!=2 || !r[0].is_number() || !r[1].is_number() ||
        !(r[0]>=lo && r[1]<=hi && r[0]<r[1]))
        throw std::runtime_error(std::string("Invalid [minimum,maximum] for ")+key);
}

void checkParameters(const Json& q, const Json& ref, const Json& seg, const cv::Rect& roi) {
    double area=roi.area(), span=std::hypot(roi.width,roi.height);
    requireRange(q,"frame_mean_range",0,255);
    for (auto key: {"foreground_delta","motion_delta"}) value(q,key,1,254);
    for (auto key: {"motion_ratio_max","saturation_ratio_max","dark_ratio_max"})
        value(q,key,0,1);
    if (value(q,"empty_ratio_max",0,1)>=value(q,"present_ratio_min",0,1))
        throw std::runtime_error("Empty and occupied foreground limits overlap");
    if (q.contains("empty_blob_max_px2") || q.contains("empty_local_delta")) {
        if (!q.contains("empty_blob_max_px2") || !q.at("empty_blob_max_px2").is_number_integer() ||
            seg.at("method")!="fixed")
            throw std::runtime_error("Empty-table blob guard needs an integer area and fixed segmentation");
        value(q,"empty_blob_max_px2",1,area*q.at("empty_ratio_max").get<double>());
        value(q,"empty_local_delta",1,q.at("foreground_delta").get<double>());
    }
    value(q,"clipped_area_max_px2",0,area);
    value(q,"center_shift_max_px",0,span);
    value(q,"laplacian_variance_min",0,1e9);
    double d=value(ref,"d0_px",1,std::min(roi.width,roi.height));
    requireRange(ref,"hole_diameter_range_px",1,d);
    value(ref,"outer_area_px2",1,area);
    value(ref,"center_offset_max_px",0,span);
    value(ref,"edge_residual_max_px",0,d);
    value(ref,"hole_offset_max_px",0,d);
    value(ref,"direction_coherence_min",0,1);
    if (seg.at("polarity")!="bright" && seg.at("polarity")!="dark")
        throw std::runtime_error("Expected bright or dark foreground");
    if (seg.at("method")=="fixed") value(seg,"threshold",0,254);
    else if (seg.at("method")!="otsu") throw std::runtime_error("Expected otsu or fixed threshold");
}
} // namespace

Vision::Vision(const Json& cfg) {
    const auto& cam=cfg.at("camera");
    size_=cv::Size(cam.at("width").get<int>(),cam.at("height").get<int>());
    const auto r=cfg.at("roi_xywh").get<std::vector<int>>();
    if (size_.width<=0 || size_.height<=0 || size_.width>=32767 || size_.height>=32767 ||
        r.size()!=4 || r[0]<0 || r[1]<0 || r[2]<3 || r[3]<3 ||
        r[0]>size_.width-r[2] || r[1]>size_.height-r[3])
        throw std::runtime_error("Invalid camera size or corrected ROI");
    roi_=cv::Rect(r[0],r[1],r[2],r[3]);
    const auto& align=cfg.at("alignment");
    if (align.at("canvas_px")!=512) throw std::runtime_error("Alignment canvas must be 512");
    quality_=cfg.at("gate").at("quality");
    hexagon_=align.value("contour_model","")=="hexagon-v2";
    if (align.contains("contour_model") && !hexagon_) throw std::invalid_argument("Unknown contour model");
    reference_=align.at("reference");
    segmentation_=align.at("segmentation");
    checkParameters(quality_,reference_,segmentation_,roi_);
    scale_=value(align,"across_flats_px",1,440)/reference_.at("d0_px").get<double>();
    if (bench(cfg)) {
        // 台架只用传感器像素。没有标定图时不建立镜头映射，也不换算毫米。
        if (!hexagon_ || cfg.at("mode")!="rules" ||
            !cfg.at("calibration_file").is_null() || !cfg.at("calibration_sha256").is_null())
            throw std::invalid_argument("台架要求未标定的六角像素配方");
    } else {
        fs::path calibration=cfg.at("calibration_file").get<std::string>();
        calibrationId_=fileHash(calibration);
        if (calibrationId_!=cfg.at("calibration_sha256"))
            throw std::runtime_error("Calibration hash mismatch");
        auto c=readJson(calibration);
        cameraMaps(c,size_,rectify_,&distort_);
        if (c.contains("px_per_mm") && !c.at("px_per_mm").is_null())
            pixelsPerMm_=scale_*value(c,"px_per_mm",1e-6,1e6);
    }
    if(cfg.contains("bench_specs")) {
        specs_=cfg.at("bench_specs");
        if(!bench(cfg) || cfg.value("version","")!="PIXEL-2" ||
           !specs_.is_array() || specs_.size()<2 || specs_.size()>8 ||
           specs_.front().at("id")!="small")
            throw std::invalid_argument("多规格配置应以小规格为基准");
        double upper=0;
        std::vector<std::string> ids;
        for(const auto& spec:specs_) {
            auto sub=specRecipe(cfg,spec);
            if(spec.contains("outline_recovery") &&
               (spec.at("outline_recovery")!="otsu-review-v1" ||
                segmentation_.at("method")!="fixed" || segmentation_.at("polarity")!="bright"))
                throw std::invalid_argument("轮廓恢复仅支持明亮前景和固定主阈值");
            auto id=spec.at("id").get<std::string>();
            const auto& ref=sub.at("alignment").at("reference");
            const double expected=ref.at("outer_area_px2"),d0=ref.at("d0_px");
            requireRange(spec,"area_range_px2",0.7*expected-1e-6,1.3*expected+1e-6);
            requireRange(spec,"flats_range_px",1,std::min(roi_.width,roi_.height));
            const auto& range=spec.at("area_range_px2");
            if(range[0]<=upper || !within(expected,range) || !within(d0,spec.at("flats_range_px")) ||
               spec.at("label").get<std::string>().empty() || id=="unknown" ||
               std::find(ids.begin(),ids.end(),id)!=ids.end())
                throw std::invalid_argument("规格编号重复、面积区间重叠或参考尺寸不匹配");
            upper=range[1].get<double>();
            ids.push_back(id);
            if(id!="small") alternatives_.emplace_back(sub);
        }
    }
    fs::path background=cfg.at("background_file").get<std::string>();
    if (fileHash(background)!=cfg.at("background_sha256"))
        throw std::runtime_error("Clear-table reference hash mismatch");
    auto bgr=cv::imread(background.string(),cv::IMREAD_COLOR | cv::IMREAD_IGNORE_ORIENTATION);
    if (bgr.size()!=size_) throw std::runtime_error("Missing or wrong-sized clear-table image");
    cv::cvtColor(region(bgr),background_,cv::COLOR_BGR2GRAY);
    originalDesk_=background_;
    if (!within(cv::mean(background_)[0],quality_.at("frame_mean_range")))
        throw std::runtime_error("Empty reference outside permitted exposure");
}
} // namespace iv
