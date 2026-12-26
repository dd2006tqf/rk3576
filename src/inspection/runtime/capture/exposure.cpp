#include "inspection/station_impl.hpp"

namespace iv {
// Under mu, after vision. A manual exposure belongs to one placement only.
// Do not recycle an X1 edge observed while the shutter or image is changing.
bool Station::Impl::meterFace(const Frame& f,Json& q,const DeviceSnapshot& d) {
    if(!f.metadata.contains("face_exposure")) return false;
    const auto& meta=f.metadata.at("face_exposure");
    const FaceSetting applied{meta.at("ticks"),meta.at("brightness"),meta.at("backlight_off")};
    const bool settling=meta.at("settling"),failed=meta.at("unavailable");
    if(v.busy || awaiting!=Decision::None || v.state==State::Stabilizing ||
       (v.current!=Decision::None && d.inPlace)) return false;
    const auto live=devices->snapshot();
    const bool idle=d.available() && live.available() && !d.inPlace && !live.inPlace &&
                    d.arrival==live.arrival && d.session==live.session;
    const bool adjusting=exposure.adjusting();
    const bool early=adjusting && !v.paused && cycle.state()==State::WaitPart &&
        (!idle || d.arrival!=meterArrival || d.session!=meterCan);
    const bool eligible=idle && !v.ngNeedsAck &&
        (v.paused || (cycle.state()==State::WaitPart && v.current==Decision::None));
    const auto previous=exposure.target();
    bool wait=false;
    if(early || !eligible) {
        if(early) {
            cycle.reset(f.mono);
            v.state=State::WaitClear;
            v.setMessage("测光时到位信号变化，请清台后再放件");
        }
        if(early || v.paused || cycle.state()==State::WaitClear) {
            if(exposure.active()) exposure.restore();
            if(exposure.adjusting() || applied!=FaceSetting{} || settling)
                wait=exposure.observe(Json::object(),applied,settling,failed,f.mono,v.fps);
        }
    } else {
        if(!settling && previous==applied) exposure.sample(f.bgr,q);
        wait=exposure.observe(q,applied,settling,failed,f.mono,v.fps);
        if(!adjusting && exposure.adjusting()) {
            meterArrival=d.arrival;
            meterCan=d.session;
        }
    }
    if(previous!=exposure.target() || (adjusting && !exposure.adjusting()))
        event("FACE_EXPOSURE",failed?"控制不可用":wait?"调节中":"调节结束",false,
              {{"requested_ticks",exposure.target().ticks},{"applied_ticks",applied.ticks},
               {"requested_brightness",exposure.target().brightness},{"brightness",applied.brightness},
               {"requested_backlight_off",exposure.target().backlightOff},{"backlight_off",applied.backlightOff},
               {"face_median",q.value("face_median",Json(nullptr))},
               {"observation",q.value("reason","")},{"saturation_ratio",q.value("saturation_ratio",Json(nullptr))},
               {"focus",q.value("laplacian_variance",Json(nullptr))},{"paused",v.paused}});
    if(exposure.blocked()) q["face_limit"]=failed?"相机调光不可用":"测光未稳定";
    q["face_ticks"]=applied.ticks;
    q["face_brightness"]=applied.brightness;
    q["face_backlight_off"]=applied.backlightOff;
    if(wait || early) {
        q["face_adjusting"]=true;
        if(!v.paused && !holdingNg()) v.hint=early?"请松开 X1，清台后再放件":
            exposure.active()?"端面测光中，请放稳，先别挡 X1":"正在恢复相机自动曝光";
        return true;
    }
    return false;
}

// 暂停预览只测光，不能向检测周期提交帧。
void Station::Impl::previewPaused(const FramePtr& preview) {
    auto q=engine->previewQuality(preview->bgr);
    q["session"]=preview->session;
    q["frame_mono_ms"]=preview->mono;
    Guard lock(mu);
    if(v.paused && !refresh && v.cameraOk && fault.empty() && !stopping) {
        focusPrompt(q,v.pausedQuality,*preview,400);
        meterFace(*preview,q,devices->snapshot(preview->mono));
        v.pausedQuality=std::move(q);
    }
}
} // namespace iv
