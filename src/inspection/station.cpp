#include "inspection/station_impl.hpp"
#include <iostream>

namespace iv {
Station::Impl::Impl(fs::path path,Json build,const Playback& playback):
    configPath(std::move(path)),cfg(playback.settings(configPath)),release(std::move(build)),
    replaying(!playback.input.empty()),playbackCount(playback.count),cycle(cfg.at("gate"),0,bench(cfg)) {
    checkConfig(cfg);
#ifdef IV_ENABLE_PIXEL_BENCH
    if(!bench(cfg) || replaying || !release.empty())
        throw std::invalid_argument("试运行程序只允许独立的实机像素配方");
#endif
    if(bench(cfg)) {
        v.paused=true;
        v.hint="清台后点开始接件，启用声光";
    }
    fs::create_directories(runtime(cfg));
    instance=std::make_unique<QLockFile>(QString::fromStdString((runtime(cfg)/"station.lock").string()));
    instance->setStaleLockTime(0);
    if(!instance->tryLock()) throw std::runtime_error("另一进程正在使用该工位运行目录");
    if(bench(cfg) && cfg.contains("bench_specs") && !replaying) {
        desks=DeskProfiles::load(cfg);
        v.background=desks.status();
        if(!desks.error.empty()) v.setMessage(desks.error);
    }
    runId=health.json().at("run_id").get<std::string>();
    launch=writer.submit([this]{
        auto db=std::make_unique<Store>(cfg);
        auto start=db->beginRun(health.json(),release);
        store=std::move(db);
        return start;
    }).get();
    restartPending=true;
    try {
        auto ids=writer.submit([this]{
            auto pendingIds=store->recover();
            recoveryMs=monoMs()-startup;
            store->log({{"device","process"},{"code","STARTUP_RECOVERY"},{"recovery_ms",recoveryMs},
                        {"pending_ids",pendingIds},{"restart_reason",launch.at("restart_reason")}});
            return pendingIds;
        }).get();
        restartPending=!ids.empty() || launch.at("requires_confirmation")==true;
        if(!ids.empty()) fail("已将上次中断的工件记为 ERROR，请确认恢复 "+ids.front());
        else if(restartPending) fail("上次运行未正常结束或未确认恢复，请检查现场并确认");
    } catch(const std::exception& e) {fail(e.what());}
    devices=std::make_shared<Devices>(cfg);
    if(industrial(cfg)) {
        const auto initial=devices->snapshot();
        if(initial.luxStatus=="UNCONFIGURED")
            fail("照度协议未配置，请暂停并应用完整的照度档案  "+initial.details.at("light").value("error",""));
    }
    startup=monoMs();
    try {
        supervisor=std::thread([this]{supervise();});
        controller=std::thread([this]{run();});
    } catch(...) {shutdown();throw;}
}
Station::Impl::~Impl(){shutdown();}
void Station::Impl::shutdown() noexcept {
    stopping=true;
    wake.notify_all();
    if(supervisor.joinable()) supervisor.join();
    if(controller.joinable()) controller.join();
    stopCamera();
    inference.stop();
    if(devices) {
        devices->shutdown();
        {Guard l(mu);finishClips(monoMs(),true);}
        try {flushEvents();}
        catch(const std::exception& e){std::cerr<<e.what()<<'\n';}
    }
    reader.stop();
    try {
        writer.submit([this]{
            auto db=std::move(store);
            db->reconcileEvents();
            db->log({{"device","process"},{"code","RUN_STOP"},{"boot_id",launch.at("boot_id")},
                     {"mono_ms",monoMs()},{"capture",feed.status(replaying)},
                     {"requires_confirmation",restartPending || !unresolved.empty() || v.ngNeedsAck},
                     {"pending_id",unresolved},{"health",health.json()},{"journal",db->logStatus()},
                     {"release",release},{"fault",fault},{"late_commits",lateCommits}});
        },SIZE_MAX).get();
    }
    catch(const std::exception& e){std::cerr<<e.what()<<'\n';}
    writer.stop();
}

void Station::Impl::probe(int64_t now) {
    health.pulse(Health::Controller);
    if(now<nextProbe) return;
    nextProbe=now+500;
    auto probeOne=[this](Worker& worker,std::future<void>& last,Health::Loop loop){
        if(last.valid()) {
            if(last.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready) return;
            last.get();
        }
        last=worker.submit([this,loop]{health.pulse(loop);});
    };
    probeOne(writer,writerProbe,Health::Writer);
    probeOne(inference,inferenceProbe,Health::Inference);
}

void Station::Impl::step() {
    auto now=monoMs();
    probe(now);
    complete();
    std::optional<Change> next;
    FramePtr frame,preview;
    bool reconnectNow=false,confirm=false,busy=false,desk=false;
    {
        std::unique_lock<std::mutex> lock(mu);
        wake.wait_for(lock,std::chrono::milliseconds(15),[this] {
            return stopping || feed.hasFrame() || (change && !v.busy) || acknowledge || retry;
        });
        if(stopping) return;
        busy=v.busy;
        if(change && !busy) {
            next=std::move(change);
            change.reset();
            switching=next->save;
        }
        if(v.cameraOk) reconnectSeconds=1;
        reconnectNow=std::exchange(retry,false);
        confirm=std::exchange(acknowledge,false);
        if(!next && refresh && !busy) resetCycle();
        frame=feed.takeFrame();
        capture.collect(frame,cfg,feed.ended || !fault.empty());
        if(!frame || !engine || !v.cameraOk || !fault.empty() ||
           frame->mono<=notBefore || monoMs()-frame->mono>cfg.at("gate").at("max_gap_ms").get<int>())
            frame.reset();
        desk=deskTask.has_value();
        if(v.paused && !desk) {
            // The bench can show lighting problems before enabling X1 or any
            // outputs. Never feed this path into consume(), even across resume.
            if(frame && !busy && !replaying && bench(cfg) && !v.ngNeedsAck &&
               v.state==State::Paused && frame->mono-v.pausedQuality.value("frame_mono_ms",int64_t{})>=200)
                preview=frame;
            frame.reset();
        }
    }
    if(next) {applyRecipe(std::move(*next));return;}
    if(desk) {
        if(reconnectNow || confirm) {
            Guard lock(mu);
            retry=reconnectNow;
            acknowledge=confirm;
        }
        backgroundStep(frame);
        return;
    }
    if(reconnectNow) devices->retry();
    if(!busy) reconnect(monoMs(),reconnectNow);
    if(confirm) {recover();return;}
    if(preview && !reconnectNow) previewPaused(preview);
    if(frame) consume(frame);
    if(replaying) endPlayback();
}

void Station::Impl::run() {
    int64_t nextEvents=0,nextMaintain=monoMs()+60000;
    try {
        probe(monoMs());
        auto next=prepareBackend(cfg);
        Guard lock(mu);
        activate(next);
    } catch(const std::exception& e) {
        Guard lock(mu);
        fail(e.what());
        requestCpu(e.what());
    }
    while(!stopping) {
        try {
            step();
            auto now=monoMs();
            if(now>=nextEvents) {nextEvents=now+200;flushEvents();}
            if(now>=nextMaintain && !pending.valid()) {
                nextMaintain=now+60000;
                writer.submit([this,root=runtime(cfg),version=cfg.at("version")]{
                    health.pulse(Health::Writer,true);
                    try {
                        store->record({{"device","process"},{"code","RESOURCES"},{"run_id",runId},
                                    {"session_id",runId},{"version",version},{"status",runtimeStatus()},
                                    {"mono_ms",monoMs()},{"metrics",resources(root)}});
                        store->maintain();
                    }
                    catch(const std::exception& e){faultFromWorker(e.what());}
                    health.pulse(Health::Writer);
                });
            }
        } catch(const std::exception& e) {
            faultFromWorker(e.what());
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
    }
    {Guard l(mu);revoke("工位退出");}
    complete(true);
}
} // namespace iv
