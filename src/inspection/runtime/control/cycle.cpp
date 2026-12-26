#include "inspection/station_impl.hpp"
#include "common/signals.hpp"

namespace iv {
namespace {
constexpr const char* x1Released="本次未提交 · X1 提前松开，取件后重试";
}

void Station::Impl::resetCycle() {
    // 调用者为检测线程，确保上一任务已结束。
    cancelCycle("工位已重新清台");
    notBefore=monoMs();
    cycle.reset(notBefore);
    lastClearOkFrame=0;
    v.okAwaitingClear=false;
    if(engine) engine->reset();
    v.pausedQuality=Json::object();
    feed.discardFrame();
    awaiting=Decision::None;
    v.current=Decision::None;
    manual=false;
    if(fault.empty()) v.muted=false;
    refresh=false;
    if(fault.empty()) {
        v.state=v.paused?State::Paused:State::WaitClear;
        v.hint=v.paused?(bench(cfg)?"清台后点开始接件，启用声光":"接件已暂停"):engine?cycle.hint():"采集模式，可试拍，不发布判定";
        if(v.ngNeedsAck) v.hint="上件 NG，按 X2 或点「确认 NG」";
    }
}

void Station::Impl::consume(const FramePtr& frame) {
    auto d=devices->snapshot(frame->mono);
    auto observedUs=monoUs();
    auto ob=engine->observe(frame->bgr);
    ob.quality["align_ms"]=(monoUs()-observedUs)/1000.0;
    if(frame->metadata.contains("face_exposure")) {
        const auto& settings=frame->metadata.at("face_exposure");
        ob.quality["face_ticks"]=settings.at("ticks");
        ob.quality["face_brightness"]=settings.at("brightness");
        ob.quality["face_backlight_off"]=settings.at("backlight_off");
    }
    std::unique_lock<std::mutex> l(mu);
    if(stopping || refresh || !fault.empty() || !v.cameraOk || v.paused || frame->mono<=notBefore) return;
    const int maxGap=cfg.at("gate").at("max_gap_ms");
    const auto gap=frame->mono-v.quality.value("frame_mono_ms",int64_t{});
    const bool continuous=gap>0 && gap<=maxGap &&
                          v.quality.value("session","")==frame->session;
    if(bench(cfg)) focusPrompt(ob.quality,v.quality,*frame,maxGap);
    v.quality=ob.quality;
    v.quality["frame_id"]=frame->seq;
    v.quality["session"]=frame->session;
    v.quality["frame_mono_ms"]=frame->mono;
    const bool metering=meterFace(*frame,v.quality,d);
    if(holdingNg()) {
        if(metering) ob.empty=false; // 测光中的暂时空台不能清除 NG 锁存。
        holdNg(*frame,ob,d);
        return;
    }
    if(metering) return;

    const PresenceCheck sample{*frame,ob,d,maxGap,continuous};
    if(!checkPresence(sample,l) || v.busy) return;
    checkGreenPulse(sample);
    showPendingResult(d);
    // 投递结果事件时队列满会触发故障并撤销本件，不能再用本帧推进周期。
    if(!fault.empty() || holdingNg()) return;
    advanceCycle(frame,std::move(ob),d);
}

// false 表示复核过程中工位状态变化，调用者应立即停止处理本帧。
bool Station::Impl::checkPresence(const PresenceCheck& sample, std::unique_lock<std::mutex>& lock) {
    if(revoked || (!v.busy && awaiting==Decision::None && v.current==Decision::None)) return true;
    const auto& [frame,ob,d,maxGap,continuous]=sample;
    const bool sameInput=locked.samePiece(d);
    const bool single=ob.present && ob.single;
    bool matches=single && lockedPart.matches(PartSignature(ob));
    Json check;
    // Only a previously locked through-cut may need a second look.
    // The control thread owns the ticket. Supervision, pause and device
    // revocation must keep running while the current frame is rechecked.
    if(!single && ob.present && continuous && bench(cfg) && lockedPart.center &&
       (v.busy || awaiting==Decision::NG) && sameInput && d.available()) {
        const auto original=v.locked;
        const auto signature=lockedPart;
        lock.unlock();
        matches=engine->confirmLockedNotch(original,frame.bgr,ob,signature,check);
        lock.lock();
        if(stopping || refresh || !fault.empty() || !v.cameraOk || v.paused || revoked) return false;
        const auto live=devices->snapshot();
        matches=matches && locked.samePiece(live) && live.available() && v.preview &&
                v.preview->session==frame.session &&
                monoMs()-frame.mono<=maxGap;
    }
    if(!sameInput || !matches || !single) {
        const bool confirmed=sameInput && matches;
        const auto cause=!sameInput ? Interruption::InputChanged :
            !single ? Interruption::PresenceLost : Interruption::SignatureChanged;
        const std::string why=confirmed ? "已用新帧复核贯通缺口" : interruptionText(cause);
        if(bench(cfg)) {
            event(confirmed?"NOTCH_CONFIRMED":"PRESENCE_LOST",why,!v.busy,
                  {{"sample_frame",frame.seq},{"locked_frame",v.lockedSeq},{"observation",ob.reason},
                   {"present",ob.present},{"single",ob.single},{"same_input",sameInput},
                   {"in_place",d.inPlace},{"linked",d.linked},{"arrival",d.arrival},{"lux_ok",d.luxOk},
                   {"spec_id",ob.quality.value("spec_id","")},{"recheck",check}});
        }
        if(!confirmed) interruptPiece(cause);
    }
    return true;
}

void Station::Impl::checkGreenPulse(const PresenceCheck& sample) {
    if(!bench(cfg) || (awaiting!=Decision::OK && v.current!=Decision::OK)) return;
    const auto& [frame,ob,d,maxGap,continuous]=sample;
    if(ob.good && ob.part) {
        lastClearOkFrame=frame.mono;
        return;
    }
    constexpr int maxPulseGapMs=350;
    // Never use a soft frame to authorize OK. Only an already lit
    // trial pulse can continue, within its original device deadline.
    const auto age=frame.mono-lastClearOkFrame;
    const bool same=!revoked && v.current==Decision::OK && !replaying &&
        continuous && lastClearOkFrame>0 && age>0 && age<=maxPulseGapMs &&
        d.industrial && !d.greenVerified && d.details.value("bench_y1_pulse",false) &&
        d.available() && locked.samePiece(d) && d.details.at("ro_mask")==signal::green &&
        monoMs()-frame.mono<=maxGap && v.evidence.contains("quality") &&
        engine->sameClosedRing(v.locked,v.evidence.at("quality"),frame.bgr,ob);
    if(!same) {
        event("OK_FRAME_LOST",ob.reason,true,{{"sample_frame",frame.seq},
              {"focus_block",ob.quality.value("focus_block","")},{"already_visible",v.current==Decision::OK},
              {"bore_ratio",ob.quality.value("bore_edge_gradient_ratio",Json(nullptr))}});
        interruptPiece(Interruption::ImageChanged);
    } else v.quality["ok_presence_confirmed"]=true;
}

void Station::Impl::advanceCycle(const FramePtr& frame, Observation&& ob, const DeviceSnapshot& d) {
    auto previous=cycle.state();
    const bool recovering=cycle.waitingForLight();
    const bool expired=cycle.lightRecoveryExpired();
    auto previousNumber=cycle.number();
    auto action=cycle.advance(*frame,ob,d);
    if(bench(cfg) && ((cycle.lightRecoveryExpired() && !expired) ||
                     (recovering && !cycle.waitingForLight() && cycle.state()==State::WaitPart))) {
        event("LIGHT_RECOVERY",cycle.lightRecoveryExpired()?"亮度恢复中断，需清台":"亮度恢复，重新就绪",false,
              {{"observation",ob.reason},{"frame_mean",ob.quality.value("frame_mean",Json(nullptr))},
               {"in_place",d.inPlace},{"single",ob.single},{"spec_id",ob.quality.value("spec_id","")}});
    }
    if(cycle.number()!=previousNumber) {
        event("CYCLE_OPEN",{},false,{{"di_us",d.industrial && d.arrivalUs>=originUs?
            Json(d.arrivalUs-originUs):Json(nullptr)},{"lux",d.lux?Json(*d.lux):Json(nullptr)},
            {"lux_age_ms",d.details.value("lux_age_ms",Json(nullptr))}});
        openCycle=true;
    }
    v.state=cycle.state();
    if(v.state!=State::WaitClear) v.okAwaitingClear=false;
    v.hint=cycle.hint();
    if(v.state==State::WaitPart || v.state==State::WaitClear) {
        const bool released=bench(cfg) && openCycle && previous==State::Stabilizing &&
                            action==Cycle::Wait && d.industrial && d.available() && !d.inPlace;
        const bool lostPart=bench(cfg) && openCycle && action==Cycle::Wait && d.available()
                            && d.inPlace && !ob.single && !ob.empty && !ob.reason.empty();
        if(released) v.setMessage(x1Released, View::Notice::X1Released);
        else if(lostPart) v.setMessage("本次未提交 · "+observationHint(ob), View::Notice::PartLost);
        cancelCycle(action==Cycle::Conflict?"图像与到位输入矛盾":!d.available()?"设备失效":
                    released?x1Released:ob.empty?"稳定前移走工件":lostPart?observationHint(ob):"未满足单件在位条件");
    }
    if(v.state!=previous) {
        if(v.state!=State::Inspecting) {
            Json details={{"observation",ob.reason},{"frame_mean",ob.quality.value("frame_mean",Json(nullptr))},
                          {"exposure_side",ob.quality.value("exposure_side","")},{"in_place",d.inPlace}};
            if(bench(cfg) && (ob.reason=="occlusion" || ob.quality.contains("open_bore_sample"))) {
                for(auto key:{"spec_id","guide_frame_mean","guide_area_px2","guide_hull_px2",
                              "outer_area_px2","outside_blob_px2","unresolved_open_outline",
                              "open_bore_sample","notch_edge_contrast","laplacian_variance","quality_tolerance"})
                    if(ob.quality.contains(key)) details[key]=ob.quality.at(key);
            }
            event("STATE",v.hint,false,std::move(details));
        }
        if(bench(cfg) && v.state==State::WaitPart && v.notice()!=View::Notice::General)
            v.setMessage("接件已启动，请按上方提示操作");
        if(v.state==State::WaitPart || v.state==State::WaitClear) manual=false;
    }
    updateGuidance(ob,d);
    if(action==Cycle::Conflict) fail(bench(cfg) ? "X1 持续遮挡但青框为空，请抽出纸片后确认恢复" :
                                     "图像与工件到位输入持续矛盾，请检查探头和遮挡");
    else if(action==Cycle::Lock || action==Cycle::Review) begin(frame,std::move(ob),d,action);
}

void Station::Impl::updateGuidance(const Observation& ob, const DeviceSnapshot& d) {
    if(v.state==State::Stabilizing && !ob.reason.empty()) {
        v.hint=ob.reason=="low_contrast_outline"?"轮廓偏暗，保持不动，等待复核":observationHint(ob);
    }
    if(bench(cfg) && !v.busy) {
        if(v.current!=Decision::None) v.hint="取下螺母并抽出 X1 纸片";
        else if(v.state==State::Stabilizing && d.inPlace && (ob.good ||
                ob.quality.value("unresolved_open_outline",false)))
            v.hint="请持续挡住 X1，等判定结果";
        else if(v.state==State::WaitClear) {
            if(d.inPlace) v.hint="请抽出 X1 纸片，并取走螺母";
            else if(!ob.empty && v.notice()==View::Notice::X1Released) v.hint="X1 提前松开，未提交，请取件重试";
            else if(cycle.waitingForLight()) {
                v.quality["waiting_for_light"]=true;
                if(ob.reason=="frame_exposure")
                    v.hint=ob.quality.value("exposure_side","")=="bright" ?
                        "偏亮，自动等待恢复，先别挡 X1" : "移开手，保留螺母，先别挡 X1";
                else if(ob.reason=="occlusion" && !ob.quality.value("unresolved_open_outline",false))
                    v.hint="移开遮挡，保留螺母，先别挡 X1";
                else v.hint=ob.empty ? "正在确认空台" : observationHint(ob);
            }
            else if(!ob.empty && cycle.lightRecoveryExpired() && ob.present)
                v.hint="上件中断，取走螺母，等可放件";
            else if(!ob.empty) v.hint=ob.present ? "取走工件，青框内只留底板" : observationHint(ob);
        } else if(v.state==State::WaitPart) {
            if(ob.empty) v.hint="可放件，孔对十字，再挡 X1";
            else if(ob.reason=="unknown_spec" || ob.reason=="spec_unverified" || ob.reason=="spec_ambiguous")
                v.hint=observationHint(ob);
            else if(ob.reason=="low_contrast_outline")
                v.hint=ob.quality.value("spec_label",std::string{})+"偏暗，补光或挡 X1 复核";
            else if(ob.good && ob.present && ob.single && ob.quality.contains("through_notch"))
                v.hint="疑似缺口，放稳后用纸片挡住 X1 至判定";
            else if(ob.good && ob.present && ob.single)
                v.hint=ob.quality.value("spec_label",std::string{})+"  放稳后用纸片挡住 X1";
            else v.hint=observationHint(ob);
        }
    }
    if(d.industrial && !d.available()) v.hint="等待设备就绪";
}
} // namespace iv
