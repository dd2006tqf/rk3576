#include "common/files.hpp"
#include "release/distribution.hpp"
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <set>
#include <map>
#include <unistd.h>

namespace iv::deployment {
namespace {
constexpr auto chars="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
const std::map<std::string,std::string> links={
    {"data/runtime","../../../shared/runtime"},
    {"data/station","../../../shared/station"},
    {"runs","../../shared/runs"}
};

void ensureFile(const fs::path& file,bool executable=false) {
    auto status=fs::symlink_status(file);
    constexpr auto exec=fs::perms::owner_exec|fs::perms::group_exec|fs::perms::others_exec;
    constexpr auto special=fs::perms::set_uid|fs::perms::set_gid|fs::perms::sticky_bit;
    if(!fs::is_regular_file(status) || fs::hard_link_count(file)!=1 ||
       (status.permissions()&special)!=fs::perms::none ||
       ((status.permissions()&exec)!=fs::perms::none)!=executable ||
       (executable && ::access(file.c_str(),X_OK)!=0))
        throw std::runtime_error("发布文件类型、链接或权限异常 "+file.string());
}
}
std::string identifier(const std::string& id) {
    if(id.empty() || id.size()>64 || id.find_first_of(chars)!=0 ||
       id.find_first_not_of(std::string(chars)+"._-")!=std::string::npos)
        throw std::invalid_argument("无效的版本号或操作编号");
    return id;
}
std::string digest(const std::string& value) {
    if(value.size()!=64 || value.find_first_not_of("0123456789abcdef")!=std::string::npos)
        throw std::invalid_argument("需要 64 位小写十六进制 SHA-256");
    return value;
}

void directory(const fs::path& path) {
    if(fs::create_directory(path)) syncDir(path.parent_path());
    if(!fs::is_directory(fs::symlink_status(path))) throw std::runtime_error("不是独立目录 "+path.string());
}
void syncFile(const fs::path& path) {
    int fd=::open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if(fd<0) throw std::system_error(errno,std::generic_category(),path.string());
    int result=::fsync(fd),error=errno;
    ::close(fd);
    if(result<0) throw std::system_error(error,std::generic_category(),path.string());
}
void publish(const fs::path& stage,const fs::path& dest) {
    if(::renameat2(AT_FDCWD,stage.c_str(),AT_FDCWD,dest.c_str(),RENAME_NOREPLACE)<0)
        throw std::system_error(errno,std::generic_category(),"发布 "+dest.string());
    syncDir(dest.parent_path());
}
void expectLink(const fs::path& path,const fs::path& target) {
    if(!fs::is_symlink(path) || fs::read_symlink(path)!=target)
        throw std::runtime_error("链接指向与版本档案不符 "+path.string());
}
void linkTo(const fs::path& path,const fs::path& target) {
    if(fs::exists(fs::symlink_status(path)) && !fs::is_symlink(path))
        throw std::runtime_error("拒绝覆盖普通文件或目录 "+path.string());
    auto temp=path.parent_path()/(".link-"+uid());
    fs::create_symlink(target,temp);
    try {fs::rename(temp,path);syncDir(path.parent_path());}
    catch(...) {::unlink(temp.c_str());throw;}
}
void save(const fs::path& path,const Json& data) {writeAtomic(path,data.dump(2)+"\n");}

Lock::Lock(const fs::path& path):file(QString::fromStdString(path.string())) {
    file.setStaleLockTime(0);
    if(!file.tryLock()) throw std::runtime_error("工位或版本管理操作未退出，无法取得锁 "+path.string());
}
void attachData(const fs::path& root) {
    directory(root/"data");
    for(const auto& [path,target]:links) fs::create_symlink(target,root/path);
    syncDir(root/"data");
    syncDir(root);
}

Json inspectPackage(const fs::path& root,const std::string& pin,bool installed) {
    if(!fs::is_directory(fs::symlink_status(root))) throw std::runtime_error("版本路径必须为独立目录");
    ensureFile(root/"package.json");
    if(fileHash(root/"package.json")!=digest(pin)) throw std::runtime_error("发布清单与指定摘要不符");
    auto manifest=readJson(root/"package.json");
    const auto& release=manifest.at("release");
    identifier(release.at("id").get<std::string>());
    const auto& files=manifest.at("sha256");
    if(!files.is_object() || files.contains("package.json")) throw std::runtime_error("发布清单格式无效");
    for(auto key:{"bin/iv_station","config/station.json","db/01-create.sql","db/02-devices.sql",
                  "db/03-timing.sql","dependencies.json","build.json","RELEASE_NOTES.md","self-check/reference.png"})
        if(!files.contains(key)) throw std::runtime_error(std::string("缺少必要发布资源 ")+key);
    if(release.at("self_check").at("image")!="self-check/reference.png" ||
       release.at("self_check").at("sha256")!=files.at("self-check/reference.png"))
        throw std::runtime_error("离线自检图与清单不符");
    std::set<fs::path> folders;
    if(installed) folders.insert("data");
    for(const auto& [name,hash]:files.items()) {
        fs::path path(name);
        if(name.empty() || name.find('\0')!=std::string::npos || path.is_absolute() ||
           path.lexically_normal().string()!=name || *path.begin()==".." || *path.begin()=="." ||
           *path.begin()=="data" || *path.begin()=="runs")
            throw std::runtime_error("发布清单含无效路径 "+name);
        digest(hash.get<std::string>());
        for(auto parent=path.parent_path();!parent.empty();parent=parent.parent_path()) folders.insert(parent);
    }
    size_t count=0;
    for(const auto& item:fs::recursive_directory_iterator(root)) {
        auto name=item.path().lexically_relative(root).string();
        if(installed && links.count(name)) {expectLink(item.path(),links.at(name));continue;}
        if(fs::is_directory(item.symlink_status()) && folders.count(name)) continue;
        if(name=="package.json") continue;
        if(!files.contains(name)) throw std::runtime_error("发现清单外文件 "+name);
        ensureFile(item.path(),name=="bin/iv_station");
        if(fileHash(item.path())!=files.at(name)) throw std::runtime_error("文件摘要不匹配 "+name);
        ++count;
    }
    if(count!=files.size()) throw std::runtime_error("版本缺少已登记文件");
    if(installed) for(const auto& [path,target]:links) expectLink(root/path,target);
    auto cfg=readJson(root/"config/station.json");
    checkConfig(cfg);
    if(cfg.at("storage").at("root")!="data/runtime" || captureOnly(cfg) || cfg.contains("texture_study") ||
       cfg.at("station_id")!=manifest.at("station_id") || cfg.at("mode")!=manifest.at("mode") ||
       cfg.at("version")!=manifest.at("version") || cfg.at("io").at("green_verified")!=false ||
       !cfg.at("io").at("physical_verified_ms").is_null())
        throw std::runtime_error("工位配方、数据位置或出厂现场许可不符");
    return manifest;
}

void Layout::prepare() const {
    fs::create_directories(home);
    for(auto sub:{"releases","pins","history","backups","shared","shared/stores","shared/settings",
                  "shared/station","shared/runs","shared/exports"}) directory(home/sub);
}
fs::path Layout::version(const std::string& id) const {return home/"releases"/identifier(id);}
fs::path Layout::settings(const Json& state) const {
    return home/"shared/settings"/(identifier(state.at("activation").get<std::string>())+".json");
}
fs::path Layout::store(const Json& state) const {
    return home/"shared/stores"/identifier(state.at("store").get<std::string>());
}
Json Layout::active() const {
    if(fs::exists(fs::symlink_status(home/"pending.json")))
        throw std::runtime_error("有尚未完成的切换，请先执行 resume 或 abort");
    if(!fs::exists(home/"active.json")) {
        if(fs::exists(fs::symlink_status(home/"current")) || fs::exists(fs::symlink_status(home/"shared/runtime")))
            throw std::runtime_error("缺少当前版本档案，拒绝替换已有链接");
        return nullptr;
    }
    auto state=readJson(home/"active.json");
    const auto id=identifier(state.at("id").get<std::string>());
    expectLink(home/"current",fs::path("releases")/id);
    expectLink(home/"shared/runtime",fs::path("stores")/store(state).filename());
    if(!fs::is_directory(fs::symlink_status(store(state))) || pin(id)!=state.at("manifest_sha256"))
        throw std::runtime_error("当前版本或持久数据目录与档案不一致");
    return state;
}
std::string Layout::pin(const std::string& id) const {
    return digest(readJson(home/"pins"/(identifier(id)+".json")).at("manifest_sha256").get<std::string>());
}
Json Layout::candidate(const std::string& id) const {
    auto manifest=inspectPackage(version(id),pin(id),true);
    if(manifest.at("release").at("id")!=id) throw std::runtime_error("版本目录与发布编号不一致");
    return manifest;
}
void Layout::record(const Json& event) const {
    save(home/"history"/(identifier(event.at("id").get<std::string>())+".json"),event);
}
Json entry(std::string action,std::string actor,std::string reason) {
    return {{"id",uid()},{"action",action},{"operator",actor},{"reason",reason},{"state","pending"},
            {"started_ms",utcMs()},{"finished_ms",nullptr},{"from",""},{"to",""}};
}
void finish(const Layout& site,Json& event,std::string error) {
    event["finished_ms"]=utcMs();
    event["state"]=error.empty()?"success":"failed";
    event["error"]=error;
    site.record(event);
}
}
