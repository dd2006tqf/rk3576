#include "inspection/station_impl.hpp"
#include "camera/capture/inventory.hpp"
#include "common/files.hpp"
#include "devices/board_inventory.hpp"

namespace iv {
Json Station::Impl::runtimeStatus() {
    auto queued=[](Worker& worker) {
        auto s=worker.snapshot();
        return Json{{"queue_depth",s.waiting},{"high_watermark",s.peak},{"running",s.running},
                    {"completed",s.completed},{"rejected",s.rejected}};
    };
    Json status={{"launch",launch},{"health",health.json()},{"journal",store->logStatus()},
                 {"writer",queued(writer)},{"reader",queued(reader)},{"inference",queued(inference)}};
    Guard l(mu);
    status["io_progress"]=devices->progress();
    status["capture"]=feed.status(replaying);
    status["review_requests"]=reviews.status();
    status["export_requests"]=exports.status();
    status.update({{"skipped",v.skipped},{"busy_rejected",v.rejected},{"pending_id",v.busy?v.id:unresolved},
                   {"recovery_ms",recoveryMs},{"restart_pending",restartPending},{"late_commits",lateCommits},
                   {"committed",committedCount},{"commit_id",v.lastId},{"invalidated_at",invalidatedAt?Json(invalidatedAt):Json(nullptr)},
                   {"events_waiting",events.size()},{"exporting",exporting.load()}});
    return status;
}

void Station::systemInfo(Reply reply) {
    impl_->request(false,std::move(reply),[p=impl_.get()](Store& db){
        Json cfg;
        {Impl::Guard l(p->mu);cfg=p->cfg;}
        return Json{{"board",boardInventory(cfg)},{"process",p->runtimeStatus()},{"timeline",db.processHistory(p->runId)},
                    {"resources",resources(runtime(cfg))}};
    });
}
void Station::diagnostics(fs::path path,Reply reply) {
    impl_->exportOne(impl_->track(impl_->exports,"diagnostics",std::move(reply)),[p=impl_.get(),path](Store& db){
        if(path.filename().empty() || fs::exists(path)) throw std::invalid_argument("请选择新的诊断文件名");
        Json data;
        std::shared_ptr<Devices> source;
        {
            Impl::Guard l(p->mu);
            source=p->devices;
            auto& v=p->v;
            data={{"utc_ms",utcMs()},{"recipe",p->cfg},{"release",p->release},{"backend",v.backend},{"devices",v.devices},{"state",int(v.state)},
                  {"fault",v.error},{"hint",v.hint},{"pending_id",v.busy?v.id:p->unresolved},{"last_id",v.lastId},
                  {"camera_ok",v.cameraOk},{"fps",v.fps},{"skipped",v.skipped},{"busy_rejected",v.rejected},
                  {"frame",v.preview?v.preview->metadata:Json(nullptr)},{"quality",v.quality},
                  {"recovery_ms",p->recoveryMs}};
            const auto now=monoMs();
            data["station_samples"]=p->timeline.recent(now);
        }
        data["device_traffic"]=source->traffic();
        data["process"]=p->runtimeStatus();
        data["timeline"]=db.processHistory(p->runId);
        data["health"]=data.at("process").at("health");
        data["board"]=boardInventory(data.at("recipe"));
        data["resources"]=resources(runtime(data.at("recipe")));
        data["events"]=db.events();
        data["inventory"]=p->replaying?Json(nullptr):inventory();
        writeAtomic(path,data.dump(2)+"\n");
        return Json{{"path",path.string()},{"exported_ms",utcMs()}};
    });
}
} // namespace iv
