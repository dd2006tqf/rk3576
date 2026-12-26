#include "vision/detection/analysis.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>

namespace iv {
using vision_detail::Point;
using vision_detail::largestBlob;
using vision_detail::notchEdgeContrast;
using vision_detail::within;

Observation Vision::observeOne(const cv::Mat& bgr,const Json* profile) {
    if (bgr.type()!=CV_8UC3 || bgr.size()!=size_) {
        reset();
        throw std::runtime_error("Bad camera frame size or type");
    }
    Observation ob;
    Analysis frame(*this,profile,ob);
    auto why=frame.checkExposure(bgr);
    if(why.empty()) why=frame.checkPresence();
    if(why.empty()) why=frame.segment();
    if(why.empty()) why=frame.checkExterior();
    if(why.empty()) why=frame.locateBore();
    if(why.empty()) why=frame.locatePose();
    if(why.empty()) why=frame.checkQuality();
    if(why.empty()) why=frame.align();
    if(!why.empty()) {
        ob.reason=why;
        ob.quality["reason"]=why;
    }
    return ob;
}

namespace {
// A guide can cut the two arms off a C-shaped nut. They must already
// connect on the unmodified, full-size mask, before any lower threshold
// or morphology. Count even the small objects the large profile ignores.
bool singleGuideBody(const cv::Mat& gray,int threshold,double minimum,int padding) {
    cv::Mat labels,stats,centroids;
    int n=cv::connectedComponentsWithStats(gray>threshold,labels,stats,centroids);
    bool found=false;
    for(int i=1;i<n;++i) {
        const auto* s=stats.ptr<int>(i);
        if(s[cv::CC_STAT_AREA]<minimum) continue;
        const int margin=std::min({s[0],s[1],gray.cols-s[0]-s[2],gray.rows-s[1]-s[3]});
        if(found || margin<2 || (padding>0 && margin>=padding)) return false;
        found=true;
    }
    return found;
}

void matchProfile(Observation& ob,const Json& spec,double area,bool clippedCut) {
    auto& q=ob.quality;
    if(clippedCut && ob.good && !q.contains("through_notch")) {
        ob.part.reset();
        ob.good=false;
        q["reason"]=ob.reason="clipped_part";
    }
    q["spec_area_range_px2"]=spec.at("area_range_px2");
    const bool nonstandardBore=ob.reason=="no_central_hole" && q.value("isolated_bore",false);
    bool matched=within(area,spec.at("area_range_px2")) && !nonstandardBore && ob.reason!="hole_borderline";
    if(q.contains("opposite_spans_px")) {
        q["spec_flats_range_px"]=spec.at("flats_range_px");
        for(const auto& span:q.at("opposite_spans_px"))
            if(!within(span.get<double>(),spec.at("flats_range_px"))) matched=false;
    }
    q["spec_id"]=matched ? spec.at("id") : Json("unknown");
    q["spec_label"]=matched ? spec.at("label") : Json("未匹配");
    if(!ob.single && !q.value("isolated_bore",false)) q.erase("spec_label");
    if(!matched) {
        ob.good=false;
        ob.part.reset();
        if(nonstandardBore || (ob.reason=="unexpected_outline" && q.value("isolated_bore",false)))
            ob.single=true;
        if(ob.single) {
            ob.reason="unknown_spec";
            q["reason"]=ob.reason;
        }
    }
    // The recovered geometry can identify a single piece and restore
    // manual loading. Its mask was not used to train either rule package.
    if(ob.good && q.contains("recovery_threshold")) {
        ob.good=false;
        ob.reason="low_contrast_outline";
        q["reason"]=ob.reason;
        ob.part.reset();
    }
    if(ob.part) ob.part->evidence=q;
}
} // namespace

// Only the first wider profile may reconstruct a cut across the guide.
// A failed split check leaves the original guide observation authoritative.
std::optional<Observation> Vision::observeGuideCut(const cv::Mat& bgr,bool split) {
    auto& wide=alternatives_.front();
    const auto& profile=specs_[1];
    const auto previous=wide.previous_;
    const auto last=wide.previousCenter_;
    auto next=wide.observeOne(bgr,&profile);
    const int level=cvRound(segmentation_.at("threshold").get<double>());
    const int pad=profile.at("padding_px");
    const double minimum=.05*reference_.at("outer_area_px2").get<double>();
    // A dark bevel can distort the bore without changing the gap.
    // Recheck only a continuous, deep sector on the original mask.
    const auto& primary=next.quality;
    const bool unresolved=primary.value("unresolved_open_outline",false);
    const bool refit=unresolved || next.reason=="position" ||
                     next.reason=="insufficient_opposite_pairs" || next.reason=="hole_offset";
    const bool partial=(next.reason=="open_boundary" || next.reason=="blur") &&
        primary.contains("through_notch") && primary.value("notch_edge_contrast",0.)>=115 &&
        primary.value("laplacian_variance",0.)>=12;
    const bool retry=(refit || partial) && primary.contains("open_bore_sample") &&
        primary.at("open_bore_sample").contains("angle_deg") && !primary.contains("recovery_threshold");
    const bool connected=(split || retry) && next.present && !wide.previous_.empty() &&
        singleGuideBody(wide.previous_,level,minimum,split ? pad : 0);
    if(retry && connected) {
        const auto& rays=primary.at("open_bore_sample");
        const int open=rays.at("open"),dark=profile.at("notch_gray");
        // First recover the flat pairs of a clipped part. For an
        // indistinct bore, also try a shallower step towards the lip.
        // Each trial uses the same frame and original motion history.
        for(bool flats:{true,false}) {
            if(flats && !refit) continue;
            if(!flats && (!(unresolved || partial) || rays.at("ring")<.75*(360-open))) continue;
            const int mid=cvRound(dark+(flats ? .4 : .6)*(level-dark));
            if(open<10 || open>45 || rays.at("dark")<.85*open || rays.at("rim")<.85*(360-open) ||
               mid<=dark || mid>=level ||
               !singleGuideBody(wide.previous_,mid,minimum,split ? pad : 0)) continue;
            auto check=wide;
            check.previous_=previous;
            check.previousCenter_=last;
            check.segmentation_["threshold"]=mid;
            auto verified=check.observeOne(bgr,&profile);
            auto& q=verified.quality;
            if(!verified.good || !verified.part || !q.contains("through_notch") ||
               q.contains("recovery_threshold")) continue;
            const auto& cut=q.at("through_notch");
            const int width=cut.at("width_deg");
            if(std::abs(width-open)>5 || std::abs(std::remainder(
               cut.at("angle_deg").get<double>()-rays.at("angle_deg").get<double>(),360.))>4.) continue;
            if(flats) {
                if(!q.contains("cut_flat_check")) continue;
            } else {
                // A complete pose at the second level can stand on
                // its own only with sharp flanks and a supported rim.
                const double contrast=notchEdgeContrast(wide.previous_,cut,Point(wide.roi_.x,wide.roi_.y));
                if(contrast<115 || cut.at("dark_rays")<.8*width || cut.at("rim_ring_rays")<.93*(360-width) ||
                   q.value("direction_coherence",0.)<.90 || q.value("edge_residual_px",2.)>1. ||
                   q.at("opposite_spans_px").size()<2) continue;
                q["notch_edge_contrast"]=contrast;
            }
            q["guide_cut_check"]={{"threshold",level},{"reason",next.reason},{"rays",rays},
                                  {"method",flats ? "flat_refit" : "bore_refit"}};
            wide.previousCenter_=check.previousCenter_;
            next=std::move(verified);
            break;
        }
    }
    if(split) {
        if(!connected || !next.quality.contains("through_notch")) return {};
        next.quality["split_guide"]=true;
    }
    return next;
}

Observation Vision::observe(const cv::Mat& bgr) {
    auto ob=observeOne(bgr,specs_.empty()?nullptr:&specs_.front());
    if(specs_.empty()) return ob;
    const bool largeCut=specs_[1].at("id")=="large" && specs_[1].contains("notch_gray") &&
        segmentation_.at("method")=="fixed" && segmentation_.at("polarity")=="bright";
    const bool split=largeCut && ob.quality.value("split_guide",false);
    if(!split && !ob.quality.contains("outer_area_px2")) {
        for(auto& alt:alternatives_) alt.reset();
        return ob;
    }
    const auto guideMean=ob.quality.at("frame_mean");
    // Match on the observed outer area, never on which rules give OK.
    // A larger part may be clipped by the alignment guide. Re-segment its
    // original pixels with the profile margin before checking the final area.
    size_t index=0;
    double area=ob.quality.value("outer_area_px2",0.);
    // The guide can slice off a flat of a large C-shaped part. Its
    // remaining metal alone can look small. Use the hull only to choose
    // a wider crop, never to score the part or infer a closed bore.
    const bool clippedCut=largeCut &&
        ob.quality.contains("guide_hull_px2") && !ob.single &&
        ob.quality.at("guide_hull_px2")>=.8*specs_[1].at("area_range_px2")[0].get<double>();
    while(index+1<specs_.size() && (area>specs_[index].at("area_range_px2")[1].get<double>() ||
                                    (index==0 && (clippedCut || split)))) {
        Observation next;
        if(index==0 && largeCut) {
            auto checked=observeGuideCut(bgr,split);
            if(!checked) {
                for(size_t j=1;j<alternatives_.size();++j) alternatives_[j].reset();
                return ob;
            }
            next=std::move(*checked);
        } else {
            next=alternatives_[index].observeOne(bgr,&specs_[index+1]);
        }
        if(index==0 && clippedCut) {
            next.quality["guide_hull_px2"]=ob.quality.at("guide_hull_px2");
            next.quality["guide_area_px2"]=area;
        }
        ++index;
        next.quality["guide_frame_mean"]=guideMean;
        if(!next.quality.contains("outer_area_px2")) {
            // The larger crop can dilute the foreground fraction. Never
            // re-arm from it when the guide already saw an occupied station.
            next.present=ob.present;
            next.empty=false;
            if(next.reason=="empty") {
                next.reason="uncertain_presence";
                next.quality["reason"]=next.reason;
            }
            for(size_t j=index;j<alternatives_.size();++j) alternatives_[j].reset();
            return next;
        }
        ob=std::move(next);
        area=ob.quality.at("outer_area_px2");
    }
    for(size_t j=index;j<alternatives_.size();++j) alternatives_[j].reset();
    matchProfile(ob,specs_[index],area,clippedCut);
    return ob;
}

bool Vision::sameClosedRing(const cv::Mat& locked,const Json& pose,
                            const cv::Mat& current,const Observation& sample) const {
    if(specs_.empty() || !rectify_.empty() || locked.type()!=CV_8UC3 || current.type()!=CV_8UC3 ||
       locked.size()!=size_ || current.size()!=size_ || sample.reason!="blur" || sample.good ||
       !sample.present || !sample.single || sample.empty || sample.part) return false;
    const auto& q=sample.quality;
    // Only a marginal reblur ratio on the bore of a fully isolated ring.
    // The texture, exposure and geometry gates precede this measurement.
    if(q.value("focus_block","")!="bore" || q.value("bore_edge_gradient_ratio",0.)<1.23 ||
       q.value("outer_edge_gradient_ratio",0.)<1.40 || q.value("bore_edge_gradient",0.)<40 ||
       q.value("outer_edge_gradient",0.)<50 || q.value("visible_metal_stddev",0.)<4.) return false;
    for(const auto* p:{&pose,&q}) {
        if(p->value("spec_id","")!="large" || !p->value("isolated_bore",false) ||
           !p->value("bore_in_tolerance_band",false) || p->contains("through_notch") ||
           p->contains("inner_bore_checks") || p->contains("recovery_threshold") ||
           !p->contains("theta_deg") || !p->contains("hole_diameter_px")) return false;
    }
    for(auto key:{"center_px","hole_center_px"}) {
        if(!pose.contains(key) || !q.contains(key)) return false;
        const auto& a=pose.at(key);
        const auto& b=q.at(key);
        if(a.size()!=2 || b.size()!=2 ||
           std::hypot(a[0].get<double>()-b[0].get<double>(),a[1].get<double>()-b[1].get<double>())>1.5)
            return false;
    }
    if(std::abs(std::remainder(pose.at("theta_deg").get<double>()-q.at("theta_deg").get<double>(),60.))>2. ||
       std::abs(pose.at("hole_diameter_px").get<double>()-q.at("hole_diameter_px").get<double>())>2.)
        return false;
    // Compare directly to the locked image, never to the last accepted sample.
    // Limit both isolated sensor noise and a contiguous change (e.g. new cut).
    size_t i=1;
    while(i<specs_.size() && specs_[i].at("id")!="large") ++i;
    if(i==specs_.size()) return false;
    const auto roi=alternatives_[i-1].roi_;
    cv::Mat before,now,delta;
    cv::cvtColor(locked(roi),before,cv::COLOR_BGR2GRAY);
    cv::cvtColor(current(roi),now,cv::COLOR_BGR2GRAY);
    cv::absdiff(before,now,delta);
    if(cv::mean(delta)[0]>4.) return false;
    const cv::Mat changed=delta>24;
    const int count=cv::countNonZero(changed);
    return count<=.003*roi.area() && (!count || largestBlob(changed)<=32);
}

std::optional<Json> Vision::recheckNotch(const cv::Mat& locked,const cv::Mat& current,Json& evidence) const {
    if(specs_.empty() || locked.type()!=CV_8UC3 || current.type()!=CV_8UC3 ||
       locked.size()!=size_ || current.size()!=size_ || segmentation_.at("method")!="fixed" ||
       segmentation_.at("polarity")!="bright") return {};
    size_t i=1;
    while(i<specs_.size() && specs_[i].at("id")!="large") ++i;
    if(i==specs_.size() || !specs_[i].contains("notch_gray")) return {};

    // Compare the *same* padded region, even if the fragmented current
    // contour did not reach the large profile on the first pass.
    const auto roi=alternatives_[i-1].roi_;
    cv::Mat before,now,delta,residual;
    cv::cvtColor(locked(roi),before,cv::COLOR_BGR2GRAY);
    cv::cvtColor(current(roi),now,cv::COLOR_BGR2GRAY);
    cv::subtract(before,now,delta,cv::noArray(),CV_16S);
    const double drop=cv::mean(delta)[0];
    evidence["gray_drop"]=drop;
    if(drop<-.5 || drop>10.5) return {};
    cv::absdiff(delta,cv::Scalar(drop),residual);
    const auto changedPixels=cv::countNonZero(residual>24);
    evidence["changed_pixels"]=changedPixels;
    if(cv::mean(residual)[0]>5. || changedPixels>.003*roi.area() ||
       (changedPixels && largestBlob(residual>24)>48)) return {};

    // A narrow second segmentation on the new sensor image. Do not change
    // motion history, stored pixels, camera settings or any quality gates.
    auto retry=*this;
    retry.reset();
    const int adjustment=std::clamp(cvRound(drop),2,10);
    const double level=segmentation_.at("threshold").get<double>()-adjustment;
    const int dark=specs_[i].at("notch_gray").get<int>()-adjustment;
    if(dark<=0 || dark>=level) return {};
    retry.specs_[i]["notch_gray"]=dark;
    retry.segmentation_["threshold"]=level;
    retry.alternatives_[i-1].segmentation_["threshold"]=level;
    const auto check=retry.observe(current);
    const auto& q=check.quality;
    evidence["threshold"]=level;
    evidence["retry_reason"]=check.reason;
    if(!check.present || !check.single || !check.good || !check.part ||
       q.value("spec_id","")!="large" || !q.contains("through_notch") ||
       q.contains("recovery_threshold") || q.at("edge_residual_px")>1. ||
       q.at("through_notch").at("dark_rays")<10) return {};
    evidence["notch"]=q.at("through_notch");
    return q;
}
} // namespace iv
