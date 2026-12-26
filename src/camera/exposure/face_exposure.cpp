#include "camera/exposure/face_exposure.hpp"
#include <algorithm>
#include <cmath>

namespace iv {
void FaceExposure::restore(bool giveUp) {
    restoring=restoring || active();
    searching=false;
    exhausted=giveUp;
    if(giveUp) {
        // Re-arm after a short cooldown, then back off under persistent glare.
        retryAfter=last+(failures==0?5000:failures==1?10000:15000);
        failures=std::min(failures+1,3);
    }
    setting={};
    attempts=consecutive=missing=clear=0;
    span=0;
    spec.clear();
}

// A fixed segmentation threshold can split the same part after a shutter
// change. Sample its last known annulus independently of segmentation. A
// contrasting central hole is required. This never creates an Observation.
void FaceExposure::sample(const cv::Mat& bgr,Json& q) const {
    if(!active() || span<32 || bgr.type()!=CV_8UC3) return;
    const int radius=cvRound(.45*span);
    if(center.x<radius || center.y<radius || center.x+radius>=bgr.cols || center.y+radius>=bgr.rows) return;
    auto gray=[&](int x,int y) {
        const auto& p=bgr.at<cv::Vec3b>(center.y+y,center.x+x);
        return (29*p[0]+150*p[1]+77*p[2]+128)>>8;
    };
    int ring[96],i=0;
    for(int j=0;j<32;++j) {
        const double a=j*CV_PI/16;
        for(double r:{.38,.41,.44})
            ring[i++]=gray(cvRound(r*span*std::cos(a)),cvRound(r*span*std::sin(a)));
    }
    std::nth_element(ring,ring+48,ring+96);
    int bore=0;
    for(int y=-2;y<=2;++y) for(int x=-2;x<=2;++x) bore+=gray(x,y);
    if(ring[48]-bore/25>=60) q["face_median"]=ring[48];
}

bool FaceExposure::observe(const Json& q,FaceSetting applied,bool settling,bool failed,int64_t ms,double fps) {
    if(failed && !unavailable) {
        restore(true);
        unavailable=true;
    }
    if(searching && ms-started>14000) restore(true);
    if(settling || applied!=setting) return true;
    if(restoring) {
        restoring=false;
        return true;
    }
    if(unavailable) return false;
    const auto reason=q.value("reason","");
    const auto id=q.value("spec_id","");
    const bool face=(id=="large" || id=="small") && q.contains("saturation_ratio") &&
        !q.contains("recovery_threshold") && (reason.empty() || reason=="metal_exposure" || reason=="blur");
    const double ratio=q.value("saturation_ratio",0.);
    const auto cause=q.value("metal_exposure_cause","");
    const bool bright=cause=="bright" || cause=="bright_patch" || (reason=="blur" && ratio>.32);
    const bool dark=cause=="dark" || cause=="dark_patch";
    if(ms-last>600 || ms<=last) consecutive=clear=missing=0;
    last=ms;
    if(!active()) {
        if(reason=="empty") {
            if(++clear>=3) { exhausted=false; failures=0; }
        } else clear=0;
        if(exhausted && ms>=retryAfter) exhausted=false;
        if(exhausted || !face || (!bright && !dark)) {
            consecutive=0;
            return false;
        }
        if(id!=spec || bright!=reducing) {spec=id;reducing=bright;consecutive=0;}
        if(++consecutive<3) return false;
        // First let the sensor expose for the face, with no backlight boost.
        // No longer rely on the inactive manual shutter reported during AE.
        setting=bright ? FaceSetting{0,0,true} : FaceSetting{2100,0,false};
        started=ms;
        searching=true;
        attempts=1;
        missing=consecutive=0;
        if(q.contains("center_px") && q.contains("opposite_spans_px") && !q.at("opposite_spans_px").empty()) {
            const auto& c=q.at("center_px");
            center={cvRound(c[0].get<double>()),cvRound(c[1].get<double>())};
            span=q.at("opposite_spans_px")[0].get<double>();
        }
        return true;
    }
    if(reason=="empty" || (face && id!=spec)) {
        restore();
        return true;
    }
    const int median=q.value("face_median",-1);
    const bool dimRing=median>=0 && median<242;
    // A measurable but off-center bore is a geometry issue. Returning to
    // desk AE would wash out the same nut and hide the actual diagnosis.
    if(reason=="hole_offset" && id==spec && q.value("isolated_bore",false) && median>=242) {
        missing=consecutive=0;
        searching=false;
        return false;
    }
    // Only use a lost outline to steer exposure if it is still at the same
    // place. Never learn a new size, infer a defect or lock this partial frame.
    const bool fragment=!face && dimRing && (reason=="unknown_spec" || reason=="multiple_objects" ||
        reason=="low_contrast_outline" || reason=="hole_offset" || reason=="insufficient_opposite_pairs" ||
        reason=="occlusion" || reason=="no_part_outline" || reason=="no_central_hole");
    const bool tooDim=fragment || (reason=="frame_exposure" && q.value("exposure_side","")=="dark");
    const bool tooBright=reason=="frame_exposure" && q.value("exposure_side","")=="bright";
    if(!face && !tooDim && !tooBright) {
        consecutive=0;
        if(++missing>=4) restore(true);
        return adjusting();
    }
    missing=0;
    const bool fading=face && (ratio<.10 || (!q.value("bore_in_tolerance_band",true) && ratio<.15)) &&
        (q.contains("desk_mean") ? q.value("background_shift",0)<-18 : q.value("frame_mean",256.)<105) &&
        (median<0 || dimRing);
    const bool decrease=bright || tooBright;
    const bool increase=dark || tooDim || fading || (reason=="blur" && ratio<.22 && dimRing);
    if(!searching) {
        if(!decrease && !increase) {
            if(face && reason.empty() && ms-started>=4000) failures=0;
            consecutive=0;
            return false;
        }
        if(decrease!=reducing) {reducing=decrease;consecutive=0;}
        // Native AE fluctuates as hands and shadows move outside the guide.
        // Give a marginal highlight time to settle before taking it over.
        if(++consecutive<(setting.backlightOff && cause=="bright_patch"?6:3)) return false;
        searching=true;
        started=ms;
        attempts=0;
        consecutive=0;
    }
    if(++consecutive<2) return true;
    consecutive=0;
    auto next=setting;
    if((decrease || increase) && setting.backlightOff) {
        next={decrease && fps>21 ? 900 : 2100,0,false};
    } else if(decrease) {
        if(setting.brightness) {
            next.brightness=std::max(0,setting.brightness-(tooBright || ratio>.65?16:ratio>.48?8:4));
        } else {
            const double factor=tooBright || ratio>.65 ? .72 : ratio>.48 ? .84 : .92;
            next.ticks=std::max(50,int(std::lround(setting.ticks*factor/10))*10);
        }
    } else if(increase) {
        // Hold the frame interval below the existing 250 ms freshness limit.
        // A short shutter in low light needs a brightness lift, not a slower
        // preview. Keep the raw camera image and verify the next measurement.
        if(setting.ticks<2100 || median<0 || setting.brightness>=64) {
            next.ticks=std::min(2250,int(std::lround(setting.ticks*(tooDim?1.35:1.12)/10))*10);
        } else {
            next.brightness=std::min(64,setting.brightness+std::max(3,245-median));
        }
    }
    // As daylight fades, the sensor's native gain may recover detail that
    // a frame-rate-limited manual shutter cannot. Retry it within this budget.
    if(next==setting && increase && dimRing && setting.ticks==2250 &&
       setting.brightness==64 && attempts<5) next={0,0,true};
    if(next==setting || attempts>=6) {
        searching=false;
        if(!face || bright || dark) restore(true);
        return adjusting();
    }
    ++attempts;
    setting=next;
    return true;
}
}
