#include "inspection/station_impl.hpp"
#include <iostream>

namespace iv {
void StationTimeline::append(int64_t now,Json sample) {
    samples.emplace_back(now,std::move(sample));
    while(samples.size()>310 || samples.front().first<now-historyMs) samples.pop_front();
}

Json StationTimeline::range(int64_t from,int64_t through) const {
    Json frames=Json::array();
    for(const auto& [at,sample]:samples)
        if(at>=from && at<=through) frames.push_back(sample);
    return frames;
}

std::optional<Json> StationTimeline::takeFollowup(int64_t now,bool drain) {
    if(clips.empty() || (!drain && now<clips.front().at+clipMs)) return std::nullopt;
    const auto clip=std::move(clips.front());
    clips.pop_front();
    const auto end=clip.at+clipMs;
    return Json{{"clip_id",clip.key},{"trigger_ms",clip.at},
                {"stopped_early",now<end},{"after",range(clip.at+1,end)}};
}

// 以下短操作的调用者持有 mu。磁盘、网络、模型推理和 join 均在锁外进行。
void Station::Impl::recordTimeline(int64_t now) {
    if(!timeline.due(now)) return;
    const auto lastCapture=feed.lastFrameMs();
    Json sample={{"mono_ms",now},{"utc_ms",utcMs()},{"state",int(v.state)},{"camera_ok",v.cameraOk},
                 {"frame_id",v.preview?Json(v.preview->seq):Json(nullptr)},
                 {"camera_session",v.preview?v.preview->session:""},
                 {"frame_age_ms",lastCapture?Json(std::max<int64_t>(0,now-lastCapture)):Json(nullptr)},
                 {"pending_id",v.busy?v.id:unresolved},{"last_commit",v.lastId},
                 {"invalidated_at",invalidatedAt?Json(invalidatedAt):Json(nullptr)},
                 {"current",v.current==Decision::None?Json(nullptr):Json(name(v.current))},
                 {"writer_depth",writer.snapshot().waiting},{"inference_depth",inference.snapshot().waiting}};
    for(auto key:{"session","frame_id","frame_mono_ms","frame_mean","exposure_side","reason",
                  "saturation_ratio","laplacian_variance","align_ms"})
        sample["quality"][key]=v.quality.value(key,Json(nullptr));
    sample["recipe_version"]=cfg.at("version");
    for(auto key:{"io_session","linked","di_mask","di_age_ms","ro_valid","ro_mask",
                  "lux","lux_age_ms","lux_status","arrival","in_place"})
        sample[key]=v.devices.value(key,Json(nullptr));
    timeline.append(now,std::move(sample));
    finishClips(now,false);
}

void Station::Impl::recordFault(const std::string& why) {
    const auto at=monoMs();
    const auto key=std::to_string(generation);
    if(timeline.clipsFull()) finishClips(at,true);
    timeline.trigger(at,key);
    event("FAULT",why,false,{{"health",health.json()},{"clip_id",key},
          {"before",timeline.before(at)}});
}

void Station::Impl::finishClips(int64_t now,bool drain) {
    while(auto clip=timeline.takeFollowup(now,drain))
        event("FAULT_FOLLOWUP","",false,std::move(*clip));
}

void Station::Impl::event(const std::string& code,const std::string& reason,bool attach,Json extra) {
    Json e={{"device","station"},{"code",code},{"reason",reason},{"cycle",cycle.number()},
            {"utc_ms",utcMs()},{"mono_ms",monoMs()},{"session_id",v.preview?v.preview->session:""}};
    e.update(extra);
    e["run_id"]=runId;
    e["version"]=cfg.at("version");
    e["algorithm"]=cfg.at("mode");
    e["backend_name"]=v.backend.value("name","");
    if(!release.empty()) e["release"]=release;
    if(v.preview) e["frame_id"]=v.preview->seq;
    if(v.busy) e["pending_id"]=v.id;
    if(attach && !v.lastId.empty()) e["inspection_id"]=v.lastId;
    if(code=="CYCLE_OPEN") {
        // 与 reserve 共用写队列，确保即使单帧锁定也先写入周期。
        writer.submit([this,e=std::move(e)]{
            try {store->record(e);} catch(const std::exception& ex) {faultFromWorker(ex.what());}
        });
        return;
    }
    if(events.size()<256) events.push_back(std::move(e));
    else if(events.size()==256) {
        events.push_back({{"device","station"},{"code","EVENT_OVERFLOW"},{"utc_ms",utcMs()},
                          {"run_id",runId},{"session_id",v.preview?v.preview->session:""}});
        if(fault.empty()) fail("工位事件队列已满");
    }
}
void Station::Impl::cancelCycle(const std::string& why) {
    if(std::exchange(openCycle,false)) event("CYCLE_CANCELLED",why);
}

void Station::Impl::flushEvents(bool drain) {
    auto messages=devices->takeEvents();
    {
        Guard l(mu);
        for(auto& message:messages) {
            message["version"]=cfg.at("version");
            message["backend_name"]=v.backend.value("name","");
        }
        while(!events.empty()) {messages.push_back(std::move(events.front()));events.pop_front();}
    }
    if(messages.empty() && !drain) return;
    if(std::any_of(messages.begin(),messages.end(),[](const auto& e){return e.at("code")=="EVENT_OVERFLOW";}))
        faultFromWorker("事件队列已满，请核对异常时间线");
    auto batch=std::make_shared<std::vector<Json>>(std::move(messages));
    std::future<void> submitted;
    try {
        submitted=writer.submit([this,batch] {
            std::string error;
            for(auto& e:*batch) {
                e["run_id"]=runId;
                if(e.contains("mono_us")) e["run_us"]=e.at("mono_us").get<int64_t>()-originUs;
                if(e.contains("id") && e.at("id").is_string() && !e.at("id").get<std::string>().empty())
                    e["inspection_id"]=e.at("id");
                try {store->record(std::move(e));}
                catch(const std::exception& ex) {if(error.empty()) error=ex.what();}
            }
            if(!error.empty()) {faultFromWorker(error);throw std::runtime_error(error);}
        });
    } catch(...) {
        Guard l(mu);
        for(auto i=batch->rbegin();i!=batch->rend();++i) {
            if(events.size()<1024) events.push_front(std::move(*i));
            else std::cerr<<"IV_PENDING_EVENT "<<i->dump()<<'\n';
        }
        throw;
    }
    if(drain) {
        while(submitted.wait_for(std::chrono::milliseconds(100))!=std::future_status::ready)
            probe(monoMs());
        submitted.get();
    }
}
} // namespace iv
