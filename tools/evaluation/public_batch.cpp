#include "common/files.hpp"
#include "public_batch.hpp"
#include "inference/features/reference.hpp"
#include "jobs.hpp"
#include "outputs.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <map>
#include <sstream>

namespace iv {
namespace {
using jobs::quotedCsv;
constexpr size_t publicCount=115;
constexpr auto header="image,label,ref_score,ref_decision";

struct Paths {
    fs::path model,manifest,root,out;
    Paths(int argc,char** argv) {
        for(int i=1;i<argc;++i) {
            std::string flag=argv[i];
            if(++i>=argc) throw std::invalid_argument(publicBatchUsage);
            auto* target=flag=="--model"?&model:flag=="--manifest"?&manifest:
                         flag=="--image-root"?&root:flag=="--out"?&out:nullptr;
            if(!target || !target->empty() || !*argv[i]) throw std::invalid_argument(publicBatchUsage);
            *target=argv[i];
        }
        if(model.empty() || manifest.empty() || root.empty() || out.empty())
            throw std::invalid_argument(publicBatchUsage);
        root=fs::canonical(root);
        if(!fs::is_directory(root)) throw std::invalid_argument("请指定公开集 test 目录");
    }
};

struct Expected {
    std::string label;
    double score;
    std::string decision;
};
using References=std::map<std::string,Expected>;

std::string verdict(const std::string& value) {
    if(value=="OK" || value=="0") return "OK";
    if(value=="NG" || value=="1") return "NG";
    throw std::invalid_argument("公开集的标签和参考判定必须为 0/1 或 OK/NG");
}

void add(References& data,const std::string& key,const std::string& label,double score,
         const std::string& decision) {
    fs::path path=key;
    auto category=path.parent_path().string();
    auto file=path.stem().string();
    const std::string chars="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
    if(category.empty() || file.empty() || category.find_first_not_of(chars)!=std::string::npos ||
       file.find_first_not_of(chars)!=std::string::npos || path.extension()!=".png" ||
       key!=category+"/"+file+".png" || key.front()=='-')
        throw std::invalid_argument("公开图像路径应为 子类/文件名.png");
    Expected row{verdict(label),score,verdict(decision)};
    if((category=="good")!=(row.label=="OK") || !std::isfinite(score))
        throw std::invalid_argument("公开图像标签与目录冲突或分数无效 "+key);
    if(!data.emplace(key,row).second) throw std::invalid_argument("重复的公开图像 "+key);
}

// Python csv.writer 输出的四个字段均为简单标识或数值，不含逗号、换行或内嵌引号。
std::vector<std::string> columns(std::string line) {
    if(!line.empty() && line.back()=='\r') line.pop_back();
    std::vector<std::string> cells;
    size_t start=0;
    for(;;) {
        auto comma=line.find(',',start);
        auto value=line.substr(start,comma-start);
        if(value.size()>=2 && value.front()=='"' && value.back()=='"')
            value=value.substr(1,value.size()-2);
        if(value.empty() || value.find('"')!=std::string::npos)
            throw std::invalid_argument("公开集 CSV 字段为空或含无效引号");
        cells.push_back(value);
        if(comma==std::string::npos) break;
        start=comma+1;
    }
    if(cells.size()!=4) throw std::invalid_argument("需要公开集 CSV 四列");
    return cells;
}

References readReferences(const fs::path& path,const std::string& bytes) {
    References rows;
    if(path.extension()==".json") {
        auto upstream=Json::parse(bytes);
        const auto& images=upstream.at("per_image");
        if(!images.is_array()) throw std::invalid_argument("公开指标缺少 per_image 数组");
        for(const auto& item:images) {
            auto file=item.at("file").get<std::string>();
            std::replace(file.begin(),file.end(),'\\','/');
            auto at=file.rfind("/test/");
            if(at==std::string::npos) throw std::invalid_argument("上游路径缺少 /test/ 分隔符");
            auto key=file.substr(at+6);
            if(fs::path(key).parent_path().string()!=item.at("type"))
                throw std::invalid_argument("上游子类与路径不一致 "+key);
            auto text=[&](const char* column) {
                const auto& v=item.at(column);
                return v.is_string()?v.get<std::string>():v.dump();
            };
            add(rows,key,text("label"),item.at("score").get<double>(),text("decision"));
        }
    } else {
        std::istringstream input(bytes);
        std::string line;
        std::getline(input,line);
        if(line.compare(0,3,"\xef\xbb\xbf")==0) line.erase(0,3);
        if(columns(line)!=columns(header)) throw std::invalid_argument(std::string("需要表头 ")+header);
        while(std::getline(input,line)) {
            auto fields=columns(line);
            add(rows,fields[0],fields[1],Json::parse(fields[2]).get<double>(),fields[3]);
        }
    }
    if(rows.size()!=publicCount) throw std::invalid_argument("公开螺母完整清单须包含 115 个唯一相对路径");
    return rows;
}

// 只接收图像路径和模型。预测文件封存之后才合并标签、参考分数及参考判定。
Json predict(Reference& model,const fs::path& root,const fs::path& out,const std::vector<std::string>& keys,
             const std::string& run) {
    Json predictions=Json::array();
    for(const auto& key:keys) {
        auto relative="items/"+std::to_string(predictions.size()+1);
        Json record={{"run_id",run},{"image",key},{"directory",relative},{"inference_ms",nullptr}};
        cv::Mat raw;
        Result r;
        auto start=monoUs();
        try {
            auto path=fs::canonical(root/key);
            auto local=path.lexically_relative(root);
            if(local.empty() || *local.begin()=="..") throw std::runtime_error("图像超出 test 目录");
            raw=jobs::load({key,key,path},record);
            auto begin=monoUs();
            auto scores=model.infer(raw);
            record["inference_ms"]=(monoUs()-begin)/1000.;
            r.score=scores.score;
            r.threshold=scores.threshold;
            r.decision=scores.reject?Decision::NG:Decision::OK;
            r.heatmap=std::move(scores.heatmap);
            r.evidence=std::move(scores.evidence);
        } catch(const std::exception& e) {
            r.decision=Decision::Error;
            r.reason=Json::parse(Json(std::string(e.what())).dump(-1,' ',false,Json::error_handler_t::replace)).get<std::string>();
        }
        record["processing_ms"]=(monoUs()-start)/1000.;
        if(!r.heatmap.empty()) {
            cv::Mat u8,color;
            cv::normalize(r.heatmap,u8,0,255,cv::NORM_MINMAX,CV_8U);
            cv::applyColorMap(u8,color,cv::COLORMAP_TURBO);
            cv::resize(color,color,raw.size());
            cv::addWeighted(raw,.50,color,.50,0,r.overlay);
        }
        saveOutputs(out/relative,raw,r,record);
        record["record_sha256"]=fileHash(out/relative/"record.json");
        predictions.push_back(std::move(record));
    }
    return predictions;
}

Json compare(const fs::path& out,const References& refs,const Json& predictions,double threshold) {
    std::string csv="image,label,ref_score,ref_decision,score,score_minus_ref,abs_diff,threshold,"
                    "decision,decision_changed,processing_ms,inference_ms,reason,directory\n";
    std::string source=std::string(header)+"\n";
    Json differences=Json::array();
    Json counts=Json::object();
    for(auto label:{"OK","NG"}) counts[label]={{"OK",0},{"NG",0},{"ERROR",0}};
    double maxError=0,sumError=0;
    size_t scored=0,flips=0;
    for(const auto& prediction:predictions) {
        auto key=prediction.at("image").get<std::string>();
        const auto& ref=refs.at(key);
        std::string verdict=prediction.at("decision");
        auto& cell=counts.at(ref.label).at(verdict);
        cell=cell.get<int>()+1;
        bool valid=verdict!="ERROR";
        bool changed=valid && verdict!=ref.decision;
        auto score=prediction.at("score");
        Json delta=nullptr,absolute=nullptr;
        std::string reason=prediction.at("reason");
        if(valid) {
            double diff=score.get<double>()-ref.score;
            delta=diff;
            absolute=std::abs(diff);
            sumError+=std::abs(diff);
            maxError=std::max(maxError,std::abs(diff));
            ++scored;
            if(changed) {
                ++flips;
                reason=((ref.score>=threshold)==(ref.decision=="NG"))?
                    "预测与参考分数位于阈值两侧":"参考判定与所载阈值不一致，需核对分数精度及版本";
            }
        }
        auto dir=prediction.at("directory").get<std::string>();
        if(!valid || changed || verdict!=ref.label) {
            differences.push_back({{"image",key},{"label",ref.label},{"ref_score",ref.score},
                {"ref_decision",ref.decision},{"decision",verdict},{"score",score},{"threshold",threshold},
                {"score_minus_ref",delta},{"decision_changed",valid?Json(changed):Json(nullptr)},
                {"reason",reason},{"directory",dir},{"record_sha256",prediction.at("record_sha256")}});
        }
        auto number=[](const Json& n){return n.is_number()?n.dump():std::string();};
        std::string line=quotedCsv(key)+","+(ref.label=="OK"?"0":"1")+","+Json(ref.score).dump()+","+ref.decision;
        source+=line+"\n";
        csv+=line+","+number(score)+","+number(delta)+","+number(absolute)+","+Json(threshold).dump()+
             ","+verdict+","+(valid?(changed?"1":"0"):"")+","+number(prediction.at("processing_ms"))+
             ","+number(prediction.at("inference_ms"))+","+quotedCsv(reason)+","+quotedCsv(dir)+"\n";
    }
    writeAtomic(out/"reference.csv",source);
    writeAtomic(out/"results.csv",csv);
    writeAtomic(out/"differences.json",differences.dump(2)+"\n");
    return {{"counts_by_label",counts},{"scored",scored},{"errors",refs.size()-scored},
            {"decision_changes",flips},{"max_abs_error",scored?Json(maxError):Json(nullptr)},
            {"mean_abs_error",scored?Json(sumError/scored):Json(nullptr)},
            {"reference_sha256",sha256(source)},{"results_sha256",sha256(csv)},
            {"differences_sha256",fileHash(out/"differences.json")}};
}
}

int publicBatch(int argc,char** argv) {
    for(int i=1;i<argc;++i) if(std::string(argv[i])=="--help") {
        std::cout<<publicBatchUsage<<'\n';
        return 0;
    }
    Paths paths(argc,argv);
    auto manifest=jobs::bytes(paths.manifest);
    auto refs=readReferences(paths.manifest,manifest);
    std::vector<std::string> keys;
    for(const auto& entry:refs) keys.push_back(entry.first);
    if(!fs::create_directories(paths.out)) throw std::runtime_error("请选用新的公开集输出目录");
    Json run={{"run_id",uid()},{"scope","public_metal_nut"},{"started_ms",utcMs()},
              {"manifest_sha256",sha256(manifest)},{"items",keys.size()},{"complete",false},
              {"comparison",">="},{"status","STARTED"}};
    auto save=[&]{writeAtomic(paths.out/"run.json",run.dump(2)+"\n");};
    save();
    try {
        writeAtomic(paths.out/"input.json",Json(keys).dump(2)+"\n");
        auto weights=paths.model/"model.onnx.data";
        std::error_code ec;
        auto size=fs::file_size(weights,ec);
        run["weight_bytes"]=ec?Json(nullptr):Json(size);
        if(ec || size!=210102276) {
            run["status"]="BLOCKED_WEIGHTS";
            if(!ec && size<=1024 && fs::is_regular_file(weights)) {
                auto pointer=jobs::bytes(weights);
                if(pointer.rfind("version https://git-lfs.github.com/spec/v1",0)==0)
                    run["lfs_pointer"]=pointer;
            }
            throw std::runtime_error("缺少完整的 metal_nut 外部权重");
        }
        run["model_sha256"]=fileHash(paths.model/"manifest.json");
        run["model_manifest"]=readJson(paths.model/"manifest.json");
        Reference model(paths.model);
        const auto threshold=readJson(paths.model/"threshold.json").at("threshold").get<double>();
        run["threshold"]=threshold;
        run["status"]="PREDICTING";
        save();
        auto predictions=predict(model,paths.root,paths.out,keys,run.at("run_id").get<std::string>());
        writeAtomic(paths.out/"predictions.json",predictions.dump(2)+"\n");
        run["predictions_sha256"]=fileHash(paths.out/"predictions.json");
        run["status"]="REPORTING";
        save();
        auto report=compare(paths.out,refs,predictions,threshold);
        run["summary"]=report;
        run["complete"]=report.at("scored")==publicCount;
        run["status"]=run.at("complete")==true?"FINISHED":"IMAGE_ERRORS";
        run["finished_ms"]=utcMs();
        save();
        std::cout<<report.dump()<<'\n';
        return run.at("complete")==true?0:1;
    } catch(const std::exception& e) {
        if(run.at("status")!="BLOCKED_WEIGHTS") run["status"]="FAILED";
        run["complete"]=false;
        run["error"]=e.what();
        run["finished_ms"]=utcMs();
        save();
        throw;
    }
}
}
