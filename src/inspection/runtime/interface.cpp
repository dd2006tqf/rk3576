#include "inspection/station_impl.hpp"
#include "common/signals.hpp"

namespace iv {
namespace {
using Guard=std::lock_guard<std::mutex>;
}

Station::Station(fs::path config,Json release,Playback playback):
    impl_(std::make_unique<Impl>(std::move(config),std::move(release),playback)) {}
Station::~Station()=default;
void Station::uiPulse(){impl_->health.pulse(Health::Ui);}
View Station::view() const {Guard lock(impl_->mu);return impl_->v;}
void Station::resultPainted(const std::string& id,int64_t whenUs) {
    auto& p=*impl_;
    Guard lock(p.mu);
    if(!id.empty() && id==p.v.lastId && p.v.current!=Decision::None && !p.v.busy)
        p.event("UI_SHOWN",{},true,{{"run_us",whenUs-p.originUs}});
}
Json Station::config() const {Guard lock(impl_->mu);return impl_->cfg;}

void Station::pause(bool paused) {
    auto& p=*impl_;
    Guard lock(p.mu);
    if(p.v.playbackEnded) return;
    if(p.switching || p.change) {p.v.setMessage("请等待配方处理完成");return;}
    if(p.v.paused==paused) return;
    if(p.deskTask) {p.v.setMessage("正在更新背景，请保持暂停");return;}
    if(!paused && !p.desks.error.empty()) {p.v.setMessage(p.desks.error);return;}
    if(bench(p.cfg) && !paused) {
        if(p.v.ngNeedsAck) {
            p.v.setMessage("上件 NG 尚未确认，请按 X2 或点「确认 NG」");
            return;
        }
        auto d=p.devices->snapshot();
        if(!p.fault.empty() || !p.v.cameraOk || p.v.busy || !p.engine ||
           !d.linked || !d.roValid || !d.luxOk || d.details.at("ro_mask")!=signal::off) {
            p.v.setMessage("检查相机、CAN 与光照探头，排障后确认恢复");
            return;
        }
        if(d.inPlace || d.pressed) {
            p.v.setMessage("请先抽出 X1 纸片，松开 X2，再点开始接件");
            return;
        }
    }
    p.v.paused=paused;
    p.refresh=true;
    p.revoke("接件状态已改变");
    p.event(paused?"PAUSED":"RESUMED");
    if(p.fault.empty() && !p.v.busy) {
        p.v.state=paused?State::Paused:State::WaitClear;
        p.v.hint=paused?"接件已暂停":"请清空检测区";
        if(bench(p.cfg)) p.v.setMessage(paused?"接件已暂停":"接件已启动，请按上方提示操作");
        if(p.v.ngNeedsAck) p.v.hint="上件 NG，按 X2 或点「确认 NG」";
    }
    p.wake.notify_one();
}
void Station::trigger() {
    auto& p=*impl_;
    Guard lock(p.mu);
    if(p.v.busy || p.v.paused || p.refresh || p.switching || p.change || p.manual ||
       !p.v.cameraOk || p.v.state!=State::Stabilizing || !p.fault.empty() || captureOnly(p.cfg)) {
        ++p.v.rejected;
        p.v.setMessage("当前不可抓拍，请等待单件进入稳定阶段");
        return;
    }
    p.manual=true;
    p.v.setMessage("已请求检测，等待本件通过门禁");
    p.event("TRIGGER",p.v.message());
}

void Station::partId(std::string part) {
    auto& p=*impl_;
    Guard lock(p.mu);
    if(!p.v.busy) p.v.part=std::move(part);
}
void Station::acknowledge(){Guard l(impl_->mu);impl_->ackButton();}
void Station::retry() {
    Guard l(impl_->mu);
    if(impl_->replaying && !impl_->v.playbackEnded && !impl_->feed.ended) {
        impl_->v.setMessage("回放尚未结束");
        return;
    }
    impl_->retry=true;
    impl_->v.setMessage("正在重试连接，设备就绪后请确认恢复");
    impl_->wake.notify_one();
}
void Station::apply(Json candidate,bool save,Reply reply) {
    auto& p=*impl_;
    if(p.replaying) {reply({},"回放使用只读配方，不能更改工位参数");return;}
#ifdef IV_ENABLE_PIXEL_BENCH
    reply({},"像素试运行使用固定配方");
    return;
#endif
    {
        Guard l(p.mu);
        if(!p.stopping && !p.switching && !p.change && !p.v.busy && !p.v.sampling && (!save || p.v.paused)) {
            p.change=Impl::Change{std::move(candidate),save,std::move(reply)};
            p.wake.notify_one();
            return;
        }
    }
    reply({},"请暂停接件并等待当前任务完成后重试");
}
} // namespace iv
