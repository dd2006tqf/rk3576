#include "inspection/cycle/cycle.hpp"
#include <algorithm>
#include <cmath>
#include <utility>

namespace iv {
PartSignature::PartSignature(const Json& quality):spec(quality.value("spec_id","")) {
    if(!quality.contains("through_notch")) return;
    if(quality.contains("center_px")) {
        const auto& c=quality.at("center_px");
        center=cv::Point2d(c[0].get<double>(),c[1].get<double>());
    }
    const auto& notch=quality.at("through_notch");
    angle=notch.at("angle_deg");
    opening=notch.at("opening_px");
    const auto& p=notch.at("start_px");
    start={p[0].get<double>(),p[1].get<double>()};
}

bool PartSignature::matches(const PartSignature& other) const {
    if(spec!=other.spec) return false;
    if(angle<0 || other.angle<0) return angle==other.angle;
    return std::abs(std::remainder(angle-other.angle,360.))<=8. &&
           std::abs(opening-other.opening)<=6. && cv::norm(start-other.start)<=8.;
}

Cycle::Cycle(const Json& g,uint64_t initial,bool manualLoading):clearLimit(g.at("clear_frames").get<int>()),
    stableLimit(g.at("stable_frames").get<int>()),maxGap(g.at("max_gap_ms").get<int>()),
    timeout(g.at("quality_timeout_ms").get<int>()),
    mismatchTimeout(manualLoading ? 10000 : timeout),manual_(manualLoading),number_(initial) {}

void Cycle::reset(int64_t after) {
    last=after;
    clear=stable=0;
    stablePart={};
    rimFrames.clear();
    from=firstSingle=mismatch=0;
    recoveringLight_=false;
    recoveryExpired_=false;
    state_=State::WaitClear;
}
std::vector<AlignedPart> Cycle::takeRimFrames() {
    if(state_!=State::Inspecting || stable<stableLimit) return {};
    return std::exchange(rimFrames,{});
}
std::string Cycle::hint() const {
    switch(state_) {
    case State::WaitClear:return waitingForLight()?"等亮度恢复，先别挡 X1":"请清空检测区";
    case State::WaitPart:return "可放件";
    case State::Stabilizing:return "请松手，等待工件稳定";
    case State::Inspecting:return "正在处理本件";
    default:return {};
    }
}
bool Cycle::clearReject(const Frame& f,const Observation& ob,const DeviceSnapshot& d,
                        const DeviceSnapshot& live,int64_t confirmedAt) {
    if(!manual_ || state_!=State::WaitClear || f.mono<=last) return false;
    const auto idle=[](const DeviceSnapshot& s) {
        return s.industrial && s.linked && s.roValid && s.luxOk && !s.inPlace;
    };
    // 两帧之间可能完整遮挡又松开一次 X1。仅看当前电平会错误沿用先前空台计数。
    if(armedAt!=d.arrival) { clear=0; armedAt=d.arrival; }
    if(!confirmedAt || f.mono<=confirmedAt || !ob.empty || ob.present || !idle(d) || !idle(live) ||
       d.session!=live.session || d.arrival!=live.arrival) {
        reset(f.mono);
        return false;
    }
    advance(f,ob,d);
    return state_==State::WaitPart;
}

Cycle::Action Cycle::advance(const Frame& f,const Observation& ob,const DeviceSnapshot& d) {
    if(state_==State::Inspecting) return Wait;
    if(session!=f.session) {
        reset(session.empty() ? last : 0);
        session=f.session;
    }
    if(f.mono<=last) return Wait;
    if(manual_ && canSession!=d.session) {
        reset(last);
        canSession=d.session;
    }
    // A missed frame still breaks consecutive clear/lock samples. Only a
    // previously confirmed desk can bridge a brief gap while hand loading.
    constexpr int64_t maxLoadingGapMs=500;
    const bool longGap=last && f.mono-last>maxLoadingGapMs;
    if(last && f.mono-last>maxGap) clear=stable=0;
    last=f.mono;
    if(!d.available()) {
        reset(last);
        return Wait;
    }
    // During a camera gap the input may have changed independently. Do
    // not consume an edge we could not see, or keep stabilizing on one.
    if(manual_ && d.industrial && longGap && (state_==State::Stabilizing ||
       (state_==State::WaitPart && (d.inPlace || d.arrival!=armedAt)))) {
        reset(last);
        return Wait;
    }
    // A hand or specular reflection can move exposure in either direction.
    // Keep only the previous empty-desk confirmation, never an X1 trigger.
    const bool idle=d.industrial && !d.inPlace && d.arrival==armedAt && !longGap;
    if(recoveringLight_ && !idle) {
        recoveringLight_=false;
        recoveryExpired_=true;
    }
    if(manual_ && ob.reason=="frame_exposure") {
        const auto side=ob.quality.value("exposure_side","");
        const bool transient=side=="bright" || side=="dark";
        const bool armed=state_==State::WaitPart;
        // Loading is not a sensor mismatch. Preserve the verified empty desk
        // while frames and idle X1 remain continuous, even through a long
        // shadow or an occlusion while the camera regains exposure.
        const bool resume=transient && idle && (armed || recoveringLight_);
        const bool expired=recoveryExpired_ || (!resume && (recoveringLight_ || (transient && armed)));
        reset(last);
        recoveringLight_=resume;
        recoveryExpired_=expired;
        return Wait;
    }
    if(recoveringLight_ && ob.present && ob.single) {
        state_=State::WaitPart;
        recoveringLight_=false;
    }
    bool absent=ob.empty && (!d.industrial || !d.inPlace);
    // On the bench X1 is a separate paper trigger. While it is idle, a part
    // may be waiting for the operator to either trigger or clear the desk.
    const bool mismatchNow=d.industrial && ((d.inPlace && ob.empty) ||
                                             (!manual_ && !d.inPlace && ob.present));
    if(!mismatchNow) mismatch=0;
    else if(!mismatch) mismatch=last;
    else if(last-mismatch>=mismatchTimeout) {reset(last); return Conflict;}

    clear=absent?std::min(clearLimit,clear+1):0;
    if(clear==clearLimit) {
        recoveringLight_=false;
        recoveryExpired_=false;
        state_=State::WaitPart;
        firstSingle=from=0;
        stable=0;
        armedAt=d.arrival;
        return Wait;
    }
    if(state_==State::WaitClear) return Wait;
    if(state_==State::WaitPart) {
        if(d.industrial) {
            if(!d.inPlace || d.arrival<=armedAt || d.arrivalMs>=last) return Wait;
            armedAt=d.arrival;
        } else if(!ob.present) return Wait;
        ++number_;
        state_=State::Stabilizing;
        from=last;
    }
    if(d.industrial && (!d.inPlace || d.arrival!=armedAt)) {
        reset(last);
        return Wait;
    }
    if(!ob.single) {
        stable=0;
        if(last-from>=timeout) reset(last);
        return Wait;
    }
    if(!firstSingle) firstSingle=last;
    bool valid=ob.good && ob.part.has_value();
    const PartSignature current(ob);
    if(!stable || !stablePart.matches(current)) {
        stable=0;
        stablePart=current;
    }
    stable=valid?stable+1:0;
    // Reuse the existing stability window, without waiting for a new frame
    // or changing the X1 trigger. The aligned cv::Mat buffers are immutable.
    if(stable<=1) rimFrames.clear();
    if(manual_ && valid && current.spec=="large" && current.angle<0 &&
       stable>=stableLimit-2 && stable<stableLimit) {
        rimFrames.push_back(*ob.part);
        rimFrames.back().evidence["frame_id"]=f.seq;
    }
    if(stable<stableLimit && last-firstSingle<timeout) return Wait;
    state_=State::Inspecting;
    return stable>=stableLimit ? Lock : Review;
}
}
