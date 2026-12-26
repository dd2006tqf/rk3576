#include "common/files.hpp"
#include "inference/bank/bank.hpp"
#include "inspection/engine/engine.hpp"
#include "common/config.hpp"
#include "coverage.hpp"
#include "registration.hpp"
#include "public_batch.hpp"
#include <sys/resource.h>
#include "neighbor.hpp"
#include "jobs.hpp"
#include "outputs.hpp"
#include <opencv2/imgcodecs.hpp>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>

namespace {
using namespace iv;
using namespace iv::jobs;
struct Lookup {
    std::map<std::string,std::unique_ptr<NeighborImages>> sources;
    Json save(const fs::path& dir,const Result& r,const std::string& key="B") {
        if(sources.empty() || !r.evidence.contains("bank")) return nullptr;
        return sources.at(key)->save(dir,r.aligned,r.evidence.at("bank"));
    }
};

struct Results {
    std::string csv="run_id,sample_id,part_id,result,reason\n";
    Json records=Json::array();
    void add(const std::string& run,const Job& job,const Result& r,Json record,const fs::path& folder) {
        csv+=run+","+quotedCsv(job.sample)+","+quotedCsv(job.part)+","+name(r.decision)+","+quotedCsv(r.reason)+"\n";
        record["record_sha256"]=fileHash(folder/"record.json");
        record.erase("evidence");
        std::cout<<record.dump()<<'\n';
        records.push_back(std::move(record));
    }
    Json publish(const fs::path& path) const {
        fs::create_directories(path);
        writeAtomic(path/"results.csv",csv);
        writeAtomic(path/"predictions.json",records.dump(2));
        return {{"results_sha256",sha256(csv)},{"predictions_sha256",fileHash(path/"predictions.json")}};
    }
};

double ms(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}

// 单件横向表保留原始分数、各自阈值和耗时。融合没有独立的标量阈值。
std::string pairedRow(const Job& job,const Json& info,const std::map<std::string,Result>& predictions,
                      bool different) {
    auto text=[&](const char* key){return quotedCsv(info.value(key,""));};
    std::string line=text("run_id")+","+text("scope")+","+quotedCsv(job.sample)+","+quotedCsv(job.part)+
        ","+text("image_sha256")+","+(different?"1":"0");
    for(const auto* key:{"A","B","C","D"}) {
        line+=',';
        if(auto r=predictions.find(key);r!=predictions.end()) line+=name(r->second.decision);
    }
    auto number=[&](const Json& data,const std::string& path) {
        line+=',';
        const Json::json_pointer ptr(path);
        if(data.contains(ptr) && data.at(ptr).is_number()) line+=data.at(ptr).dump();
    };
    const auto& rule=predictions.at("A").evidence;
    for(const auto* channel:{"scratch","dent","chip"}) {
        const auto path=std::string("/rules/")+channel;
        number(rule,path+"/score");
        number(rule,path+"/threshold");
    }
    auto scores=[&](const char* key) {
        if(!predictions.count(key)) {line+=",,";return;}
        const auto& result=predictions.at(key);
        line+=',';
        if(result.score) line+=Json(*result.score).dump();
        line+=',';
        if(result.threshold) line+=Json(*result.threshold).dump();
    };
    scores("B");
    scores("D");
    number(info,"/align_ms");
    number(rule,"/rules/compute_ms");
    number(predictions.at("B").evidence,"/bank/extract_ms");
    number(predictions.at("B").evidence,"/bank/search_ms");
    if(predictions.count("D")) number(predictions.at("D").evidence,"/bank/search_ms");
    else line+=',';
    number(info,"/all_candidates_ms");
    if(predictions.count("E")) {
        const auto& e=predictions.at("E");
        line+=',';
        line+=name(e.decision);
        scores("E");
        number(e.evidence,"/bank/search_ms");
    }
    return line+"\n";
}

// 下游只接收冻结清单与图像。差异表不推断真值或准确率。
void pairedRun(const std::vector<Job>& jobs,Engine& engine,const fs::path& out,Json& run,Lookup& lookup) {
    const auto& packages=engine.candidatePackages();
    const auto id=run.at("run_id").get<std::string>();
    std::map<std::string,Results> results;
    Json differences=Json::array();
    std::string table="run_id,scope,sample_id,part_id,image_sha256,different,A,B,C,D,"
                      "scratch_score,scratch_threshold,dent_score,dent_threshold,chip_score,chip_threshold,"
                      "B_score,B_threshold,D_score,D_threshold,align_ms,rules_ms,feature_ms,B_search_ms,"
                      "D_search_ms,all_candidates_ms";
    if(packages.count("E")) table+=",E,E_score,E_threshold,E_search_ms";
    table+='\n';
    size_t index=0;
    for(const auto& job:jobs) {
        const auto number=std::to_string(++index);
        const auto shared=out/"inputs"/number;
        Json info={{"run_id",id},{"scope",run.at("scope")},{"part_id",job.part},{"sample_id",job.sample},{"image",job.file.string()}};
        cv::Mat image,visible;
        std::map<std::string,Result> predictions;
        try {
            image=load(job,info);
            if(run.contains("plan") && run.at("plan").at("image_sha256").at(index-1)!=info.at("image_sha256")) {
                image.release();
                throw std::runtime_error("读入时图像摘要与登记不符");
            }
            engine.reset();
            auto start=Clock::now();
            const auto observation=engine.observe(image);
            info["align_ms"]=ms(start);
            info["quality"]=observation.quality;
            if(observation.part) {
                visible=observation.part->mask;
                info["alignment"]=observation.part->evidence;
            }
            predictions=engine.inspectCandidates(image,observation);
            info["all_candidates_ms"]=ms(start);
        } catch(const std::exception& e) {
            predictions.clear();
            for(const auto& entry:packages) {
                auto& r=predictions[entry.first];
                r.decision=Decision::Error;
                r.reason=e.what();
                r.evidence["package"]=entry.second;
            }
            info["failure"]=e.what();
        }
        fs::create_directories(shared);
        saveInputImages(shared,info,image,predictions.at("C"));
        saveEvidenceImage(shared,info,"visible.png",visible);
        writeAtomic(shared/"input.json",info.dump(2)+"\n");
        const auto digest=fileHash(shared/"input.json");
        Json decisions=Json::object();
        bool different=false;
        auto neighbor=lookup.save(shared/"neighbor_B",predictions.at("B"));
        for(const auto& [key,r]:predictions) {
            Json record={{"run_id",id},{"sample_id",job.sample},{"part_id",job.part},{"candidate",key},{"scope",run.at("scope")},
                         {"package",packages.at(key)},{"directory",number},
                         {"shared_input","../../inputs/"+number+"/input.json"},{"input_sha256",digest},
                         {"coverage_sha256",run.at("coverage_sha256")}};
            if(key=="C") record["sources"]={"A","B"};
            if(r.evidence.contains("bank") && !lookup.sources.empty()) {
                const std::string bank=key=="C"?"B":key;
                auto link=bank=="B"?neighbor:lookup.save(shared/("neighbor_"+bank),r,bank);
                if(link.is_object()) {
                    link["directory"]="../../inputs/"+number+"/neighbor_"+bank;
                    record["neighbor"]=std::move(link);
                }
            }
            // 各候选按实际参与的共享阶段合计，保留单独的全批对照总时间。
            record["processing_ms"]=nullptr;
            if(r.evidence.contains("render_ms")) {
                double spent=info.at("align_ms").get<double>()+r.evidence.at("render_ms").get<double>();
                if(r.evidence.contains("rules")) spent+=r.evidence.at("rules").at("compute_ms").get<double>();
                if(r.evidence.contains("bank")) {
                    auto& b=r.evidence.at("bank");
                    spent+=b.at("extract_ms").get<double>()+b.at("search_ms").get<double>();
                }
                record["processing_ms"]=spent;
            }
            saveOutputs(out/key/number,image,r,record);
            decisions[key]=name(r.decision);
            if(r.decision!=predictions.at("A").decision) different=true;
            results[key].add(id,job,r,std::move(record),out/key/number);
        }
        if(run.contains("plan")) {
            // 先完整发布这一件的所有候选。中断后保管端可按主图顺序恢复已落盘的结果。
            Json finished=Json::object();
            for(const auto& [key,result]:results) finished[key]=result.records.back();
            writeAtomic(out/"checkpoints"/(number+".json"),finished.dump()+"\n");
        }
        table+=pairedRow(job,info,predictions,different);
        if(different) differences.push_back({{"scope",run.at("scope")},{"part_id",job.part},{"sample_id",job.sample},
                                              {"directory",number},{"decisions",decisions}});
    }
    for(const auto& [key,result]:results) run["outputs"][key]=result.publish(out/key);
    writeAtomic(out/"paired.csv",table);
    run["paired_csv_sha256"]=sha256(table);
    writeAtomic(out/"differences.json",differences.dump(2)+"\n");
    run["differences_sha256"]=fileHash(out/"differences.json");
    run["different_parts"]=differences.size();
}

void singleRun(const std::vector<Job>& jobs,Engine& engine,const fs::path& out,Json& run,Lookup& lookup) {
    const auto id=run.at("run_id").get<std::string>();
    Results results;
    size_t index=0;
    for(const auto& job:jobs) {
        auto dir=std::to_string(++index);
        Json record={{"run_id",id},{"part_id",job.part},{"sample_id",job.sample},{"directory",dir},
                     {"package",engine.hash()},{"image",job.file.string()}};
        cv::Mat image;
        Result r;
        try {
            image=load(job,record);
            if(run.contains("plan") && run.at("plan").at("image_sha256").at(index-1)!=record.at("image_sha256")) {
                image.release();
                throw std::runtime_error("读入时图像摘要与登记不符");
            }
            engine.reset();
            auto start=Clock::now();
            auto ob=engine.observe(image);
            record["align_ms"]=ms(start);
            r=engine.inspect(image,ob);
            record["processing_ms"]=ms(start);
        } catch(const std::exception& e) {
            r.decision=Decision::Error;
            r.reason=e.what();
            record["processing_ms"]=nullptr;
        }
        if(!lookup.sources.empty() && r.evidence.contains("bank")) {
            const auto location="neighbors/"+dir;
            record["neighbor"]=lookup.save(out/location,r);
            record["neighbor"]["directory"]="../"+location;
        }
        saveOutputs(out/dir,image,r,record);
        results.add(id,job,r,std::move(record),out/dir);
        if(run.contains("plan")) {
            auto key=run.at("candidates").begin().key();
            writeAtomic(out/"checkpoints"/(dir+".json"),Json{{key,results.records.back()}}.dump()+"\n");
        }
    }
    run.update(results.publish(out));
}
} // namespace

