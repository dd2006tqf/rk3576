#include "inspection/station_impl.hpp"
#include "common/signals.hpp"

namespace iv {
RuntimeBackend Station::Impl::prepareBackend(const Json& config,const std::string& reason) {
    // 准备期间控制线程继续接收监督探测，推理线程仍受独立看门狗限制。
    auto task=inference.submit([this,config,reason]{
        health.pulse(Health::Inference,true);
        try {
            auto loaded=loadBackend(config,reason);
            if(loaded.model && !desks.active.digest.empty()) loaded.model->setDesk(desks.active);
            health.pulse(Health::Inference);
            return loaded;
        } catch(...) {health.pulse(Health::Inference);throw;}
    });
    while(task.wait_for(std::chrono::milliseconds(100))!=std::future_status::ready)
        probe(monoMs());
    return task.get();
}

void Station::Impl::activate(RuntimeBackend& next) {
    firstAfterLoad=true;
    engine.swap(next.model);
    activeRecipe.swap(next.recipe);
    v.backend=std::move(next.status);
    event(v.backend.at("degraded")==true?"CPU_ACTIVATED":"BACKEND_READY",
          v.backend.value("reason",""),false,{{"backend",v.backend}});
}
void Station::Impl::requestCpu(const std::string& why,const std::string& id) {
    if(!hasCpuFallback(cfg) || v.backend.value("degraded",false)) return;
    v.backend["pending"]=true;
    v.backend["reason"]=why;
    v.setMessage("RKNN 不可用，确认恢复时将加载 CPU 备用包并自检");
    event("CPU_REQUESTED",why,false,{{"inspection_id",id}});
}

void Station::Impl::recover() {
    const auto start=monoMs();
    uint64_t before;
    std::string fallbackReason;
    {
        Guard l(mu);
        if(fault.empty() || v.busy) return;
        before=generation;
        if(v.backend.value("pending",false) || v.backend.value("degraded",false))
            fallbackReason=v.backend.at("reason").get<std::string>();
        if(!v.cameraOk || devices->stopped() || !devices->snapshot().available()) {
            v.setMessage("相机、到位模块或照度仍未就绪，请恢复后重新确认");
            event("RECOVERY_DENIED",v.message());
            return;
        }
    }
    try {
        auto record=writer.submit([this,id=unresolved]{
            health.pulse(Health::Writer,true);
            store->recover();
            auto result=id.empty()?Json(nullptr):store->receipt(id);
            health.pulse(Health::Writer);
            return result;
        }).get();
        auto next=prepareBackend(cfg,fallbackReason);
        struct Recovery {
            Devices* active=nullptr;
            ~Recovery(){if(active) active->endRecovery();}
        } recovery;
        if(industrial(cfg)) {
            const auto previous=devices->beginRecovery();
            recovery.active=devices.get();
            waitForDevices(*devices,false,previous);
        }
        Guard l(mu);
        if(!unresolved.empty()) {
            if(!record.is_null()) {
                for(auto decision:{Decision::OK,Decision::NG,Decision::Review,Decision::Error}) {
                    if(record.at("result")!=name(decision)) continue;
                    std::optional<double> score;
                    if(record.at("score").is_number()) score=record.at("score").get<double>();
                    devices->committed(unresolved,decision,score);
                    v.last=decision;
                    v.lastId=unresolved;
                    event("RECONCILED",record.at("reason").get<std::string>(),true);
                    break;
                }
            } else event("NOT_RESERVED",unresolved);
            unresolved.clear();
        }
        recoveryMs=monoMs()-start;
        const auto ready=devices->snapshot();
        if(stopping || !v.cameraOk || !ready.available() || (ready.industrial && ready.details.at("ro_mask")!=signal::off) || before!=generation ||
           !health.json().at("fault").get<std::string>().empty()) {
            v.setMessage("设备状态已变化，请排障后再次确认");
            event("RECOVERY_DENIED",v.message());
            return;
        }
        activate(next);
        fault.clear();
        v.error.clear();
        ++generation;
        resetCycle();
        v.setMessage("故障已解除，请重新清台");
        restartPending=false;
        event("RECOVERED",v.message(),false,{{"recovery_ms",recoveryMs},{"devices",ready.json()}});
    } catch(const std::exception& e) {
        Guard l(mu);
        v.setMessage(std::string("恢复失败 ")+e.what());
        event("RECOVERY_DENIED",v.message());
    }
}
} // namespace iv
