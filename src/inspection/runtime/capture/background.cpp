#include "inspection/station_impl.hpp"
#include "common/signals.hpp"
#include "vision/background/desk_sample.hpp"

namespace iv {
namespace {
void checkIdle(const View& v,const DeviceSnapshot& d) {
    if(!v.paused || v.state!=State::Paused || v.busy || v.ngNeedsAck || v.sampling || !v.error.empty())
        throw std::runtime_error("请确认上件结果、清台并暂停接件");
    if(!v.cameraOk || !v.preview) throw std::runtime_error("请等待相机恢复");
    if(!d.linked || !d.luxOk || !d.roValid || d.details.at("ro_mask")!=signal::off)
        throw std::runtime_error("请等待通信正常、输出全关");
    if(d.inPlace || d.pressed) throw std::runtime_error("请抽出 X1 纸片并松开 X2");
}
}

void Station::background(std::string slot,bool learn,Reply reply) {
    auto& p=*impl_;
    try {
        Impl::Guard lock(p.mu);
        if(p.replaying || !bench(p.cfg) || !p.cfg.contains("bench_specs") ||
           (!deskSlot(slot) && (learn || slot!="factory")))
            throw std::runtime_error("该配置不支持所选底板");
        if(p.deskTask || p.change || p.switching || p.stopping || p.retry || p.refresh ||
           !p.engine || p.openCycle || p.restartPending || !p.unresolved.empty())
            throw std::runtime_error("请等待工位完成当前操作");
        auto io=p.devices->snapshot();
        checkIdle(p.v,io);
        p.exposure.restore();
        p.feed.discardFrame();
        p.v.pausedQuality=Json::object();
        p.deskTask=Impl::DeskTask{slot,learn,reply,monoMs(),std::move(io),p.v.preview->session,0,{}};
        p.v.background.update({{"busy",true},{"progress",0},{"total",learn ? deskSampleCount : 0}});
        p.wake.notify_one();
    } catch(const std::exception& e) {reply({},e.what());}
}

// Called under mu on the controller thread. Count button/arrival edges too,
// so even a brief X1 or X2 transition between camera frames cancels learning.
void Station::Impl::checkDeskTask() const {
    const auto& task=*deskTask;
    const auto now=monoMs();
    auto io=devices->snapshot();
    checkIdle(v,io);
    if(stopping || pending.valid() || !fault.empty() || retry || refresh ||
       io.session!=task.io.session || io.arrival!=task.io.arrival || io.ack!=task.io.ack ||
       task.camera!=v.preview->session)
        throw std::runtime_error("相机、输入或工位状态变化，请重新操作");
    if(now-task.start>9000) throw std::runtime_error("空台采集超时，请检查相机");
}

// Own the same per-frame path as paused preview. No second camera handle,
// output command, trigger, or queued inspection participates in this operation.
void Station::Impl::backgroundStep(const FramePtr& frame) {
    Reply done;
    std::string failure;
    Json status;
    try {
        auto& task=*deskTask;
        {
            Guard lock(mu);
            checkDeskTask();
            if(!frame || frame->mono<=task.start) return;
            const auto& ae=frame->metadata.at("face_exposure");
            if(ae.at("settling")==true || ae.at("ticks")!=0 || ae.at("backlight_off")==true ||
               ae.at("brightness")!=0) return;
            if(frame->session!=task.camera || (task.last &&
               (frame->mono<=task.last || frame->mono-task.last>cfg.at("gate").at("max_gap_ms").get<int>())))
                throw std::runtime_error("采集不连续，保留原背景，请重新学习");
            task.last=frame->mono;
            if(task.learn) {
                task.frames.push_back(frame->bgr);
                v.background["progress"]=task.frames.size();
                if(task.frames.size()<deskSampleCount) return;
            }
        }
        // Build the immutable image first. Only the final index write makes
        // it active across restarts. Disk work stays outside the UI mutex.
        auto next=desks.prepare(cfg,task.slot,task.learn ? learnDesk(task.frames,cfg) : cv::Mat{});
        engine->setDesk(next.active);
        bool writing=false;
        try {
            if(task.slot!="factory") {
                if(auto issue=deskIssue(frame->bgr,cfg);!issue.empty()) throw std::runtime_error(issue);
                if(engine->previewQuality(frame->bgr).value("reason","")!="empty")
                    throw std::runtime_error("空台与所选底板不符，请清台或重新学习");
            }
            {Guard lock(mu);checkDeskTask();}
            writing=true;
            next.commit(cfg);
            Guard lock(mu);
            checkDeskTask();
            desks=std::move(next);
        } catch(...) {
            engine->setDesk(desks.active);
            if(writing) {
                try {desks.commit(cfg);}
                catch(...) {Guard lock(mu);desks.error="背景索引写入失败，请检查存储并恢复原木桌";}
            }
            throw;
        }
    } catch(const std::exception& e) {failure=e.what();}
    {
        Guard lock(mu);
        auto& task=*deskTask;
        done=std::move(task.reply);
        v.background=status=desks.status();
        v.setMessage(failure.empty()?"背景已更新，保持暂停，清台后开始接件":failure);
        event(failure.empty()?(task.learn?"DESK_LEARNED":"DESK_SELECTED"):"DESK_REJECTED",failure,false,
              {{"slot",task.slot},{"samples",task.frames.size()},{"desk",status}});
        v.quality=Json::object();
        exposure=FaceExposure{};
        resetCycle();
        deskTask.reset();
    }
    done(std::move(status),failure);
}
}
