#include "common/files.hpp"
#include "registration.hpp"
#include "inference/bank/provenance.hpp"
#include <iostream>

namespace iv::jobs {
namespace {
void require(bool ok,const std::string& message) {
    if(!ok) throw std::invalid_argument(message);
}

Json describe(const Json& registration,Json& run,const std::vector<Job>& jobs,bool early=false) {
    const auto& cfg=run.at("recipe");
    const auto& candidates=run.at("candidates");
    const std::set<std::string> allowed={"split","primary","software","criteria","manifest_sha256",
                                        "truth_sha256","image_list_sha256","pixel_lines","input_sha256","parts",
                                        "bindings_sha256","archive_manifest_sha256"};
    require(registration.is_object(),"需要登记信息对象");
    for(auto it=registration.begin();it!=registration.end();++it)
        require(allowed.count(it.key()),"登记文件存在不接受的字段 "+it.key());
    if(registration.contains("input_sha256"))
        require(registration.at("input_sha256")==run.at("input_sha256"),"输入清单已更改");
    if(registration.contains("parts")) require(registration.at("parts")==jobs.size(),"登记数量不一致");
    auto split=registration.at("split").get<std::string>();
    require(split=="test" || split=="pilot" || split=="val","分组必须为 test、pilot 或 val");
    if(early) {
        require(split=="test" && registration.size()==(registration.contains("pixel_lines")?5u:4u),
                "拍摄前只登记 split=test、primary、software、criteria 和可选 pixel_lines");
        for(const auto& job:jobs) require(job.file.empty(),"拍摄前的主图编号清单只能使用空 image");
    }
    require(candidates.contains(registration.at("primary").get<std::string>()),"主方案不在候选清单中");
    for(auto key:{"software","criteria"}) {
        auto value=registration.at(key).get<std::string>();
        require(value.find_first_not_of(" \t\r\n")!=std::string::npos,"请登记程序版本和取舍依据");
    }
    const bool station=registration.contains("bindings_sha256");
    require(station==registration.contains("archive_manifest_sha256"),"现场绑定与归档摘要必须成对登记");
    require(!station || run.at("scope")!="common_texture","共同纹理区实验不能登记为现场工位");
    auto checkDigest=[&](const char* key) {
        auto value=registration.at(key).get<std::string>();
        require(value.size()==64 && value.find_first_not_of("0123456789abcdef")==std::string::npos,
                std::string("无效的冻结摘要 ")+key);
    };
    if(!early) for(auto key:{"manifest_sha256","truth_sha256","image_list_sha256"}) checkDigest(key);
    if(station) for(auto key:{"bindings_sha256","archive_manifest_sha256"}) checkDigest(key);
    Json joined,limits=Json::object();
    if(candidates.contains("A")) {
        const fs::path rulesDir=cfg.at("rules_dir").get<std::string>();
        auto rules=readJson(rulesDir/"rules.json");
        joined=cohort(rules.at("inputs"),"sample","part");
        limits["A"]={{"threshold",rules.at("threshold")},{"comparison",rules.at("comparison")},
                     {"scores_hash",rules.at("scores_hash")},{"mask_hash",rules.at("mask_hash")}};
    }
    for(const std::string key:{"B","D","E"}) if(candidates.contains(key)) {
        fs::path dir=cfg.at("model_dir").get<std::string>();
        if(key!="B" && run.at("paired")==true)
            dir=run.at(key=="D"?"quarter_dir":"farthest_dir").get<std::string>();
        auto bank=readJson(dir/"samples.json");
        auto source=cohort(bank.at("samples"),"sample_id","part_id");
        if(joined.is_null()) joined=std::move(source);
        else require(source==joined,"候选使用的建库分组不一致");
        limits[key]=readJson(dir/"threshold.json");
    }
    if(candidates.contains("C")) limits["C"]={{"requires",{"A","B"}},{"decision","OR"}};
    auto source=sha256(joined.dump());
    if(run.at("paired")==true) require(source==run.at("source_samples_sha256"),"建库实物分组不一致");
    else run["source_samples_sha256"]=source;
    std::set<std::string> parts,images,validation;
    for(const auto& [id,row]:joined.items()) {
        parts.insert(row.at("part_id").get<std::string>());
        images.insert(row.at("sha256").get<std::string>());
        if(row.at("split")=="val") validation.insert(id);
    }
    Json hashes=Json::array();
    std::set<std::string> seen;
    for(const auto& job:jobs) {
        Json hash=nullptr;
        if(!job.file.empty() && fs::is_regular_file(job.file)) {
            auto current=fileHash(job.file);
            require(seen.insert(current).second,"重复的主图 "+job.sample);
            hash=current;
        }
        if(split=="val") {
            require(validation.erase(job.sample)==1 && joined.at(job.sample).at("part_id")==job.part &&
                    joined.at(job.sample).at("sha256")==hash,"像素标定必须使用原 val 主图 "+job.sample);
        } else {
            require(!parts.count(job.part) && !joined.contains(job.sample) &&
                    (hash.is_null() || !images.count(hash.get<std::string>())),
                    "候选与建库或定阈值样本重叠 "+job.sample);
        }
        hashes.push_back(hash);
    }
    require(split!="val" || validation.empty(),"未提供完整 val 主图集合");
    if(!early) require(sha256(hashes.dump())==registration.at("image_list_sha256"),"主图内容或顺序与保管端摘要不同");
    Json spec={{"schema",1},{"registration",registration},{"limits",limits},{"image_sha256",std::move(hashes)}};
    for(auto key:{"recipe","candidates","coverage_sha256","scope","source_samples_sha256",
                  "input_sha256","items","software_sha256"}) spec[key]=run.at(key);
    return spec;
}

// 仅冻结拍摄前能确定的内容。拍摄后允许补充图片与归档，不能改候选或改变工件顺序。
Json protocolFields(const Json& spec,const std::vector<Job>& jobs) {
    Json fields={{"order",Json::array()}};
    for(const auto& job:jobs)
        fields["order"].push_back({{"part_id",job.part},{"sample_id",job.sample}});
    for(auto key:{"primary","software","criteria","split"}) fields[key]=spec.at("registration").at(key);
    for(auto key:{"schema","recipe","scope","source_samples_sha256","candidates","limits",
                  "coverage_sha256","software_sha256","items"}) fields[key]=spec.at(key);
    if(spec.contains("pixel_lines_sha256")) fields["pixel_lines_sha256"]=spec.at("pixel_lines_sha256");
    return fields;
}

void attachProtocol(Json& spec,const std::vector<Job>& jobs,const fs::path& file,
                    const std::string& pin,const fs::path& out) {
    auto contents=bytes(file);
    require(!pin.empty() && sha256(contents)==pin,"拍摄前登记摘要不一致");
    auto doc=Json::parse(contents);
    require(doc.at("fields")==protocolFields(spec,jobs) && doc.at("created_ms").is_number_integer(),
            "拍摄前后主图编号、顺序、程序或候选方案发生变化");
    spec["protocol_sha256"]=pin;
    writeAtomic(out/"protocol.json",contents);
}
}

bool Registration::prepare(const std::vector<Job>& jobs,const fs::path& out,Json& run) const {
    if(preregister.empty() && freeze.empty() && plan.empty()) return false;
    if(run.at("paired")==false) {
        auto& cfg=run.at("recipe");
        require(cfg.at("mode")=="rules" || cfg.at("mode")=="bank","联合候选登记请使用 --paired");
        std::string key="A";
        if(cfg.at("mode")=="bank") {
            const auto& bank=cfg.at("bank");
            key=bank.value("keep_percent",100)==100?"B":bank.value("sampling","stratified")=="farthest"?"E":"D";
        }
        run["candidates"]={{key,run.at("package")}};
        run["coverage_sha256"]=nullptr;
        run["scope"]="single";
    }
    const bool early=!preregister.empty();
    if(early || !freeze.empty()) {
        const auto& source=early?preregister:freeze;
        auto settings=readJson(source);
        auto spec=describe(settings,run,jobs,early);
        if(settings.contains("pixel_lines")) {
            require(run.at("paired")==true && settings.at("split")!="val","只在 pilot 或 test 配对批次中预先提供定位阈值");
            auto file=source.parent_path()/settings.at("pixel_lines").get<std::string>();
            auto text=bytes(file);
            auto lines=Json::parse(text);
            require(lines.at("candidates")==run.at("candidates") &&
                    lines.at("coverage_sha256")==run.at("coverage_sha256") &&
                    lines.at("calibration_split")=="val" && lines.at("comparison")==">",
                    "像素阈值来源与当前候选、区域不一致");
            spec["pixel_lines_sha256"]=sha256(text);
            writeAtomic(out/"pixel-lines.json",text);
        }
        if(early) {
            Json doc={{"created_ms",utcMs()},{"fields",protocolFields(spec,jobs)}};
            writeAtomic(out/"protocol.json",doc.dump(2)+"\n");
            std::cout<<Json{{"protocol",(out/"protocol.json").string()},{"sha256",fileHash(out/"protocol.json")},
                            {"primary",settings.at("primary")},{"inference_started",false}}.dump()<<'\n';
            return true;
        }
        if(!protocol.empty()) attachProtocol(spec,jobs,protocol,protocolPin,out);
        writeAtomic(out/"plan.json",spec.dump(2)+"\n");
        std::cout<<Json{{"plan",(out/"plan.json").string()},{"sha256",fileHash(out/"plan.json")},
                        {"primary",settings.at("primary")},{"inference_started",false}}.dump()<<'\n';
        return true;
    }
    auto text=bytes(plan);
    require(sha256(text)==pin,"冻结计划摘要与另行留存的 --pin 不一致");
    auto spec=Json::parse(text);
    auto expected=describe(spec.at("registration"),run,jobs);
    if(spec.at("registration").contains("pixel_lines")) {
        auto lines=bytes(plan.parent_path()/"pixel-lines.json");
        expected["pixel_lines_sha256"]=sha256(lines);
        writeAtomic(out/"pixel-lines.json",lines);
    }
    if(spec.contains("protocol_sha256"))
        attachProtocol(expected,jobs,plan.parent_path()/"protocol.json",
                       spec.at("protocol_sha256").get<std::string>(),out);
    require(expected==spec,"程序、配方、候选、主图或像素阈值已变化，不能沿用原计划");
    if(spec.at("registration").at("split")=="test") {
        auto claim=fs::canonical(plan).parent_path()/("opened-"+pin);
        require(fs::create_directory(claim),"该冻结计划已开封，不能重复执行盲测");
        syncDir(claim.parent_path());
        writeAtomic(claim/"run.json",Json{{"run_id",run.at("run_id")},{"opened_ms",utcMs()},
                    {"out",fs::absolute(out).string()}}.dump(2)+"\n");
    }
    writeAtomic(out/"plan.json",text);
    run["plan"]=std::move(spec);
    run["plan_sha256"]=pin;
    return false;
}
}
