#include "common/files.hpp"
#include "inspection/station_impl.hpp"

namespace iv {
namespace {
bool containsPath(const fs::path& dir,const fs::path& target) {
    auto rel=target.lexically_relative(dir);
    return !rel.empty() && *rel.begin()!="..";
}
}

Json Playback::settings(const fs::path& config) const {
    if(!count || (count!=1 && input.empty())) throw std::invalid_argument("循环次数只适用于回放，至少为一轮");
    auto cfg=readJson(config);
    if(cfg.contains("replay_input"))
        throw std::invalid_argument("回放必须用命令行指定，不能写入现场配方");
    if(input.empty() && root.empty()) {
        if(fs::exists(runtime(cfg)/".iv-replay.json"))
            throw std::invalid_argument("回放数据目录不能作为现场运行目录");
        return cfg;
    }
    if(input.empty() || root.empty()) throw std::invalid_argument("回放需要同时指定输入和独立目录");
    if(captureOnly(cfg)) throw std::invalid_argument("板端回放需要已有 rules、bank 或 fusion 检测配方");
    auto file=fs::canonical(input);
    if(!fs::is_directory(file) && !fs::is_regular_file(file))
        throw std::invalid_argument("回放仅接受本地原图序列或录像文件");
    auto dest=fs::weakly_canonical(fs::absolute(root));
    auto live=fs::weakly_canonical(fs::absolute(runtime(cfg)));
    if(containsPath(dest,live) || containsPath(live,dest) ||
       containsPath(dest,file) || containsPath(file,dest) || containsPath(dest,fs::canonical(config)))
        throw std::invalid_argument("回放目录、现场运行目录与输入须相互独立");
    cfg["replay_input"]=file.string();
    cfg["profile"]="vision";
    cfg["tcp"]={{"enabled",false}};
    cfg["light"]={{"protocol_file",nullptr}};
    cfg["io"]={{"green_verified",false}};
    cfg["storage"]["root"]=dest.string();
    checkConfig(cfg);
    // 独立目录只允许同一输入和配方在进程重启后继续对账。
    const auto marker=dest/".iv-replay.json";
    Json identity={{"kind","iv_station_replay"},{"input",file.string()},
                   {"recipe_sha256",sha256(cfg.dump())}};
    if(count!=1) identity["passes"]=count;
    if(fs::is_directory(file) && fs::is_regular_file(file/"sequence.json"))
        identity["sequence_sha256"]=fileHash(file/"sequence.json");
    if(fs::create_directories(dest)) writeAtomic(marker,identity.dump(2)+"\n");
    else if(!fs::is_regular_file(fs::symlink_status(marker)) || readJson(marker)!=identity)
        throw std::invalid_argument("请选择新回放目录，已有目录必须属于同一回放实例");
    for(auto key:{"images","station.db","station.db-wal","station.db-shm","station.lock","logs","exports"}) {
        auto path=dest/key;
        if(fs::is_symlink(path) || (fs::is_regular_file(path) && fs::hard_link_count(path)!=1))
            throw std::invalid_argument("回放库不能与其他目录共享文件 "+path.string());
    }
    return cfg;
}

// 回放源只提供原始时标。在等待期间释放锁，退出和暂停无须等完整个帧间隔。
void Station::Impl::playRecording(std::unique_ptr<Source> source) {
    const auto& cameraCfg=cfg.at("camera");
    const int timeout=cfg.at("gate").at("camera_timeout_ms");
    const cv::Size size(cameraCfg.at("width").get<int>(),cameraCfg.at("height").get<int>());
    int64_t origin=0,from=0;
    unsigned frames=0;
    while(!closeCamera && !stopping) {
        auto frame=source->next(0);
        if(!frame) {
            if(!origin) throw std::runtime_error("没有可用回放帧");
            Guard lock(mu);
            playbackDraining=true;
            wake.notify_all();
            return;
        }
        if(frame->bgr.size()!=size || frame->bgr.type()!=CV_8UC3)
            throw std::runtime_error("回放图像尺寸或格式不符合检测配方");
        const auto offset=frame->metadata.at("offset_ms").get<int64_t>();
        std::unique_lock<std::mutex> lock(mu);
        if(!origin) origin=monoMs()+1;
        while(!closeCamera && !stopping) {
            auto now=monoMs();
            auto left=origin+offset-now;
            // 暂停冻结时钟。发生断流时，继续等待下一帧真实到达后才允许确认。
            if(v.paused || refresh || (!fault.empty() && left<=0)) {
                if(!playbackStaged && !fault.empty() && left<=0) {
                    frame->mono=now;
                    frame->utc=utcMs();
                    feed.stageRecovery(*frame);
                    playbackStaged=true;
                    event("REPLAY_RECOVERY_FRAME","已收到回放帧，等待确认");
                }
                wake.wait_for(lock,std::chrono::milliseconds(50));
                origin+=monoMs()-now;
                from=0;
                frames=0;
                continue;
            }
            if(left<=0) break;
            wake.wait_for(lock,std::chrono::milliseconds(std::min<int64_t>(left,100)));
        }
        if(closeCamera || stopping) return;
        if(playbackStaged) {
            origin=monoMs()-offset;
            playbackStaged=false;
        }
        frame->mono=origin+offset;
        frame->utc=utcMs();
        if(!from) from=frame->mono;
        if(frame->mono-from>=1000) {
            v.fps=frames*1000.0/(frame->mono-from);
            from=frame->mono;
            frames=0;
        }
        ++frames;
        feed.publish(std::make_shared<const Frame>(std::move(*frame)),offset,timeout);
        wake.notify_all();
    }
}

void Station::Impl::endPlayback() {
    Guard lock(mu);
    if(!playbackDraining || v.busy || v.paused || feed.hasFrame() || !fault.empty()) return;
    playbackDraining=false;
    revoke("回放结束");
    v.playbackEnded=true;
    v.cameraOk=false;
    event("REPLAY_PASS","本轮回放结束",false,{{"pass",playbackPass},{"passes",playbackCount}});
    if(playbackPass<playbackCount) {
        ++playbackPass;
        retry=true;
        return;
    }
    playbackPass=1;
    v.paused=true;
    v.fps=0;
    v.state=State::Paused;
    v.hint="回放结束，已保留最后一帧和历史记录";
    event("REPLAY_END",v.hint);
}
} // namespace iv
