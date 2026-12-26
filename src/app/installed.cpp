#include "common/files.hpp"
#include "app/installed.hpp"
#include <unistd.h>
#include <QCoreApplication>
#include <QVariant>

namespace iv {
using namespace deployment;
Installed::Installed(fs::path config):selected(std::move(config)) {
    auto exe=fs::canonical("/proc/self/exe");
    auto version=exe.parent_path().parent_path();
    if(version.parent_path().filename()!="releases") return;
    if(fs::current_path()!=version || exe!=version/"bin/iv_station")
        throw std::runtime_error("请从已切换的 current 目录启动该工位");
    site.home=version.parent_path().parent_path();
    lease=std::make_unique<Lock>(site.home/"station-use.lock");
    active=site.active();
    if(active.is_null() || active.at("id")!=version.filename().string())
        throw std::runtime_error("该版本没有激活，禁止直接接管工位");
    actor=std::to_string(::getuid());
    start=lifecycle("start");
    site.record(start);
    try {
        if(fs::canonical(selected)!=version/"config/station.json")
            throw std::runtime_error("已安装版本只接受清单内的工位配方入口");
        const auto manifest=site.candidate(active.at("id").get<std::string>());
        selected=site.settings(active);
        if(!fs::is_regular_file(fs::symlink_status(selected)) || fs::hard_link_count(selected)!=1)
            throw std::runtime_error("本次激活的参数副本缺失或不是独立文件");
        auto cfg=readJson(selected);
        checkConfig(cfg);
        if(cfg.at("station_id")!=manifest.at("station_id") || runtime(cfg)!="data/runtime" ||
           cfg.contains("texture_study"))
            throw std::runtime_error("现场参数不能更换本站身份、数据目录或启用离线对照包");
        directory(site.home/"shared/exports");
        QCoreApplication::instance()->setProperty("ivInstallation",QString::fromStdString(site.home.string()));
        start["recipe_sha256"]=fileHash(selected);
        start["config"]=selected.string();
    } catch(const std::exception& e) {finish(site,start,e.what());throw;}
}
Json Installed::identity() const {
    if(!lease) return Json::object();
    return {{"id",active.at("id")},{"activation",active.at("activation")},
            {"manifest_sha256",active.at("manifest_sha256")},{"startup",start.at("id")}};
}
Json Installed::lifecycle(const std::string& action) const {
    auto e=entry(action,actor,"");
    e["from"]=active.at("id");
    e["to"]=active.at("id");
    e["manifest_sha256"]=active.at("manifest_sha256");
    e["activation"]=active.at("activation");
    e["pid"]=::getpid();
    return e;
}
void Installed::started() {
    if(lease) finish(site,start);
}
void Installed::stopped(int status) {
    if(!lease) return;
    auto event=lifecycle("stop");
    event["startup"]=start.at("id");
    event["exit_status"]=status;
    finish(site,event,status?"工位进程异常退出":"");
}
void Installed::failed(const std::string& error) {
    if(!lease) return;
    if(start.at("state")=="pending") finish(site,start,error);
    else {
        auto e=lifecycle("stop");
        e["startup"]=start.at("id");
        finish(site,e,error);
    }
}
}
