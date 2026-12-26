#include "vision/recipe.hpp"
#include "common/files.hpp"
#include "common/config.hpp"
#include "inspection/engine/engine.hpp"
#include "storage/store.hpp"
#include "vision/background/desk_profiles.hpp"
#include "outputs.hpp"
#include <opencv2/imgcodecs.hpp>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <iostream>
#include <set>
#include <system_error>

namespace {
using namespace iv;
constexpr auto help=
    "iv_reinspect --store 运行或归档目录 --id 检测编号 --package 原版本根目录 --out 新目录\n"
    "只读 station.db、images 和记录引用的 desks 空台图，使用锁帧时的配方及后端。\n"
    "输出目录须在运行库和发布包之外。\n"
    "仅比对单帧计算，不能重演连续稳定性、现场联锁、故障或提交时序。\n";

bool under(const fs::path& child,const fs::path& root) {
    auto rel=child.lexically_relative(root);
    return !rel.empty() && *rel.begin()!="..";
}

struct Options {
    fs::path data,package,out;
    std::string id;
    Options(int argc,char** argv) {
        std::set<std::string> seen;
        for(int i=1;i<argc;++i) {
            std::string key=argv[i];
            if(++i==argc || !seen.insert(key).second) throw std::invalid_argument(help);
            if(key=="--store") data=argv[i];
            else if(key=="--package") package=argv[i];
            else if(key=="--id") id=argv[i];
            else if(key=="--out") out=argv[i];
            else throw std::invalid_argument(help);
        }
        if(data.empty() || package.empty() || id.empty() || out.filename().empty())
            throw std::invalid_argument(help);
        data=fs::canonical(data);
        package=fs::canonical(package);
        out=fs::weakly_canonical(fs::absolute(out));
        if(!fs::is_regular_file(fs::symlink_status(data/"station.db")) || !fs::is_directory(package))
            throw std::invalid_argument("缺少工位数据库或原版本根目录");
        if(fs::exists(fs::symlink_status(out)) || under(out,data) ||
           (fs::exists(package/"package.json") && under(out,package)))
            throw std::invalid_argument("请在运行库和发布包之外指定新的输出目录");
    }
};

// 保留存档配方不动，只将实际用到的资源路径锚定在指定目录。Engine 再核对成像参数、
// 规则模板、特征库与阈值，禁止以新工位配置或自动切换后端代替旧包。
Json bindResources(Json cfg,const Json& row,const Json& evidence,const fs::path& root) {
    checkConfig(cfg);
    if(cfg.at("version")!=row.at("recipe_version") || cfg.at("mode")!=row.at("algorithm") ||
       evidence.at("package")!=row.at("model_hash"))
        throw std::runtime_error("历史配方、结果证据和建单版本不一致");
    if(cfg.contains("release")) {
        const auto& pin=cfg.at("release");
        auto file=root/"package.json";
        if(fileHash(file)!=pin.at("manifest_sha256"))
            throw std::runtime_error("请提供建单时的原发布包，清单摘要不同");
        auto manifest=readJson(file);
        if(manifest.at("release").at("id")!=pin.at("id") || manifest.at("station_id")!=cfg.at("station_id"))
            throw std::runtime_error("发布版本或工位身份不符");
    }
    if(cfg.contains("active_fallback")) {
        const auto& active=cfg.at("active_fallback");
        if(cfg.at("backend")!="ort" || hasCpuFallback(cfg) || active.at("name")!="ort" ||
           !active.at("degraded").get<bool>() || active.at("package")!=row.at("model_hash") ||
           evidence.at("fallback")!=active)
            throw std::runtime_error("历史 CPU 备用包身份不一致");
    } else if(evidence.contains("fallback")) throw std::runtime_error("缺少 CPU 切换档案");
    if(evidence.contains("bank") && evidence.at("bank").at("backend")!=cfg.at("backend"))
        throw std::runtime_error("历史后端与检测证据不一致");
    auto bind=[&](const char* key) {
        fs::path path=fs::canonical(root/cfg.at(key).get<std::string>());
        if(!under(path,root)) throw std::invalid_argument(std::string("资源超出原版本目录 ")+key);
        cfg[key]=path.string();
    };
    bind("background_file");
    if(!cfg.at("calibration_file").is_null()) bind("calibration_file");
    if(cfg.at("mode")!="bank") bind("rules_dir");
    if(cfg.contains("bench_specs")) {
        for(const auto& spec:cfg.at("bench_specs")) {
            auto dir=specRecipe(cfg,spec).at("rules_dir").get<std::string>();
            if(!under(fs::canonical(dir),root))
                throw std::invalid_argument("规格规则包超出原版本目录");
        }
    }
    if(cfg.at("mode")!="rules") bind("model_dir");
    return cfg;
}

// 同一个槽位可以反复学习。历史记录只使用锁帧时的图像摘要，不读取当前槽位配置。
void restoreDesk(Engine& engine,const fs::path& data,const Json& recipe,const Json& evidence) {
    const auto q=evidence.find("quality");
    if(q==evidence.end() || (!q->contains("desk_slot") && !q->contains("desk_sha256"))) return;
    if(!q->contains("desk_slot") || !q->at("desk_slot").is_string())
        throw std::runtime_error("历史记录缺少有效的空台背景槽位");
    const auto slot=q->at("desk_slot").get<std::string>();
    if(slot=="factory") return;
    if(slot!="wood" && slot!="black" && slot!="gray")
        throw std::runtime_error("历史记录中的空台背景槽位未知");
    if(!q->contains("desk_sha256") || !q->at("desk_sha256").is_string() || q->at("desk_sha256")=="")
        throw std::runtime_error("历史记录缺少已学习空台图的摘要");
    try {
        engine.setDesk(readDeskReference(data,recipe,slot,q->at("desk_sha256").get<std::string>()));
    } catch(const std::exception& e) {
        throw std::runtime_error(std::string("无法恢复锁帧时的空台背景，请检查归档中的 desks 目录。")+e.what());
    }
}

void copyHistory(const fs::path& from,const fs::path& to,const Json& hashes) {
    const std::set<std::string> allowed={"raw.png","aligned.png","pose.png","overlay.png","difference.png",
                                         "map.f32","rules_map.f32"};
    if(!hashes.contains("raw.png") || fs::is_symlink(from.parent_path()) || fs::is_symlink(from))
        throw std::runtime_error("缺少原图摘要或历史图片目录为链接");
    fs::create_directory(to);
    for(const auto& [name,digest]:hashes.items()) {
        if(!allowed.count(name) || !fs::is_regular_file(fs::symlink_status(from/name)))
            throw std::runtime_error("非法或缺失的历史证据 "+name);
        fs::copy_file(from/name,to/name);
        if(fileHash(to/name)!=digest) throw std::runtime_error("历史证据摘要不符 "+name);
    }
}

Json pairScore(const Json& a,const Json& b) {
    Json item;
    for(auto key:{"score","threshold"}) {
        auto old=a.value(key,Json(nullptr)),now=b.value(key,Json(nullptr));
        Json delta=nullptr;
        if(old.is_number() && now.is_number()) delta=now.get<double>()-old.get<double>();
        item[key]={{"original",old},{"replay",now},{"replay_minus_original",delta}};
    }
    return item;
}

Json compare(const Json& row,const Json& original,const Json& replay,const fs::path& dir) {
    const auto& fresh=replay.at("evidence");
    Json result={{"inspection_id",row.at("inspection_id")},{"model_hash",row.at("model_hash")},
        {"recipe_version",row.at("recipe_version")},{"algorithm",row.at("algorithm")},
        {"original",row.at("result")},{"replay",replay.at("decision")},
        {"decision_equal",row.at("result")==replay.at("decision")},
        {"original_reason",row.at("reason")},{"replay_reason",replay.at("reason")},
        {"review_count",row.at("reviews").size()},{"scope","single_frame"},
        {"limits","只重算原始锁帧，未重演帧间运动、连续稳定性、设备联锁、超时及提交前撤销。历史终态包含这些条件。"},
        {"aligned_pixels_equal",nullptr},{"utc_ms",utcMs()}};
    // 老记录没有分离保存视觉判定时，不以工位终态代填。
    auto vision=original.value("vision_decision",Json(nullptr));
    result["vision_decision"]={{"original",vision},{"replay",replay.at("decision")},
        {"replay_reason",replay.at("reason")},{"equal",nullptr},{"original_differs_from_final",nullptr}};
    if(vision.is_object()) {
        result["vision_decision"]["equal"]=vision.at("result")==replay.at("decision");
        result["vision_decision"]["original_differs_from_final"]=vision.at("result")!=row.at("result");
    }
    result["vision_input"]=replay.at("vision_input");
    if(original.contains("bank") || fresh.contains("bank")) result["bank"]=pairScore(row,replay);
    auto old=original.value("rules",Json::object()),now=fresh.value("rules",Json::object());
    for(auto c:{"scratch","dent","chip"}) if(old.contains(c) || now.contains(c))
        result["rules"][c]=pairScore(old.value(c,Json::object()),now.value(c,Json::object()));
    const auto& a=original.at("sha256");
    const auto& b=replay.at("sha256");
    for(auto name:{"aligned.png","pose.png","overlay.png","difference.png","map.f32","rules_map.f32"}) {
        if(!a.contains(name) && !b.contains(name)) continue;
        result["file_comparison"][name]=!a.contains(name)?"replay_only":!b.contains(name)?"original_only":
                                          a.at(name)==b.at(name)?"identical":"different";
    }
    if(a.contains("aligned.png") && b.contains("aligned.png")) {
        auto x=cv::imread((dir/"original/aligned.png").string(),cv::IMREAD_UNCHANGED);
        auto y=cv::imread((dir/"replay/aligned.png").string(),cv::IMREAD_UNCHANGED);
        result["aligned_pixels_equal"]=!x.empty() && x.size()==y.size() && x.type()==y.type() &&
                                       cv::norm(x,y,cv::NORM_INF)==0;
    }
    return result;
}

Json reinspect(const Options& opt) {
    // reader=true 不迁移、不恢复记录、不连接设备。快照来自当时启用的配方，复核不替代原判。
    const Json connection={{"storage",{{"root",opt.data.string()}}}};
    const auto row=Store(connection,true).detail(opt.id);
    if(row.at("result")=="PENDING" || row.at("image_state")!="READY")
        throw std::runtime_error("仅可重放已完成且图片可用的工件，当前状态 "+row.at("image_state").get<std::string>());
    auto recipe=Json::parse(row.at("recipe_json").get<std::string>());
    auto evidence=Json::parse(row.at("evidence_json").get<std::string>());
    if(!evidence.contains("sha256") || !evidence.contains("package"))
        throw std::runtime_error("历史记录缺少原图或算法包摘要，无法按原包重放");
    auto cfg=bindResources(recipe,row,evidence,opt.package);
    Engine engine(cfg);
    if(engine.hash()!=row.at("model_hash")) throw std::runtime_error("算法包与检测编号绑定的摘要不一致");
    restoreDesk(engine,opt.data,recipe,evidence);
    auto stage=opt.out.parent_path()/(".reinspect-"+uid());
    if(!fs::create_directories(stage)) throw std::runtime_error("无法创建独立输出目录");
    try {
        copyHistory(opt.data/"images"/opt.id,stage/"original",evidence.at("sha256"));
        writeAtomic(stage/"original/record.json",row.dump(2)+"\n");
        writeAtomic(stage/"original/recipe.json",recipe.dump(2)+"\n");
        auto image=cv::imread((stage/"original/raw.png").string(),cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION);
        auto ob=engine.observe(image);
        // 单帧灰度、姿态与清晰度重新测量。历史门禁只能收紧，不能把这次坏图改为合格。
        auto input=evidence.value("vision_input",Json(nullptr));
        Json observed={{"good",ob.good},{"reason",ob.reason}};
        bool restored=input.is_object() && !input.at("good").get<bool>() && ob.good;
        if(restored) {
            ob.good=false;
            ob.reason=input.at("reason").get<std::string>();
        }
        auto result=engine.inspect(image,ob);
        Json replay={{"inspection_id",opt.id},{"scope","single_frame"},{"package_root",opt.package.string()},
                     {"vision_input",{{"original",input},{"observed",observed},{"restored_hold",restored},
                                      {"effective",{{"good",ob.good},{"reason",ob.reason}}}}},
                     {"active_fallback",recipe.contains("active_fallback")}};
        saveOutputs(stage/"replay",image,result,replay);
        auto report=compare(row,evidence,replay,stage);
        writeAtomic(stage/"comparison.json",report.dump(2)+"\n");
        syncDir(stage);
        if(::renameat2(AT_FDCWD,stage.c_str(),AT_FDCWD,opt.out.c_str(),RENAME_NOREPLACE)<0)
            throw std::system_error(errno,std::generic_category(),"保存重放结果");
        syncDir(opt.out.parent_path());
        return report;
    } catch(...) {
        std::error_code ignored;
        fs::remove_all(stage,ignored);
        throw;
    }
}
}

int main(int argc,char** argv) try {
    if(argc==2 && std::string(argv[1])=="--help") {std::cout<<help;return 0;}
    auto report=reinspect(Options(argc,argv));
    std::cout<<report.dump()<<'\n';
    return 0;
} catch(const std::exception& e) {
    std::cerr<<"按编号重放失败 "<<e.what()<<'\n';
    return 1;
}
