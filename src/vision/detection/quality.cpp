#include "vision/detection/analysis.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>

namespace iv {
using vision_detail::Contour;
using vision_detail::largestBlob;
using vision_detail::median;
using vision_detail::notchEdgeContrast;
using vision_detail::within;

namespace {
// The surface of a smooth nut can have very little texture. Check the two
// boundaries separately on the original grayscale image. A short, sharp
// reflection cannot dominate the median along an entire contour.
constexpr double smoothFaceFloor=5.;
std::optional<double> ringFocusLimit(const cv::Mat& gray,const cv::Mat& visible,
                                     const Contour& outer,const Contour& bore,
                                     double texture,double usableRatio,Json& evidence) {
    cv::Scalar mean,sd;
    cv::meanStdDev(gray,mean,sd,visible);
    evidence["visible_metal_stddev"]=sd[0];
    if(sd[0]<3.) {
        evidence["focus_block"]="texture";
        return {};
    }
    // A vertical or horizontal step of N gray levels gives a response of N.
    auto gradient=[](const cv::Mat& image) {
        cv::Mat dx,dy,magnitude;
        cv::Sobel(image,dx,CV_32F,1,0,3,.25);
        cv::Sobel(image,dy,CV_32F,0,1,3,.25);
        cv::magnitude(dx,dy,magnitude);
        return magnitude;
    };
    const auto sharp=gradient(gray);
    auto along=[](const Contour& contour,const cv::Mat& field) {
        std::vector<double> values;
        values.reserve(contour.size());
        for(auto p:contour) values.push_back(field.at<float>(p));
        return median(std::move(values));
    };
    const double rim=along(outer,sharp),hole=along(bore,sharp);
    evidence["outer_edge_gradient"]=rim;
    evidence["bore_edge_gradient"]=hole;
    if(texture>=10 && sd[0]>=4.5 && rim>=45 && hole>=32) return 10.;

    // Strong contrast alone can survive defocus. A narrow edge loses more
    // gradient on reblurring than a broad one. Compare at the same pixels
    // on each boundary. The blurred copy never enters defect scoring.
    if(usableRatio<.75 || rim<50 || hole<36) {
        evidence["focus_block"]=usableRatio<.75?"visible":rim<50?"outer":"bore";
        return {};
    }
    cv::Mat smoothed,ratio;
    cv::GaussianBlur(gray,smoothed,{},2.);
    const auto coarse=gradient(smoothed);
    cv::divide(sharp,cv::max(coarse,1.),ratio);
    const double outerRatio=along(outer,ratio);
    // A reflective chamfer shifts the peak across the hole boundary.
    // Compare the two medians along the same complete contour, without
    // requiring both peaks to fall on the same pixel of each arc.
    const double boreRatio=hole/std::max(1.,along(bore,coarse));
    evidence["outer_edge_gradient_ratio"]=outerRatio;
    evidence["bore_edge_gradient_ratio"]=boreRatio;
    if(outerRatio<1.38 || boreRatio<1.30) {
        evidence["focus_block"]=outerRatio<1.38?"outer":"bore";
        return {};
    }
    return smoothFaceFloor;
}
} // namespace

std::string Vision::Analysis::checkQuality() {
    const auto& quality=vision.quality_;
    cv::Mat metal=cv::Mat::zeros(gray.size(),CV_8U),lap;
    cv::drawContours(metal,contours,body,cv::Scalar(255),cv::FILLED);
    if(holeIndex>=0) cv::drawContours(metal,contours,holeIndex,cv::Scalar(0),cv::FILLED);
    cv::erode(metal,metal,cv::Mat(),cv::Point(-1,-1),3);
    int count=cv::countNonZero(metal);
    if (!count) return "metal_not_visible";
    cv::Scalar avg,sd;
    cv::Laplacian(gray,lap,CV_32F);
    cv::meanStdDev(lap,avg,sd,metal);
    double focus=sd[0]*sd[0];
    cv::Mat high=(gray>=250) & metal, low=(gray<=5) & metal;
    double saturation=static_cast<double>(cv::countNonZero(high))/count;
    double dark=static_cast<double>(cv::countNonZero(low))/count;
    int secondBright=0;
    const int brightBlob=largestBlob(high,&secondBright),darkBlob=largestBlob(low);
    const int clipped=std::max(brightBlob,darkBlob);
    ev["laplacian_variance"]=focus;
    ev["saturation_ratio"]=saturation;
    ev["dark_ratio"]=dark;
    ev["clipped_area_px2"]=clipped;
    if (motion>quality.at("motion_ratio_max").get<double>() ||
        centerShift>quality.at("center_shift_max_px").get<double>()) return "motion";
    const bool bright=saturation>quality.at("saturation_ratio_max").get<double>();
    const bool shadow=dark>quality.at("dark_ratio_max").get<double>();
    const double maxPatch=quality.at("clipped_area_max_px2").get<double>();
    bool clippedMetal=bright || shadow || clipped>maxPatch;
    double minFocus=quality.at("laplacian_variance_min").get<double>();
    if(profile) {
        // A PIXEL-2 trial can tolerate one marginal measurement, only on
        // the original mask with all three pairs in the selected profile.
        ev["original_laplacian_variance_min"]=minFocus;
        ev["original_clipped_area_max_px2"]=ev["clipped_area_max_px2"]=maxPatch;
        const auto& spans=ev.at("opposite_spans_px");
        // Underexposure can inflate the bore and erode the outer contour.
        // Apply tolerance only within the middle half of the bore interval.
        const double bore=ev.at("hole_diameter_px");
        const auto& diameterRange=vision.reference_.at("hole_diameter_range_px");
        const double lo=diameterRange[0],hi=diameterRange[1],margin=(hi-lo)/4;
        const bool centralBore=bore>=lo+margin && bore<=hi-margin;
        ev["bore_in_tolerance_band"]=centralBore;
        const bool reliable=centralBore && !ev.contains("inner_bore_checks") &&
            !ev.contains("recovery_threshold") && ev.value("isolated_bore",false) &&
            within(area,profile->at("area_range_px2")) && spans.size()==3 && ev.at("edge_residual_px")<=1. &&
            std::all_of(spans.begin(),spans.end(),[&](const Json& span) {
                return within(span.get<double>(),profile->at("flats_range_px"));
            });
        // A sufficiently sharp, deep opening is enough for NG only. Never
        // lower the closed-ring focus limit or raise the cut's glare limit.
        if(notch && !clippedMetal && (notch->needsEdgeCheck ||
           (minFocus==15 && focus>=7 && focus<minFocus))) {
            auto why=checkNotchFocus(focus,minFocus);
            if(!why.empty()) return why;
        }
        const bool largeRing=profile->at("id")=="large" && holeIndex>=0 && !notch;
        if(reliable && minFocus==15 && !bright && !shadow && saturation<=.40 && darkBlob<=maxPatch) {
            if(brightBlob>maxPatch && brightBlob<=maxPatch*1.25 && secondBright<=maxPatch && focus>=minFocus) {
                ev["clipped_area_max_px2"]=maxPatch*1.25;
                ev["quality_tolerance"]="single_bright_patch";
                clippedMetal=false;
            } else if(!clippedMetal && focus<minFocus &&
                      (focus>=13 || (largeRing && focus>=smoothFaceFloor))) {
                checkVisibleFocus(metal,lap,count,focus,saturation,largeRing,minFocus);
            }
        }
        ev["laplacian_variance_min"]=minFocus;
        if(clippedMetal) {
            ev["metal_exposure_cause"]=bright?"bright":shadow?"dark":
                brightBlob>=darkBlob?"bright_patch":"dark_patch";
            return "metal_exposure";
        }
        if(largeRing && focus<minFocus && !ev.contains("focus_block")) {
            if(focus<smoothFaceFloor || ev.value("visible_laplacian_variance",smoothFaceFloor)<smoothFaceFloor)
                ev["focus_block"]="texture";
            else if(saturation>.20 || ev.value("visible_metal_ratio",1.)<.70)
                ev["focus_block"]="visible";
            else
                ev["focus_block"]="geometry";
        }
    }
    if (focus<minFocus) return "blur";
    if (clippedMetal) return "metal_exposure";
    return {};
}

std::string Vision::Analysis::checkNotchFocus(double focus,double& minFocus) {
    const auto& spans=ev.at("opposite_spans_px");
    const double contrast=notchEdgeContrast(gray,notch->evidence,origin);
    ev["notch_edge_contrast"]=contrast;
    const bool sharpChannel=notch->strongChannel && spans.size()==3 &&
        ev.at("edge_residual_px")<=1. && ev.at("direction_coherence")>=.90 && contrast>=115;
    // A dim chamfer can hide part of the bright ring. Count the
    // same 300 rays on the independent refit only with sharp flanks.
    const bool sharpRefit=ev.contains("cut_flat_check") && contrast>=115 &&
        ev.at("edge_residual_px")<=.90 &&
        ev.at("cut_flat_check").at("open_bore_sample").at("ring")>=300;
    if(notch->needsEdgeCheck && !sharpChannel) return "open_boundary";
    if(sharpChannel && minFocus==15 && focus>=7 && focus<minFocus) {
        minFocus=7;
        ev["quality_tolerance"]="notch_channel";
    } else if(!notch->needsEdgeCheck && focus>=12 && focus<minFocus && contrast>=100 &&
              notch->evidence.at("dark_rays")>=10 && (notch->evidence.at("ring_rays")>=300 || sharpRefit) &&
              ev.at("edge_residual_px")<=1.) {
        minFocus=12;
        ev["quality_tolerance"]="notch_edges";
    }
    return {};
}

void Vision::Analysis::checkVisibleFocus(const cv::Mat& metal,const cv::Mat& lap,int count,
                                          double focus,double saturation,bool largeRing,double& minFocus) {
    // The default Laplacian uses the four direct neighbors. Exclude
    // their clipped samples too, including those outside the mask.
    cv::Mat visible;
    cv::inRange(gray,6,249,visible);
    cv::erode(visible,visible,cv::getStructuringElement(cv::MORPH_CROSS,{3,3}));
    visible &= metal;
    const int usable=cv::countNonZero(visible);
    const double usableRatio=static_cast<double>(usable)/count;
    ev["visible_metal_ratio"]=usableRatio;
    if(2*usable<count) return;

    cv::Scalar avg,sd;
    cv::meanStdDev(lap,avg,sd,visible);
    const double visibleFocus=sd[0]*sd[0];
    ev["visible_laplacian_variance"]=visibleFocus;
    if(focus>=13 && visibleFocus>=minFocus) {
        minFocus=13;
        ev["quality_tolerance"]="visible_focus";
        return;
    }
    if(!(largeRing && visibleFocus>=smoothFaceFloor && usableRatio>=.70 && saturation<=.20 &&
         ev.at("edge_residual_px")<=.90 && ev.at("direction_coherence")>=.90 &&
         std::abs(area-expected)<=.10*expected)) return;

    // pose() enforces the recipe's bore offset limit.
    // reliable excludes recovered and rechecked bores.
    // A second offset limit here would misreport pose as blur.
    const double nominal=vision.reference_.at("d0_px");
    const auto& spans=ev.at("opposite_spans_px");
    const bool nearNominal=std::all_of(spans.begin(),spans.end(),[&](const Json& span) {
        return std::abs(span.get<double>()-nominal)<=.06*nominal;
    });
    if(!nearNominal) return;
    const auto limit=ringFocusLimit(gray,visible,contours[body],contours[holeIndex],
                                   std::min(focus,visibleFocus),usableRatio,ev);
    if(limit) {
        minFocus=*limit;
        ev["quality_tolerance"]=minFocus==smoothFaceFloor?"smooth_ring":"ring_edges";
    }
}
} // namespace iv
