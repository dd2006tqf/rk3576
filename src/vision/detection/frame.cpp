#include "vision/background/desk_profiles.hpp"
#include "vision/detection/analysis.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace iv {
using vision_detail::largestBlob;
using vision_detail::within;

int vision_detail::largestBlob(const cv::Mat& mask,int* runnerUp) {
    cv::Mat labels,stats,centroids;
    int n=cv::connectedComponentsWithStats(mask,labels,stats,centroids,8);
    int largest=0,second=0;
    for (int i=1;i<n;++i) {
        const int area=stats.at<int>(i,cv::CC_STAT_AREA);
        second=std::max(second,std::min(largest,area));
        largest=std::max(largest,area);
    }
    if(runnerUp) *runnerUp=second;
    return largest;
}

namespace {
double changed(const cv::Mat& a, const cv::Mat& b, double delta, cv::Mat& mask) {
    cv::absdiff(a,b,mask);
    cv::threshold(mask,mask,delta,255,cv::THRESH_BINARY);
    return static_cast<double>(cv::countNonZero(mask))/mask.total();
}

// The outer band normally sees the desk even when the nut is present.
// A median prevents a bright flat crossing one side from changing the
// estimated illumination. No frame is blended into the saved reference.
int deskShift(const cv::Mat& gray,const cv::Mat& reference) {
    const int border=std::max(1,std::min(gray.cols,gray.rows)/10);
    std::array<int,511> counts{};
    int count=0;
    for(int y=0;y<gray.rows;y+=2) {
        const auto *a=gray.ptr<uchar>(y),*b=reference.ptr<uchar>(y);
        for(int x=0;x<gray.cols;x+=2) {
            if(x>=border && x<gray.cols-border && y>=border && y<gray.rows-border) continue;
            ++counts[255+a[x]-b[x]];
            ++count;
        }
    }
    int half=count/2;
    for(int i=0;i<=510;++i) if((half-=counts[i])<0) return i-255;
    return 0;
}
} // namespace

void Vision::applyDesk(const DeskReference& desk) {
    deskSlot_=desk.slot;
    deskHash_=desk.digest;
    if(deskSlot_=="factory") background_=originalDesk_;
    else {
        // cvtColor may reuse its output. Never overwrite the shared factory
        // buffer or the immutable snapshot seen by a paused preview.
        cv::Mat gray;
        cv::cvtColor(region(desk.bgr),gray,cv::COLOR_BGR2GRAY);
        background_=std::move(gray);
    }
    deskMean_=cv::mean(background_)[0];
    for(auto& alt:alternatives_) alt.applyDesk(desk);
}

void Vision::setDesk(const DeskReference& desk) {
    if(specs_.empty() || (desk.slot!="factory" &&
       (!deskSlot(desk.slot) || desk.bgr.type()!=CV_8UC3 || desk.bgr.size()!=size_ || desk.digest.size()!=64)))
        throw std::invalid_argument("底板与当前检测区不匹配");
    auto changed=*this;
    changed.applyDesk(desk);
    changed.reset();
    *this=std::move(changed);
}

void Vision::reset() {
    for(auto& alt:alternatives_) alt.reset();

    previous_.release();
    previousCenter_.reset();
}

cv::Mat Vision::foreground(const cv::Mat& gray,Json& ev) const {
    cv::Mat binary;
    bool otsu=segmentation_.at("method")=="otsu";
    int method=segmentation_.at("polarity")=="bright" ? cv::THRESH_BINARY : cv::THRESH_BINARY_INV;
    ev["segmentation_threshold"]=cv::threshold(gray,binary,otsu ? 0. : segmentation_.at("threshold").get<double>(),
                                              255,method | (otsu ? cv::THRESH_OTSU : 0));
    return binary;
}

std::string Vision::Analysis::checkExposure(const cv::Mat& bgr) {
    corrected=vision.region(bgr);
    if (vision.rectify_.empty()) ev["coordinate_space"]="raw_pixels";
    cv::cvtColor(corrected,gray,cv::COLOR_BGR2GRAY);
    mean=cv::mean(gray)[0];
    ev["frame_mean"]=mean;
    if(!vision.deskHash_.empty()) {
        ev["desk_slot"]=vision.deskSlot_;
        ev["desk_sha256"]=vision.deskHash_;
    }
    auto limits=vision.quality_.at("frame_mean_range");
    if(learned) {
        // Permit a dark support, not a blacked-out camera. Face exposure,
        // sharpness and all scoring still use the original sensor values.
        limits[0]=std::clamp(cvRound(vision.deskMean_*.5),8,limits[0].get<int>());
        ev["desk_mean"]=vision.deskMean_;
    }
    if (!within(mean,limits)) {
        ev["frame_mean_range"]=limits;
        ev["exposure_side"]=mean<limits[0].get<double>()?"dark":"bright";
        vision.reset();
        return "frame_exposure";
    }

    // Keep the current pixels even when later checks reject this frame.
    // Only a successful pose estimate will supply the new center.
    if (!vision.previous_.empty()) {
        motion=changed(gray,vision.previous_,vision.quality_.at("motion_delta").get<double>(),diff);
        ev["motion_ratio"]=motion;
    }
    last=vision.previousCenter_;
    vision.previous_=gray;
    vision.previousCenter_.reset();
    return {};
}

std::string Vision::Analysis::checkPresence() {
    const auto& quality=vision.quality_;
    double fraction;
    cv::Mat localChange;
    if(learned) {
        const int shift=deskShift(gray,vision.background_);
        ev["background_shift"]=shift;
        if(std::abs(shift)>55) return "desk_mismatch";
        cv::add(vision.background_,cv::Scalar::all(shift),adjusted);
        cv::absdiff(gray,adjusted,localChange);
        // Include bright metal on a light grey support even when its
        // absolute difference from the empty reference is below 85.
        const double level=vision.segmentation_.at("threshold");
        const double delta=std::clamp(.65*(level-vision.deskMean_-shift),25.,85.);
        ev["desk_delta"]=delta;
        diff=(localChange>delta) | (gray>level);
        fraction=double(cv::countNonZero(diff))/gray.total();
    } else fraction=changed(gray,vision.background_,quality.at("foreground_delta").get<double>(),diff);
    ev["foreground_ratio"]=fraction;
    if (fraction<=quality.at("empty_ratio_max").get<double>()) {
        // Only the clear-table veto uses common-mode compensation. Never
        // adapt the reference to a stationary object or relax part inspection.
        if (quality.contains("empty_blob_max_px2")) {
            if(!learned) {
                cv::Mat local;
                cv::subtract(gray,vision.background_,local,cv::noArray(),CV_16S);
                const cv::Scalar shift=cv::mean(local);
                ev["background_shift"]=shift[0];
                cv::absdiff(local,shift,localChange);
            }
            double localDelta=quality.at("empty_local_delta");
            if(learned) localDelta=std::min(localDelta,std::max(12.,.45*vision.deskMean_));
            const cv::Mat occupied=diff | vision.foreground(gray,ev) | (localChange>localDelta);
            const int blob=cv::countNonZero(occupied) ? largestBlob(occupied) : 0;
            ev["foreground_blob_px2"]=blob;
            if (blob>quality.at("empty_blob_max_px2").get<int>())
                return "uncertain_presence";
        }
        ob.empty=true;
        return "empty";
    }
    if (fraction<quality.at("present_ratio_min").get<double>()) return "uncertain_presence";
    ob.present=true;
    return {};
}
} // namespace iv
