#include "inspection/station_impl.hpp"

namespace iv {
namespace {
constexpr const char* ngPrompt="NG 已锁定，按 X2 或点「消音」";
}

void Station::Impl::revoke(const std::string& reason) {
    cancelCycle(reason);
    if(v.current!=Decision::None || awaiting!=Decision::None || (v.busy && !revoked)) {
        invalidatedAt=monoMs();
        event("OUTPUT_REVOKED",reason,!v.busy,{{"invalidated_at",invalidatedAt},
              {"run_us",monoUs()-originUs},{"commit_id",v.busy?v.id:v.lastId}});
    }
    v.current=Decision::None;
    if(bench(cfg) && fault.empty()) v.muted=false;
    awaiting=Decision::None;
    revoked=true;
    manual=false;
}

void Station::Impl::interruptPiece(Interruption why) {
    // 一件只记录第一次中断，后续变化仍撤销输出资格。
    if(v.busy && interruption==Interruption::None) interruption=why;
    revoke(interruptionText(why));
}

void Station::Impl::fail(const std::string& why) {
    if(fault.empty()) {
        fault=why;
        ++generation;
        recordFault(why);
        v.muted=false;
    }
    revoke(why);
    if(bench(cfg)) v.paused=true;
    v.error=fault;
    v.hint="故障暂停，请排障并确认恢复";
    v.state=State::Fault;
}
void Station::Impl::faultFromWorker(const std::string& why){Guard l(mu);fail(why);wake.notify_all();}
bool Station::Impl::holdingNg() const {
    return bench(cfg) && v.current==Decision::NG;
}
void Station::Impl::ackButton(bool physical) {
    const auto press=alarmAck.press(physical);
    if(press==AlarmAck::Press::Stale) return;
    const bool confirmed=press==AlarmAck::Press::NgConfirmed;
    if(confirmed) event("NG_ACK",physical?"X2":"屏幕确认",true);
    if(v.current==Decision::NG || !fault.empty()) v.muted=true;
    if(!fault.empty() && !v.busy) acknowledge=true;
    v.setMessage(confirmed?"已确认 NG，请隔离本件":"已收到确认请求");
    if(confirmed && fault.empty())
        v.hint=v.paused?"已确认，清台后点开始接件":"已消音，取件并抽出 X1 纸片";
    event("ACK",v.message(),confirmed || v.current!=Decision::None);
    wake.notify_all();
}

void Station::Impl::supervise() {
    while(!stopping) {
        auto deadline=Clock::now()+std::chrono::milliseconds(20);
        try {
            std::shared_ptr<Devices> current;
            bool ready;
            {Guard lock(mu);current=devices;ready=v.state!=State::Boot;}
            auto now=monoMs();
            auto d=current->snapshot(now);
            auto detail=d.json();
            auto stalled=health.tick(ready,current->stopped()?std::string{}:current->stalled(now));
            Guard lock(mu);
            if(current!=devices) continue;
            if(!stalled.empty()) fail(stalled);
            v.devices=std::move(detail);
            if(alarmAck.observeX2(d.ack) && !switching) ackButton(true);
            auto& g=cfg.at("gate");
            const auto lastCapture=feed.lastFrameMs();
            const bool holding=replaying && (playbackDraining || v.paused || playbackStaged);
            v.cameraOk=lastCapture && (holding || now-lastCapture<g.at("camera_timeout_ms").get<int>()) &&
                       !feed.ended && !v.playbackEnded;
            if(!switching) {
                if(feed.ended || (lastCapture && !v.cameraOk && !v.playbackEnded))
                    fail(feed.error.empty()?(replaying?"回放帧间隔已超限，请等待下一帧再确认":"相机断流"):feed.error);
                if(d.industrial && !d.linked && now-startup>cfg.at("io").at("stale_ms").get<int>())
                    fail("CAN 输入过期或设备离线");
                if(d.industrial && !d.luxOk && (d.luxStatus=="UNCONFIGURED" || d.luxStatus=="OUT_OF_RANGE" ||
                   now-startup>=cfg.at("light").at("stale_ms").get<int>())) {
                    if(v.busy) interruptPiece(Interruption::LightLost);
                    else fail("照度过期或超出已配置范围");
                }
                if(v.busy && now-firstLock>=g.at("inference_timeout_ms").get<int>())
                    fail("检测或存储超时");
                if(holdingNg()) {
                    if(d.session!=locked.session || !d.linked || !d.luxOk ||
                       locked.details.at("light").at("epoch")!=d.details.at("light").at("epoch"))
                        fail("报警期间设备连接中断，请核对 NG 并确认恢复");
                    else if(!locked.samePiece(d)) revoked=true;
                } else if((v.busy || awaiting!=Decision::None || v.current!=Decision::None) && !locked.samePiece(d))
                    interruptPiece(Interruption::InputChanged);
            }
            recordTimeline(now);
            const bool active=!stopping && !switching && !v.paused && v.current!=Decision::None && fault.empty();
            devices->publish(stopping || switching || (bench(cfg) && v.paused)?State::Paused:v.state,v.cameraOk,
                active && !revoked,v.muted,locked,active && holdingNg()?v.lastId:std::string{});
        } catch(const std::exception& e) {faultFromWorker(e.what());}
        std::this_thread::sleep_until(deadline);
    }
    Guard lock(mu);
    devices->publish(State::Paused,false,false,true,{});
}

// 回执落库后，只有新的在位帧才能将结果交给监督线程。
void Station::Impl::showPendingResult(const DeviceSnapshot& d) {
    if(awaiting==Decision::None || !d.available() || revoked) return;
    const auto current=devices->snapshot();
    if(!locked.samePiece(current) || !current.available()) {
        revoke("提交后在位条件变化");
        return;
    }
    v.current=std::exchange(awaiting,Decision::None);
    v.okAwaitingClear=bench(cfg) && v.current==Decision::OK;
    if(holdingNg()) {
        alarmAck.latchNg(current.ack);
        v.setMessage("NG 已锁定，取件或松开 X1 后仍需确认");
    }
    event("RESULT_VISIBLE",name(v.current),true);
    if(holdingNg()) {
        // 此帧已用于确认在位，后续帧才可处理消音和清台。
        v.hint=ngPrompt;
        event("NG_LATCHED",v.reason,true);
    }
}

void Station::Impl::holdNg(const Frame& frame,const Observation& ob,const DeviceSnapshot& sampled) {
    // 只锁存已经过提交和新帧确认的台架 NG。离位时撤销本件有效位，保留报警与原编号。
    const auto live=devices->snapshot();
    if(!locked.samePiece(sampled) || !locked.samePiece(live) || !ob.present || !ob.single ||
       !lockedPart.matches(PartSignature(ob))) revoked=true;
    if(cycle.clearReject(frame,ob,sampled,live,alarmAck.confirmedAt())) {
        event("NG_CLEARED","已确认，X1 空闲且空台稳定",true);
        revoke("NG 已确认并清台");
        v.state=cycle.state();
        v.hint="可放件，孔对十字，再挡 X1";
        v.setMessage("上件 NG 已确认，等待下一件");
        event("STATE",cycle.hint(),false,{{"in_place",false},{"observation",ob.reason}});
    } else if(v.ngNeedsAck) v.hint=ngPrompt;
    else if(live.inPlace) v.hint="已消音，抽出 X1 纸片并取件";
    else if(!ob.empty) v.hint="已消音，取走螺母，清空青框";
    else v.hint="已消音，正在确认空台";
}
} // namespace iv