int main(int argc,char** argv) try {
    using namespace iv;
    using namespace iv::jobs;
    for(int i=1;i<argc;++i) if(std::string(argv[i])=="--model") return publicBatch(argc,argv);
    fs::path input,out,cfgPath,quarter,farthest;
    Registration registration;
    bool paired=false,neighbors=false;
    const std::string usage="iv_eval --config 冻结配方 --input 主图清单.json [--paired [--quarter-dir 分层库] [--farthest-dir 最远点库]] [--neighbors] [--out 新目录]"
        "\n拍摄前用 --preregister 方案.json 和 image=null 的编号清单，方案填 split=test、primary、software、criteria，可选 pixel_lines。"
        "\n拍摄后可在 --freeze 时附加 --protocol protocol.json --protocol-pin 拍摄前摘要。"
        "\n规则、特征或配对批次可追加 --freeze 登记.json 仅冻结，或 --plan plan.json --pin 计划摘要 执行冻结批次。"
        "\n登记字段 split、primary、software、criteria、manifest_sha256、truth_sha256、image_list_sha256，可选 pixel_lines。";
    for(int i=1;i<argc;++i) {
        std::string key=argv[i];
        if(key=="--help") {std::cout<<usage<<"\n"<<publicBatchUsage<<"\n--paired 使用 fusion 配方共用一次定位和特征提取，分别输出 A 规则、B 全量、C 融合和可选 D 分层、E 最远点。\n--neighbors 反查热点匹配的良品原图和对应格心，需保留建库输入图片。\n";return 0;}
        if(key=="--neighbors") {neighbors=true;continue;}
        if(key=="--paired") {paired=true;continue;}
        if(++i==argc) throw std::invalid_argument("缺少参数 "+key);
        if(key=="--config") cfgPath=argv[i];
        else if(key=="--input") input=argv[i];
        else if(key=="--out") out=argv[i];
        else if(key=="--quarter-dir") quarter=argv[i];
        else if(key=="--farthest-dir") farthest=argv[i];
        else if(key=="--preregister") registration.preregister=argv[i];
        else if(key=="--protocol") registration.protocol=argv[i];
        else if(key=="--protocol-pin") registration.protocolPin=argv[i];
        else if(key=="--freeze") registration.freeze=argv[i];
        else if(key=="--plan") registration.plan=argv[i];
        else if(key=="--pin") registration.pin=argv[i];
        else throw std::invalid_argument("未知参数 "+key);
    }
    bool sampled=!quarter.empty() || !farthest.empty();
    if(cfgPath.empty() || input.empty() || (!paired && sampled)) throw std::invalid_argument(usage);
    if((!registration.preregister.empty() && (!registration.freeze.empty() || !registration.plan.empty())) ||
       (!registration.freeze.empty() && !registration.plan.empty()) ||
       (registration.protocol.empty()!=registration.protocolPin.empty()) ||
       (!registration.protocol.empty() && registration.freeze.empty()) ||
       (registration.plan.empty()!=registration.pin.empty())) throw std::invalid_argument(usage);
    const std::string id=uid();
    if(out.empty()) out=fs::path("runs")/id;
    const auto listing=bytes(input);
    auto jobs=readJobs(Json::parse(listing),input.parent_path());
    auto cfg=readJson(cfgPath);
    checkConfig(cfg);
    if(cfg.contains("texture_study") && (!paired || sampled))
        throw std::invalid_argument("纹理对照请使用 --paired，且不传入抽样库");
    Engine engine(cfg,quarter,farthest);
    Lookup lookup;
    if(neighbors) {
        if(cfg.at("mode")=="rules") throw std::invalid_argument("规则模式没有特征近邻");
        lookup.sources["B"]=std::make_unique<NeighborImages>(cfg);
        if(!quarter.empty()) lookup.sources["D"]=std::make_unique<NeighborImages>(sampledRecipe(cfg,quarter,"stratified"));
        if(!farthest.empty()) lookup.sources["E"]=std::make_unique<NeighborImages>(sampledRecipe(cfg,farthest,"farthest"));
    }
    Json run={{"run_id",id},{"started_ms",utcMs()},{"input_sha256",sha256(listing)},{"package",engine.hash()},
              {"recipe",cfg},{"items",jobs.size()},{"paired",paired},{"neighbors",neighbors},{"complete",false}};
    run["software_sha256"]=fileHash("/proc/self/exe");
    if(paired) run["candidates"]=engine.candidatePackages();
    if(!fs::create_directories(out)) throw std::runtime_error("请选用新的输出目录");
    if(registration.freeze.empty() && registration.preregister.empty()) writeAtomic(out/"run.json",run.dump(2));
    writeAtomic(out/"input.json",listing);
    if(paired) {
        auto coverage=saveCoverage(cfg,out/"coverage");
        if(coverage.at("engine_sha256")!=engine.hash()) throw std::runtime_error("覆盖区与检测引擎的版本不一致");
        run["coverage_sha256"]=coverage.at("coverage_sha256");
        run["scope"]=coverage.at("scope");
        run["source_samples_sha256"]=coverage.at("source_samples_sha256");
        if(!quarter.empty()) run["quarter_dir"]=quarter.string();
        if(!farthest.empty()) run["farthest_dir"]=farthest.string();
        for(auto type:{"calibration","background"}) {
            auto key=std::string(type);
            auto data=bytes(cfg.at(key+"_file").get<std::string>());
            if(sha256(data)!=cfg.at(key+"_sha256")) throw std::runtime_error("标定或背景内容发生变化");
            writeAtomic(out/"coverage"/(key+(key=="background"?".png":".json")),data);
        }
        if(registration.prepare(jobs,out,run)) return 0;
        run["timing_definition"]="定位 + 实际启用分支的计算 + 本候选绘图。共用阶段按参与方案分别计入，独立进程耗时需另行记录。";
        writeAtomic(out/"run.json",run.dump(2));
        pairedRun(jobs,engine,out,run,lookup);
    } else {
        if(registration.prepare(jobs,out,run)) return 0;
        writeAtomic(out/"run.json",run.dump(2));
        singleRun(jobs,engine,out,run,lookup);
    }
    struct rusage usageData{};
    if(::getrusage(RUSAGE_SELF,&usageData)==0) run["peak_rss_kib"]=usageData.ru_maxrss;
    run["complete"]=true;
    run["finished_ms"]=utcMs();
    writeAtomic(out/"run.json",run.dump(2));
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
