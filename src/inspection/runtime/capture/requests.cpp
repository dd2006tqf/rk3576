#include "inspection/station_impl.hpp"
#include "camera/exposure/lighting.hpp"
#include "camera/samples/samples.hpp"

namespace iv {
namespace {
using Guard=std::lock_guard<std::mutex>;
using FramePtr=std::shared_ptr<const Frame>;
}

void Station::trial(std::string pilot) {
    auto& p=*impl_;
    Guard lock(p.mu);
    if(p.deskTask || p.change || p.switching || p.stopping) {p.v.setMessage("请等待配方处理完成");return;}
    p.capture.trial(p.cfg,std::move(pilot));
}
void Station::burst(bool emptyTable,std::string part) {
    auto& p=*impl_;
    Guard lock(p.mu);
    if(p.deskTask || p.change || p.switching || p.stopping || p.v.sampling || !p.fault.empty()) {
        p.v.setMessage("请在采集模式下等待相机就绪");
        return;
    }
    p.capture.burst(p.cfg,emptyTable,std::move(part));
    if(p.v.sampling) p.feed.discardFrame();
}
void Station::previewed(const Frame& frame) {impl_->capture.previewed(frame);}
Json Station::frameDevices(const FramePtr& frame) const {
    if(!frame) return Json::object();
    Guard lock(impl_->mu);
    auto snapshot=impl_->devices->snapshot(frame->mono).json();
    snapshot["camera_session"]=frame->session;
    snapshot["frame_id"]=frame->seq;
    return snapshot;
}
void Station::saveCapture(FramePtr frame,Reply reply,std::function<Json(const Frame&,const Json&)> write) {
    auto& p=*impl_;
    try {
        Guard lock(p.mu);
        if(!captureOnly(p.cfg) || p.v.busy || p.v.sampling || p.switching || p.change ||
           p.stopping || !p.fault.empty() || !p.v.cameraOk || !p.v.preview || !frame ||
           frame->session!=p.v.preview->session || frame->seq>p.v.preview->seq)
            throw std::runtime_error("采集状态已变化，请在相机就绪后重新锁帧");
        p.writer.submit([&p,frame=std::move(frame),recipe=p.cfg,write=std::move(write),reply]{
            Json output;
            std::string error;
            p.health.pulse(Health::Writer,true);
            try {output=write(*frame,recipe);}
            catch(const std::exception& e) {error=e.what();}
            p.health.pulse(Health::Writer);
            {Guard guard(p.mu);p.v.sampling=false;}
            reply(std::move(output),std::move(error));
        },4);
        p.v.sampling=true;
    } catch(const std::exception& e) {reply({},e.what());}
}

void Station::sample(std::shared_ptr<const Frame> frame,Json annotation,Reply reply) {
    saveCapture(std::move(frame),std::move(reply),[a=std::move(annotation)](const Frame& image,const Json& cfg){
        const auto& split=a.at("split");
        if((split!="pilot" && split!="fit" && split!="val") || a.contains("mask"))
            throw std::invalid_argument("板端仅采集开发样本，请在原图上标注");
        auto path=saveSample(image,cfg,"data/station",a);
        return Json{{"path",path.string()}};
    });
}

void Station::lighting(std::shared_ptr<const Frame> frame,Json metadata,Reply reply) {
    saveCapture(std::move(frame),std::move(reply),[m=std::move(metadata)](const Frame& image,const Json& cfg) mutable {
        // 圈选可能需要数分钟。仅使用锁定此帧时同步保留的设备快照。
        auto devices=std::move(m.at("devices"));
        m.erase("devices");
        if(devices.at("camera_session")!=image.session || devices.at("frame_id")!=image.seq ||
           devices.at("mono_ms")!=image.mono)
            throw std::invalid_argument("照度快照与所选图像不匹配，请重新锁帧");
        return saveLighting(image,cfg,m,devices);
    });
}
} // namespace iv
