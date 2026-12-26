#include "common/files.hpp"
#include "inspection/station_impl.hpp"

namespace iv {
// 同一个编号只有一次在途任务。离开原工位的物件不得重新获得输出资格。
void Station::Impl::disposition(const Ticket& t,Result& r,int64_t start) {
    Guard lock(mu);
    auto now=monoMs();
    auto live=devices->snapshot(now);
    if(!r.evidence.contains("vision_decision"))
        r.evidence["vision_decision"]={{"result",name(r.decision)},{"reason",r.reason}};
    const auto& gate=t.config.at("gate");
    if(now-start>=gate.at("inference_timeout_ms").get<int>()) fail("检测或存储超时");
    if(!v.cameraOk || !v.preview || v.preview->session!=t.frame->session ||
       (!(replaying && (v.paused || playbackDraining || playbackStaged)) &&
        now-feed.lastFrameMs()>=gate.at("camera_timeout_ms").get<int>())) fail("相机会话失效");
    if(live.industrial && (!live.linked || live.session!=locked.session)) fail("检测期间 CAN 失联");
    if(!locked.samePiece(live)) interruptPiece(Interruption::Removed);
    if(!fault.empty() || stopping) {
        r.reason=fault.empty()?"工位正在退出":fault;
        r.decision=Decision::Error;
    } else if(interruption!=Interruption::None && r.decision!=Decision::Error) {
        r.decision=Decision::Review;
        v.interruption=interruption;
        r.reason=interruptionText(interruption);
    }
    r.evidence["before_commit"]={{"elapsed_ms",now-start},{"in_place",live.inPlace},
        {"arrival",live.arrival},{"lux_status",live.luxStatus},{"output_revoked",revoked}};
}

Station::Impl::Outcome Station::Impl::inspect(Ticket ticket,Observation ob,int64_t start,
                                             std::vector<AlignedPart> previous) {
    health.pulse(Health::Inference,true);
    int64_t reserveStart=0,reserveEnd=0;
    writer.submit([this,&ticket,&reserveStart,&reserveEnd]{
        health.pulse(Health::Writer,true);
        reserveStart=monoUs();
        store->reserve(ticket);
        reserveEnd=monoUs();
        health.pulse(Health::Writer);
    }).get();
    Result r;
    try {
        bool skip;
        {Guard l(mu);skip=!fault.empty()||stopping||interruption!=Interruption::None;}
        if(skip) {ob.good=false;ob.reason="检测条件中断";}
        r=engine->inspect(ticket.frame->bgr,ob);
        engine->confirmRim(r,previous);
        if(r.evidence.contains("bank")) {
            const auto& b=r.evidence.at("bank");
            if(b.value("extract_ms",0.)+b.value("search_ms",0.)>=
               ticket.config.at("gate").at("inference_timeout_ms").get<int>()) {
                r.decision=Decision::Error;
                r.reason="特征提取或检索超时";
                r.evidence["backend_failure"]=r.reason;
            }
        }
    } catch(const BackendFailure& e) {
        r.decision=Decision::Error;
        r.reason=std::string("特征推理失败 ")+e.what();
        r.evidence["backend_failure"]=r.reason;
        r.evidence["quality"]=ob.quality;
    } catch(const std::exception& e) {
        r.decision=Decision::Error;
        r.reason=e.what();
        r.evidence["quality"]=ob.quality;
    }
    r.evidence["vision_input"]={{"good",ob.good},{"reason",ob.reason}};
    if(ticket.config.contains("active_fallback")) r.evidence["fallback"]=ticket.config.at("active_fallback");
    r.evidence["package"]=ticket.hash;
    r.evidence["lock_mono_ms"]=start;
    r.evidence["capture_mono_ms"]=ticket.frame->mono;
    r.evidence["reserve_ms"]=(reserveEnd-reserveStart)/1000.0;
    r.evidence["initial_queue_ms"]=(reserveStart-originUs-ticket.lockUs)/1000.0;
    r.evidence["after_inspect_ms"]=monoMs()-start;
    health.pulse(Health::Inference,true);
    auto ready=monoUs();
    auto committed=writer.submit([this,&ticket,&r,start,ready]{
        health.pulse(Health::Writer,true);
        auto commitStart=monoUs();
        r.evidence["write_queue_ms"]=(commitStart-ready)/1000.0;
        r.evidence["queue_ms"]=r.evidence.at("initial_queue_ms").get<double>()+(commitStart-ready)/1000.0;
        store->finish(ticket.id,r,[&](Result& result){disposition(ticket,result,start);});
        auto commitUs=monoUs()-originUs;
        auto end=monoMs();
        try {
            bool late,first;
            int64_t invalidation;
            {
                Guard l(mu);
                ++committedCount;
                invalidation=invalidatedAt;
                first=std::exchange(firstAfterLoad,false);
                late=(invalidation && end>=invalidation) ||
                    end-start>=ticket.config.at("gate").at("inference_timeout_ms").get<int>();
                if(late) ++lateCommits;
            }
            auto perf=processSample(runtime(ticket.config));
            perf["commit_ms"]=(commitUs+originUs-commitStart)/1000.0;
            perf["backend"]=ticket.config.at("mode")=="rules"?Json("opencv-cpu"):ticket.config.at("backend");
            store->record({{"device","station"},{"code","COMMITTED"},{"session_id",ticket.frame->session},
                   {"version",ticket.config.at("version")},{"backend_name",perf.at("backend")},
                   {"performance",std::move(perf)},{"first_after_load",first},
                   {"commit_id",ticket.id},{"late_commit",late},
                   {"timed_out",end-start>=ticket.config.at("gate").at("inference_timeout_ms").get<int>()},
                   {"invalidated_at",invalidation?Json(invalidation):Json(nullptr)},
                   {"inspection_id",ticket.id},{"mono_ms",end},{"elapsed_ms",end-start},{"run_us",commitUs},
                   {"cycle",ticket.cycle},{"decision",name(r.decision)},{"run_id",runId},
                   {"frame_id",ticket.frame->seq},{"package_sha256",ticket.hash}});
        } catch(const std::exception& e) {faultFromWorker(e.what());}
        health.pulse(Health::Writer);
        return end;
    }).get();
    health.pulse(Health::Inference);
    return {std::move(ticket),std::move(r),committed,start};
}

// 由控制线程在持有 mu 时调用。
void Station::Impl::begin(const FramePtr& f,Observation ob,const DeviceSnapshot& d,Cycle::Action action) {
    auto live=devices->snapshot();
    if(!d.available() || !live.available() || !d.samePiece(live) || !v.cameraOk ||
        !v.preview || v.preview->session!=f->session || monoMs()-f->mono>cfg.at("gate").at("max_gap_ms").get<int>()) {
        event("LOCK_REJECTED","锁帧前条件变化，请重新清台");
        cancelCycle("锁帧前条件变化");
        resetCycle();
        return;
    }
    if(action==Cycle::Review) {
        if(ob.good || ob.reason.empty()) ob.reason="连续稳定帧不足";
        ob.good=false;
    }
    ob.quality.erase("checking_focus");
    ob.quality.erase("blur_since_ms");
    if(bench(cfg)) v.setMessage("接件已启动，请按上方提示操作");
    firstLock=monoMs();
    Ticket t;
    t.lockUs=monoUs()-originUs;
    t.run=runId;
    t.id=uid();
    t.frame=f;
    t.hash=engine->hash();
    t.config=activeRecipe;
    if(!release.empty()) t.config["release"]=release;
    t.part=v.part;
    t.device=d.json();
    t.trigger=replaying?(manual?"replay_request":"replay_auto"):manual?"qt_request":d.industrial?"di_auto":"vision_auto";
    t.cycle=cycle.number();
    locked=d;
    lockedPart=PartSignature(ob);
    if(action!=Cycle::Lock) lockedPart.center.reset();
    invalidatedAt=0;
    revoked=manual=false;
    interruption=Interruption::None;
    v.id=t.id;
    v.busy=true;
    v.muted=false;
    v.current=Decision::None;
    v.reason.clear();
    v.interruption=Interruption::None;
    v.evidence=Json::object();
    v.clearImages();
    v.locked=f->bgr;
    v.lockedSeq=f->seq;
    v.state=State::Inspecting;
    v.hint=cycle.hint();
    try {
        pending=inference.submit([this,t=std::move(t),ob=std::move(ob),start=firstLock,
                                  prior=cycle.takeRimFrames()]() mutable {
            return inspect(std::move(t),std::move(ob),start,std::move(prior));
        });
        openCycle=false;
    } catch(...) {v.busy=false;throw;}
}

void Station::Impl::complete(bool drain) {
    if(!pending.valid() || (!drain && pending.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready))
        return;
    try {
        auto out=pending.get();
        auto& t=out.ticket;
        auto& r=out.result;
        Guard l(mu);
        if(!v.busy || v.id!=t.id || t.run!=runId || t.cycle!=cycle.number() || v.lockedSeq!=t.frame->seq)
            throw std::runtime_error("提交回执与在途工件不一致，请先对账。收到编号 "+t.id);
        devices->committed(t.id,r.decision,r.score);
        auto live=devices->snapshot();
        v.busy=false;
        if(r.decision==Decision::Error) {
            fail(r.reason);
            if(r.evidence.contains("backend_failure"))
                requestCpu(r.evidence.at("backend_failure").get<std::string>(),t.id);
        }
        if(out.committed-out.started>=t.config.at("gate").at("inference_timeout_ms").get<int>())
            fail("提交回执超时");
        bool eligible=!revoked && !stopping && !refresh && fault.empty() && !v.paused && v.cameraOk &&
            v.preview && v.preview->session==t.frame->session && live.available() && locked.samePiece(live);
        resetCycle();
        v.lastId=t.id;
        v.last=r.decision;
        v.elapsedMs=out.committed-out.started;
        v.reason=r.reason;
        v.overlay=r.overlay;v.aligned=r.aligned;v.heatmap=r.heatmap;
        v.pose=r.pose;v.rulesHeatmap=r.rulesHeatmap;
        v.evidence=std::move(r.evidence);
        // 提交前最后一帧可能来自已取走的工件，必须等回执之后的新图像确认在位。
        if(eligible) awaiting=r.decision;
        else {
            if(bench(cfg) && fault.empty() && !v.paused && r.decision==Decision::Review)
                v.setMessage("上件已记为 REVIEW，请单独留件。"+r.reason);
            event("HISTORY_ONLY",fault.empty()?"本件已失去现场输出资格":fault,true);
        }
    } catch(const std::exception& e) {
        Guard l(mu);
        v.busy=false;
        unresolved=v.id;
        event("CYCLE_FAILED",e.what());
        fail(std::string("单件收尾失败 ")+v.id+" "+e.what());
    }
}
} // namespace iv
