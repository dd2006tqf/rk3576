#include "common/files.hpp"
#include "inspection/runtime/capture/capture_session.hpp"
#include "camera/samples/samples.hpp"
#include <utility>

namespace iv {
using Guard=std::lock_guard<std::mutex>;

void CaptureSession::trial(const Json& cfg,std::string part) {
    if(!v.preview || !v.cameraOk || v.busy || v.sampling) {
        v.setMessage("请等待相机就绪和本件收尾");return;
    }
    try {
        writer.submit([this,frame=v.preview,cfg,part=std::move(part)]{
            std::string status;
            try {
                if(!part.empty()) registerPilot(part,"focus");
                auto path=saveSample(*frame,cfg,runtime(cfg)/"trials");
                status="试拍已保存 "+path.string();
            } catch(const std::exception& e) {status=std::string("试拍失败 ")+e.what();}
            Guard lock(mu);
            v.setMessage(std::move(status));
        },4);
        v.setMessage("正在保存试拍");
    } catch(const std::exception& e){v.setMessage(e.what());}
}

void CaptureSession::burst(const Json& cfg,bool emptyTable,std::string part) {
    if(!captureOnly(cfg) || !v.cameraOk || !v.preview || v.sampling) {
        v.setMessage("请在采集模式下等待相机就绪");
        return;
    }
    if(!emptyTable && (part.empty() || part.size()>80 ||
       part.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=std::string::npos)) {
        v.setMessage("请输入良品实物号，仅用字母、数字、下划线和短横线");
        return;
    }
    auto dir=runtime(cfg)/"trials"/v.preview->session;
    seriesPath=emptyTable?dir/"empty":dir/"parts"/part;
    v.sampling=true;
    v.setMessage("开始静态连拍，请保持画面稳定");
}

// 采集模式保留五张不同的新帧。整组写好后才放入配方工具的输入目录。
void CaptureSession::collect(const FramePtr& frame,const Json& cfg,bool interrupted) {
    if(!v.sampling || seriesPath.empty()) return;
    if(!v.cameraOk || interrupted ||
       (frame && !series.empty() && series.front()->session!=frame->session)) {
        series.clear();
        seriesPath.clear();
        v.sampling=false;
        v.setMessage("连拍中断，本组未保存");
        return;
    }
    if(!frame || (!series.empty() && series.back()->seq>=frame->seq)) return;
    series.push_back(frame);
    v.setMessage("静态连拍 "+std::to_string(series.size())+" / 5，请保持工件不动");
    if(series.size()<5) return;
    try {
        writer.submit([this,frames=std::move(series),dest=seriesPath,recipe=cfg]{
            auto temp=runtime(recipe)/"trials"/(".capturing-"+uid());
            std::string message;
            try {
                if(fs::exists(dest)) throw std::runtime_error("该组已存在，请更换实物号或采集会话");
                if(dest.parent_path().filename()=="parts") registerPilot(dest.filename().string(),"gate_burst");
                health.pulse(Health::Writer,true);
                for(auto& f:frames) saveSample(*f,recipe,temp);
                fs::create_directories(dest.parent_path());
                fs::rename(temp,dest);
                syncDir(dest.parent_path());
                message="已保存 5 张静态原图  "+dest.string();
            } catch(const std::exception& e) {
                message=std::string("连拍保存失败  ")+e.what();
                std::error_code ec;
                fs::remove_all(temp,ec);
            }
            health.pulse(Health::Writer);
            Guard l(mu);
            v.setMessage(std::move(message));
            v.sampling=false;
        },4);
    } catch(const std::exception& e) {v.setMessage(e.what());v.sampling=false;}
    series.clear();
    seriesPath.clear();
}

}
