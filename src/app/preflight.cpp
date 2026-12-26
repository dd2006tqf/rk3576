#include "common/files.hpp"
#include "app/preflight.hpp"
#include "common/config.hpp"
#include "devices/config.hpp"
#include "devices/light/light_protocol.hpp"
#include "inspection/runtime/recovery/backend.hpp"
#include "storage/store.hpp"
#include <opencv2/imgcodecs.hpp>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <cmath>
#include <fstream>
#include <iterator>

namespace iv {
namespace {
void require(bool valid,const std::string& error) {
    if(!valid) throw std::runtime_error(error);
}

fs::path member(const std::string& name) {
    fs::path relative(name),path;
    require(!name.empty() && name.find('\0')==std::string::npos && relative.is_relative(),
            "预检文件须使用包内相对路径");
    for(const auto& part:relative) {
        require(part!="." && part!=".." && !part.empty(),"无效发布包路径 "+name);
        path/=part;
        require(!fs::is_symlink(path),"发布文件不能经过符号链接 "+name);
    }
    require(fs::is_regular_file(path),"缺少发布文件 "+name);
    return path;
}

// 同时按路径分量和目录身份排除 data/runtime、配方运行目录及其映射别名。
bool containsPath(const fs::path& parent,fs::path path) {
    const bool exists=fs::exists(parent);
    for(;;) {
        if(path==parent || (exists && fs::exists(path) && fs::equivalent(parent,path))) return true;
        if(path==path.root_path()) return false;
        path=path.parent_path();
    }
}

struct CopyDirectory {
    int fd=-1;
    fs::path path;
    explicit CopyDirectory(const fs::path& input) {
        require(input.is_absolute() && input.native().find('\0')==std::string::npos,
                "预检需要数据库副本的绝对目录");
        fs::path current=input.root_path();
        for(const auto& part:input.relative_path()) {
            if(part.empty()) continue;
            require(part!="." && part!="..","预检目录不能含 . 或 ..");
            current/=part;
            require(fs::is_directory(fs::symlink_status(current)),"预检路径必须为无链接的普通目录");
        }
        require(current!=current.root_path(),"根目录不能用于预检");
        path=current;
        fd=::open(path.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(fd<0 || ::flock(fd,LOCK_EX|LOCK_NB)<0) {
            if(fd>=0) ::close(fd);
            throw std::runtime_error("无法独占预检副本目录");
        }
    }
    CopyDirectory(const CopyDirectory&)=delete;
    ~CopyDirectory(){ ::close(fd); }
    fs::path pinned() const {return fs::path("/proc/self/fd")/std::to_string(fd);}

    void isolate(const Json& cfg) const {
        auto dir=pinned();
        require(fs::canonical(dir)==path,"预检目录已移动");
        for(const auto& root:{fs::path("data/runtime"),runtime(cfg)}) {
            require(root.native().find('\0')==std::string::npos,"运行库路径无效");
            auto production=fs::weakly_canonical(fs::absolute(root));
            require(!containsPath(production,path) && !containsPath(path,production),
                    "预检副本必须与正式运行目录完全分离");
            auto file=production/"station.db";
            if(fs::exists(file) && fs::exists(dir/"station.db"))
                require(!fs::equivalent(file,dir/"station.db"),"拒绝在生产数据库上迁移");
        }
        bool marked=false;
        for(const auto& entry:fs::directory_iterator(dir)) {
            auto name=entry.path().filename();
            require((name==".iv-preflight" || name=="station.db") &&
                    fs::is_regular_file(entry.symlink_status()) && entry.hard_link_count()==1,
                    "预检目录仅允许无链接的 .iv-preflight 和可选的 station.db");
            if(name==".iv-preflight") marked=true;
        }
        require(marked,"预检目录缺少 .iv-preflight 标记");
    }
};

double number(const Json& n,const std::string& field) {
    require(n.is_number() && std::isfinite(n.get<double>()),"无效预检数值 "+field);
    return n.get<double>();
}

void checkBounds(const Json& spec,double value) {
    require(std::isfinite(value) && value>=0,"自检分数无效");
    if(spec.contains("score_min"))
        require(value>=number(spec.at("score_min"),"score_min"),"自检分数低于发布下限");
    if(spec.contains("score_max"))
        require(value<=number(spec.at("score_max"),"score_max"),"自检分数高于发布上限");
}

Json protocolCheck(const Json& cfg) {
    // 共用设备参数检查。发布包额外要求绿灯配置、包内路径和协议摘要。
    const bool isIndustrial=industrial(cfg);
    if(isIndustrial) {
        const auto& io=cfg.at("io");
        device::parseCan(io);
        require(io.at("green_verified").is_boolean(),"CAN 开关配置无效 green_verified");
    }
    if(cfg.contains("tcp") && cfg.at("tcp").value("enabled",false))
        device::parseTcp(cfg.at("tcp"));

    const auto light=cfg.value("light",Json::object());
    if(!device::parseLight(light,isIndustrial)) return nullptr;
    device::Protocol protocol;
    protocol.load(member(device::str(light,"protocol_file")).string());
    require(light.at("protocol_sha256")==protocol.digest,"照度协议摘要与配方不符");
    device::parseLightLimits(light,isIndustrial,protocol.rangeMin,protocol.rangeMax);
    return protocol.digest;
}

Json checkPrimary(const Json& cfg,const Json& spec) {
    const auto& expected=spec.at("expected");
    require(expected=="OK" || expected=="NG","发布样例预期判定应为 OK 或 NG");
    auto photo=member(spec.at("image").get<std::string>());
    std::ifstream stream(photo,std::ios::binary);
    require(stream.is_open(),"无法打开自检样例");
    std::string bytes((std::istreambuf_iterator<char>(stream)),std::istreambuf_iterator<char>());
    require(!stream.bad() && !bytes.empty() && sha256(bytes)==spec.at("sha256"),"自检样例摘要不匹配");
    auto image=cv::imdecode(std::vector<uchar>(bytes.begin(),bytes.end()),
                            cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION);
    require(!image.empty(),"自检样例无法解码");
    auto backend=loadBackend(cfg);
    require(backend.model!=nullptr,"采集模式不支持发布自检");
    auto& engine=*backend.model;
    auto observation=engine.observe(image);
    auto result=engine.inspect(image,observation);
    require(expected==name(result.decision),
            std::string("主包自检判定不符，得到 ")+name(result.decision)+" "+result.reason);
    require(result.evidence.at("package")==engine.hash(),"自检加载的检测包不一致");
    Json out={{"decision",name(result.decision)},{"package_hash",engine.hash()},
              {"backend",backend.status.at("name")},{"image_sha256",spec.at("sha256")},
              {"score",nullptr},{"threshold",nullptr},{"rules",nullptr}};
    const auto& mode=cfg.at("mode");
    if(mode=="rules" || mode=="fusion") {
        for(const auto* channel:{"scratch","dent","chip"}) {
            const auto& rule=result.evidence.at("rules").at(channel);
            double score=number(rule.at("score"),channel),threshold=number(rule.at("threshold"),channel);
            require(score>=0 && threshold>=0,"规则自检分数或阈值无效");
            out["rules"][channel]={{"score",score},{"threshold",threshold}};
        }
    }
    if(mode=="bank" || mode=="fusion") {
        require(result.score && result.threshold && std::isfinite(*result.threshold) &&
                *result.threshold>=0 && result.evidence.at("bank").at("backend")==cfg.at("backend"),
                "模型自检缺少有效分数、阈值或后端信息");
        checkBounds(spec,*result.score);
        out["score"]=*result.score;
        out["threshold"]=*result.threshold;
    } else {
        require(!spec.contains("score_min") && !spec.contains("score_max"),
                "纯规则包没有统一模型分数，不能指定模型分数范围");
    }
    return out;
}
} // namespace

Json preflight(const fs::path& dbCopy) {
    CopyDirectory isolated(dbCopy);
    const auto manifest=readJson(member("package.json"));
    const auto& release=manifest.at("release");
    const auto id=device::str(release,"id");
    require(release.at("db_version").is_number_integer() && release.at("db_version")==3,
            "发布数据库版本与程序不一致");
    auto configFile=member("config/station.json");
    if(manifest.contains("sha256"))
        require(manifest.at("sha256").at("config/station.json")==fileHash(configFile),"发布配方摘要不符");
    auto cfg=readJson(configFile);
    checkConfig(cfg);
    require(!captureOnly(cfg),"发布包必须启用正式检测模式");
    isolated.isolate(cfg);
    auto protocol=protocolCheck(cfg);
    auto result=checkPrimary(cfg,release.at("self_check"));
    result["cpu_fallback"]=nullptr;
    if(hasCpuFallback(cfg)) {
        const auto& spec=cfg.at("cpu_fallback").at("self_check");
        member(spec.at("image").get<std::string>());
        auto backup=loadBackend(cfg,"release_preflight");
        const auto& check=backup.status.at("self_check");
        require(backup.model && backup.status.at("name")=="ort" &&
                check.at("result")==spec.at("expected") && number(check.at("threshold"),"threshold")>=0,
                "ORT 备用包自检未通过");
        checkBounds(spec,number(check.at("score"),"score"));
        result["cpu_fallback"]=backup.status;
    }

    // 不启动 Station，不调用 recover/maintain；迁移无需生产图片，也不改动副本中的检测业务状态。
    isolated.isolate(cfg);
    cfg["storage"]["root"]=isolated.pinned().string();
    Json before={{"user_version",0},{"tables",Json::object()}};
    if(fs::exists(isolated.pinned()/"station.db")) {
        Store source(cfg,true);
        before=source.schemaHealth(true);
    }
    Store copy(cfg);
    auto schema=copy.schemaHealth(true);
    require(schema.at("user_version")==release.at("db_version"),"副本迁移未达到发布数据库版本");
    // v1 到 v3 只加表，既有行须完全保留，新增表应为空。
    const auto& prior=before.at("tables");
    const auto& migrated=schema.at("tables");
    for(const auto& [name,summary]:prior.items())
        require(migrated.contains(name) && migrated.at(name)==summary,"副本迁移改变既有记录  "+name);
    for(const auto& [name,summary]:migrated.items())
        require(prior.contains(name) || summary.at("rows")==0,"副本迁移在新增表产生业务记录  "+name);
    result["schema_before"]=std::move(before);
    result.update({{"id",id},{"db_version",schema.at("user_version")},{"schema",schema},
                   {"protocol_sha256",protocol},{"profile",cfg.at("profile")},{"mode",cfg.at("mode")}});
    return result;
}
} // namespace iv
