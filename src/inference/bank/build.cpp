#include "inference/bank/bank.hpp"
#include "inference/bank/bank_detail.hpp"
#include "common/files.hpp"
#include "common/sample.hpp"
#include "vision/vision.hpp"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <set>

namespace iv {
using bank_detail::Settings;
using bank_detail::SpatialBank;
namespace {
struct Accepted {
    std::string sample, part;
    cv::Mat bgr;
};

struct TrainingSet {
    std::vector<Accepted> fit, val;
    cv::Mat mask;
    Json summary;
};

struct Target {
    Settings settings;
    fs::path stage;
    SpatialBank bank;
    Json trace;
    Json scores=Json::array();
};

fs::path createStage(const fs::path& dest) {
    auto stage = dest.parent_path() / (dest.filename().string()+".building-"+uid());
    fs::create_directories(stage);
    return stage;
}

void checkDestinations(const Settings& s,const fs::path& quarterDir,const fs::path& farthestDir) {
    const auto& dest = s.directory;
    std::vector<fs::path> paths{fs::weakly_canonical(fs::absolute(dest))};
    for(const auto& dir:{quarterDir,farthestDir}) {
        if(dir.empty()) continue;
        if(s.keep!=100 || fs::exists(dir))
            throw std::invalid_argument("多库构建要求全量配置和新的 25% 库目录");
        auto b=fs::weakly_canonical(fs::absolute(dir));
        for(const auto& a:paths) {
            auto prefix=std::mismatch(a.begin(),a.end(),b.begin(),b.end());
            if(prefix.first==a.end() || prefix.second==b.end())
                throw std::invalid_argument("各特征库必须使用相互独立的目录");
        }
        paths.push_back(b);
    }
    if (fs::exists(dest) && (!fs::is_directory(dest) || !fs::is_empty(dest)))
        throw std::runtime_error("Choose an unused model_dir");
}

TrainingSet prepareSamples(const Json& cfg,const Settings& s,const std::vector<Sample>& samples,
                          const fs::path& stage,const cv::Mat& textureArea) {
    Vision vision(cfg);
    std::vector<Sample> primaries;
    std::set<std::string> parts, ids, hashes;
    for (const auto& a : samples) {
        if (!a.primary || (a.split != "fit" && a.split != "val")) continue;
        if (a.label != "OK" || a.recipe != cfg.at("recipe_id").get<std::string>() ||
            !parts.insert(a.part).second || !ids.insert(a.id).second)
            throw std::runtime_error("Ineligible bank sample " + a.id);
        primaries.push_back(a);
    }
    std::sort(primaries.begin(),primaries.end(),[](auto& a,auto& b){return a.id < b.id;});
    constexpr int canvas=detail::TileLayout::canvas;
    cv::Mat counts = cv::Mat::zeros(canvas,canvas,CV_32S);
    std::vector<Accepted> fit, val;
    Json samplesLog = Json::array();
    int nFit = 0, nVal = 0;
    for (const auto& a : primaries) {
        auto hash = fileHash(a.image);
        if (!hashes.insert(hash).second) throw std::runtime_error("Duplicate bank image " + a.id);
        vision.reset();
        auto observation = vision.observe(cv::imread(a.image.string(),cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION));
        bool training = a.split == "fit";
        training ? ++nFit : ++nVal;
        samplesLog.push_back({{"sample_id",a.id},{"part_id",a.part},{"split",a.split},
            {"image",a.image.string()},{"sha256",hash},{"accepted",bool(observation.part)},
            {"reason",observation.reason}});
        if (!observation.part) continue;
        auto& part = *observation.part;
        if (training) {
            cv::Mat votes;
            part.mask.convertTo(votes,CV_32S,1.0/255);
            counts += votes;
        }
        (training ? fit : val).push_back({a.id,a.part,part.bgr.clone()});
    }
    Json summary = {{"fit",{{"n_total",nFit},{"n_valid",fit.size()}}},
                    {"val",{{"n_total",nVal},{"n_valid",val.size()}}}};
    writeAtomic(stage/"samples.json",Json{{"counts",summary},{"samples",samplesLog}}.dump(2));
    if (int(fit.size()) < s.minFit || int(val.size()) < s.minVal)
        throw std::runtime_error("Insufficient usable parts " + summary.dump() + " in " + stage.string());
    cv::Mat mask = counts > int(fit.size()/2);
    if (s.band) {
        int d = 2*s.band+1;
        cv::dilate(mask,mask,cv::getStructuringElement(cv::MORPH_ELLIPSE,{d,d}));
    }
    if(!textureArea.empty()) {
        if(textureArea.type()!=CV_8UC1 || textureArea.size()!=mask.size() ||
           cv::countNonZero(textureArea & ~mask))
            throw std::invalid_argument("共同端面区域超出重建特征区");
        mask=textureArea;
    }
    return {std::move(fit),std::move(val),std::move(mask),std::move(summary)};
}

void writePackage(Target& item,const Json& summary,const Json& runtime) {
    const auto& dir=item.stage;
    const auto& target=item.bank;
    const auto& list=item.scores;
    writeAtomic(dir/"scores.json",list.dump(2));
    Json threshold=bank_detail::calibrate(item.settings,list,summary);
    writePng(dir/"mask.png",target.mask);
    threshold["scores_hash"]=fileHash(dir/"scores.json");
    threshold["mask_hash"]=fileHash(dir/"mask.png");
    writeAtomic(dir/"threshold.json",threshold.dump(2));
    writeAtomic(dir/"index.json",target.index.dump());
    writeAtomic(dir/"bank.f32",std::string(reinterpret_cast<const char*>(target.rows.data),
                                           target.rows.total()*sizeof(float)));
    Json files;
    for(const auto& path:item.settings.artifacts()) files[path]=fileHash(dir/path);
    Json manifest={{"schema",1},{"binding",item.settings.binding},{"runtime",runtime},
        {"dtype","<f4"},{"rows",target.rows.rows},{"columns",detail::featureWidth},
        {"counts",summary},{"sha256",files}};
    if(!item.trace.is_null()) manifest["selection"]=std::move(item.trace);
    writeAtomic(dir/"manifest.json",manifest.dump(2));
    writeAtomic(dir/"manifest.sha256",fileHash(dir/"manifest.json")+"\n");
}
} // namespace

void buildBank(const Json& cfg,const std::vector<Sample>& samples,const fs::path& quarterDir,
               const cv::Mat& textureArea,const fs::path& farthestDir) {
    if(cfg.contains("texture_study")==textureArea.empty())
        throw std::invalid_argument("特征包与纹理对照区域不匹配");
    Settings s(cfg);
    checkDestinations(s,quarterDir,farthestDir);
    auto stage=createStage(s.directory);
    const auto source = cfg.at("bank").at("features").get<std::string>();
    fs::copy_file(source,stage/s.network);
    auto net = detail::loadFeatures(s.backend,stage/s.network,s.input);
    auto data=prepareSamples(cfg,s,samples,stage,textureArea);
    SpatialBank bank(data.mask,s.layout);
    for(const auto& a:data.fit) {
        bank.rows.push_back(bank.geometry.extract(*net,a.bgr));
        for(size_t i=0;i<bank.geometry.cells.size();++i) {
            const auto& p=bank.geometry.cells[i];
            Json entry={{"source_row",bank.index.size()},{"sample_id",a.sample},
                        {"part_id",a.part},{"x",p.x},{"y",p.y}};
            if(s.layout.tiled()) entry["tile"]=bank.geometry.tileIds[i];
            bank.index.push_back(std::move(entry));
        }
    }
    std::vector<Target> targets;
    Json trace;
    if(s.keep==25) bank=bank.quarter(s,trace);
    targets.push_back({s,stage,std::move(bank),std::move(trace)});
    auto addSample=[&](const fs::path& dir,const char* sampling) {
        if(dir.empty()) return;
        Settings reduced(sampledRecipe(cfg,dir,sampling));
        Json selection;
        auto subset=targets.front().bank.quarter(reduced,selection);
        auto temp=createStage(dir);
        fs::copy_file(stage/s.network,temp/s.network);
        fs::copy_file(stage/"samples.json",temp/"samples.json");
        targets.push_back({std::move(reduced),temp,std::move(subset),std::move(selection)});
    };
    addSample(quarterDir,"stratified");
    addSample(farthestDir,"farthest");
    for(auto& target:targets) target.bank.prepare();
    for (const auto& a : data.val) {
        auto features=targets.front().bank.geometry.extract(*net,a.bgr);
        for(auto& target:targets) {
            auto result=target.bank.search(features);
            Json record={{"sample_id",a.sample},{"part_id",a.part},{"score",result.score}};
            if(s.layout.tiled()) {
                record["tile_peaks"]=result.evidence.at("tile_peaks");
                record["hot_tile"]=result.evidence.at("hot_tile");
            }
            target.scores.push_back(std::move(record));
        }
    }
    for(auto& item:targets) writePackage(item,data.summary,net->info());
    // Only publish by rename. On failure the staging directory retains rejection reasons.
    for(const auto& target:targets) fs::rename(target.stage,target.settings.directory);
}
} // namespace iv
