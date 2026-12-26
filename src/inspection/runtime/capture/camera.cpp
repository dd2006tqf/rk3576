#include "inspection/station_impl.hpp"

namespace iv {
void CameraFeed::publish(FramePtr frame,int64_t sourceMs,int timeout) {
    if(latest) ++view.skipped;
    // 实机按采集时间、回放按原始偏移计时。断流判断始终用工位单调时钟。
    timing.add(frame->session,sourceMs,timeout);
    lastCapture=frame->mono;
    latest=view.preview=std::move(frame);
    view.cameraOk=true;
    error.clear();
}

void CameraFeed::stageRecovery(const Frame& frame) {
    // 故障恢复时只更新预览，等确认后再发布这帧并计时。
    lastCapture=frame.mono;
    view.preview=std::make_shared<const Frame>(frame);
    view.cameraOk=true;
}

void CameraFeed::reset() {
    latest.reset();
    view.preview.reset();
    view.cameraOk=false;
    view.fps=0;
    lastCapture=0;
    ended=false;
}

void Station::Impl::stopCamera() {
    closeCamera=true;
    wake.notify_all();
    if(camera.joinable()) camera.join();
    Guard lock(mu);
    feed.reset();
    exposure=FaceExposure{};
    playbackDraining=playbackStaged=v.playbackEnded=false;
}
void Station::Impl::startCamera(const Json& recipe) {
    auto source=replaying?openRecorded(recipe.at("replay_input").get<std::string>()):openSource(recipe);
    source->onCapture([this](const Json& data){capture.capture(data);});
    const int timeout=recipe.at("gate").at("camera_timeout_ms");
    const bool faceMeter=bench(recipe) && recipe.contains("bench_specs") && !replaying;
    closeCamera=false;
    camera=std::thread([this,cam=std::move(source),timeout,faceMeter]() mutable {
        try {
            if(replaying) {playRecording(std::move(cam));return;}
            int64_t from=0;
            unsigned frames=0;
            bool fallbackLogged=false;
            FaceSetting applied;
            int settle=0;
            bool failed=false;
            while(!closeCamera && !stopping) {
                if(faceMeter && !failed) {
                    FaceSetting target;
                    {
                        Guard lock(mu);
                        target=fault.empty()?exposure.target():FaceSetting{};
                    }
                    // Only the capture thread writes controls, never under the
                    // station mutex. Six frames cover four buffers and async decode.
                    if(target!=applied) {
                        failed=!cam->setFaceExposure(target);
                        applied=failed?FaceSetting{}:target;
                        // Allow the camera's own AE to converge after a backlight change.
                        settle=applied.backlightOff?12:6;
                    }
                }
                auto f=cam->next(from?timeout:10000);
                if(!f) throw std::runtime_error("相机已结束");
                if(closeCamera||stopping) break;
                if(faceMeter) {
                    f->metadata["face_exposure"]={{"revision",2},{"ticks",applied.ticks},
                        {"brightness",applied.brightness},{"backlight_off",applied.backlightOff},
                        {"settling",settle>0},{"unavailable",failed}};
                    if(settle) --settle;
                }
                auto frame=std::make_shared<const Frame>(std::move(*f));
                {
                    Guard lock(mu);
                    if(frame->mono<=feed.lastFrameMs()) continue;
                    if(!from) from=frame->mono;
                    if(frame->mono-from>=1000) {
                        v.fps=frames*1000.0/(frame->mono-from);
                        from=frame->mono;
                        frames=0;
                    }
                    ++frames;
                    feed.publish(frame,frame->mono,timeout);
                    if(!fallbackLogged && frame->metadata.contains("capture")) {
                        const auto& sample=frame->metadata.at("capture");
                        if(sample.contains("fallback_reason") && sample.at("fallback_reason").is_string()) {
                            fallbackLogged=true;
                            event("CAMERA_CPU_FALLBACK",sample.at("fallback_reason").get<std::string>(),false,
                                  {{"path",sample.at("path")},{"transfer",frame->metadata.at("transfer")}});
                        }
                    }
                }
                wake.notify_one();
            }
        } catch(const std::exception& e) {
            Guard lock(mu);
            feed.error=e.what();
            feed.ended=true;
            v.cameraOk=false;
            if(!closeCamera&&!stopping) fail(feed.error);
            wake.notify_one();
        }
    });
}

// 在持久化新配方之前等待新相机实际出帧。等待期仍处理监督探测。
void Station::Impl::waitForCamera() {
    auto deadline=monoMs()+11000;
    while(!stopping) {
        probe(monoMs());
        std::unique_lock<std::mutex> l(mu);
        if(feed.ended) throw std::runtime_error(feed.error);
        if(v.cameraOk && v.preview) return;
        if(monoMs()>=deadline) throw std::runtime_error("候选配方相机未出帧");
        wake.wait_for(l,std::chrono::milliseconds(100));
    }
    throw std::runtime_error("正在退出，取消配方切换");
}

void Station::Impl::reconnect(int64_t now,bool force) {
    {
        Guard l(mu);
        if(replaying) {
            if(v.playbackEnded || feed.ended) {
                if(!force) return;
                v.paused=false;
                v.setMessage("正在重新加载回放");
            } else if(camera.joinable()) return;
        } else if((!feed.ended && camera.joinable()) || (!force && now<nextReconnect)) return;
    }
    stopCamera();
    try {
        if(replaying) {
            Guard l(mu);
            resetCycle();
            v.preview.reset();
            v.clearImages();
        }
        startCamera(cfg);
        Guard l(mu);
        if(replaying) event("REPLAY_OPEN","回放已打开",false,{{"pass",playbackPass},{"passes",playbackCount}});
        else {event("CAMERA_OPEN","等待相机预热");refresh=true;}
    } catch(const std::exception& e) {
        Guard l(mu);
        feed.error=e.what();
        if(replaying) feed.ended=true;
        fail(feed.error);
        event("CAMERA_OPEN_FAILED",feed.error);
    }
    nextReconnect=monoMs()+1000*reconnectSeconds;
    reconnectSeconds=std::min(10,2*reconnectSeconds);
}
} // namespace iv
