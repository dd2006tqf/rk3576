#include "common/files.hpp"
#include "inspection/station_impl.hpp"
#include "common/signals.hpp"

namespace iv {
namespace {
std::string deviceBlocker(const DeviceSnapshot& s,bool requireTcp) {
    const auto& light=s.details.at("light");
    const auto& tcp=s.details.at("tcp");
    if(s.industrial) {
        if(!s.linked) return "等待 CAN 输入稳定  "+s.details.at("can").value("error","");
        if(!s.roValid || s.details.at("ro_mask")!=signal::off) return "等待继电器清零回读";
        if(!s.luxOk) return "等待 CAN 重连后的合格照度  "+s.luxStatus+"  "+light.value("error","");
    } else if(s.luxStatus!="UNCONFIGURED" && !s.luxFresh) {
        return "等待照度传感器首个有效样本  "+light.value("error","");
    }
    if(requireTcp && tcp.at("enabled")==true && tcp.at("listening")!=true)
        return "等待网关监听  "+tcp.value("error","");
    return {};
}
} // namespace

// 此时新设备尚未接入监督线程，输出保持 Boot 清零。候选的按键不触发确认。
void Station::Impl::waitForDevices(Devices& candidate,bool requireTcp,const std::string& previousSession) {
    const auto deadline=monoMs()+5000;
    while(!stopping) {
        const auto now=monoMs();
        probe(now);
        auto faultText=candidate.stalled(now);
        if(!faultText.empty()) throw std::runtime_error(faultText);
        auto state=candidate.snapshot();
        auto reason=!previousSession.empty() && state.session==previousSession?
            std::string("等待 CAN 重新建立会话"):deviceBlocker(state,requireTcp);
        if(reason.empty()) return;
        if(now>=deadline) throw std::runtime_error("新通信参数未就绪  "+reason);
        std::unique_lock<std::mutex> l(mu);
        wake.wait_for(l,std::chrono::milliseconds(40),[this]{return stopping.load();});
    }
    throw std::runtime_error("正在退出，取消设备切换");
}

// 调用方持有 mu。切换不带入旧帧、按钮、到位边沿、消音或放行资格。
void Station::Impl::adoptDevices(std::shared_ptr<Devices> next,DeviceSnapshot first) {
    devices=std::move(next);
    startup=monoMs();
    alarmAck.observeX2(first.ack);
    acknowledge=retry=false;
    locked=DeviceSnapshot{};
    v.devices=first.json();
    v.muted=false;
    feed.discardFrame();
    refresh=true;
}

void Station::Impl::applyRecipe(Change c) {
    std::string error;
    try {
        if(c.cfg.contains("replay_input")) throw std::invalid_argument("现场配方不能指定回放输入");
        for(auto key:{"storage","station_id"})
            if(cfg.at(key)!=c.cfg.at(key)) throw std::runtime_error(std::string("更改 ")+key+" 需停止工位");
        const bool tcpChanged=cfg.at("tcp")!=c.cfg.at("tcp");
        const bool reconnect=tcpChanged || cfg.at("profile")!=c.cfg.at("profile") ||
            cfg.at("io")!=c.cfg.at("io") || cfg.at("light")!=c.cfg.at("light") || devices->stopped();
        auto next=prepareBackend(c.cfg);
        std::shared_ptr<Devices> candidate;
        if(reconnect || !c.save)
            candidate=std::make_shared<Devices>(c.cfg,Devices::Startup::Prepare);
        if(c.save) {
            Cycle nextCycle(c.cfg.at("gate"),cycle.number(),bench(c.cfg));
            const bool reopen=c.cfg.at("camera")!=cfg.at("camera") ||
                c.cfg.at("gate").at("camera_timeout_ms")!=cfg.at("gate").at("camera_timeout_ms") ||
                captureOnly(cfg)!=captureOnly(c.cfg);
            auto previous=devices;
            std::shared_ptr<Devices> standby;
            if(reconnect) {
                standby=std::make_shared<Devices>(cfg,Devices::Startup::Restore);
                {
                    Guard lock(mu);
                    if(!v.paused || v.busy || v.sampling || pending.valid() || !unresolved.empty())
                        throw std::runtime_error("通信切换前请暂停、排空任务并核实未完成的事务");
                    revoke("切换设备配置");
                    event("DEVICE_CHANGE_BEGIN","",false,{{"candidate_version",c.cfg.at("version")},
                          {"candidate_sha256",sha256(c.cfg.dump())}});
                }
                flushEvents(true);
            }
            if(reopen) stopCamera();
            bool stoppedOld=false,writing=false;
            try {
                if(reopen) {startCamera(c.cfg);waitForCamera();}
                if(reconnect) {
                    previous->publish(State::Paused,false,false,true,{});
                    previous->shutdown();
                    stoppedOld=true;
                    flushEvents(true);
                    if(!previous->outputsCleared())
                        throw std::runtime_error("原控制板输出清零未确认，不能切换通信");
                    candidate->startAfter(*previous);
                    waitForDevices(*candidate,tcpChanged);
                }
                if(stopping) throw std::runtime_error("正在退出，取消配方切换");
                if(reopen) {
                    Guard lock(mu);
                    if(feed.ended || !v.cameraOk || !v.preview ||
                       monoMs()-feed.lastFrameMs()>=c.cfg.at("gate").at("camera_timeout_ms").get<int>())
                        throw std::runtime_error("切换期间相机中断，请检查采集设备");
                }
                writing=true;
                writeAtomic(configPath,c.cfg.dump(2)+"\n");
            } catch(const std::exception& ex) {
                // rename 成功后目录同步仍可能报错，运行态与下次启动均应保留原配方。
                if(writing) {
                    try {writeAtomic(configPath,cfg.dump(2)+"\n");}
                    catch(const std::exception& e) {faultFromWorker(std::string("原配方写回失败  ")+e.what());}
                }
                if(stoppedOld) {
                    candidate->shutdown();
                    const auto diagnostic=candidate->snapshot().json();
                    if(!candidate->outputsCleared() || !previous->outputsCleared())
                        faultFromWorker("切换时未确认输出清零，请检查控制板");
                    if(!stopping) {
                        try {
                            standby->startAfter(*previous);
                            auto first=standby->snapshot();
                            Guard lock(mu);
                            adoptDevices(standby,std::move(first));
                        } catch(const std::exception& e) {
                            faultFromWorker(std::string("原通信会话恢复失败  ")+e.what());
                        }
                    }
                    Guard lock(mu);
                    event("DEVICE_CHANGE_ROLLBACK",ex.what(),false,
                          {{"candidate_version",c.cfg.at("version")},{"candidate",diagnostic}});
                }
                if(reopen) {
                    stopCamera();
                    if(!stopping) {
                        try {startCamera(cfg);} catch(const std::exception& e){faultFromWorker(e.what());}
                    }
                }
                throw;
            }
            Guard lock(mu);
            if(reconnect) adoptDevices(candidate,candidate->snapshot());
            cfg=std::move(c.cfg);
            activate(next);
            cycle=std::move(nextCycle);
            ++generation;
            v.quality=Json::object();
            v.clearImages();
            v.id.clear();v.reason.clear();v.interruption=Interruption::None;v.lockedSeq=0;
            v.evidence=Json::object();
            resetCycle();
            event("RECIPE_APPLIED",cfg.at("version").get<std::string>(),false,
                  {{"recipe_sha256",sha256(cfg.dump())},{"devices_reopened",reconnect}});
        }
    } catch(const std::exception& e){error=e.what();}
    {Guard lock(mu);switching=false;}
    c.reply(Json::object(),error);
}
} // namespace iv
