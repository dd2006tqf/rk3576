#include "vision/recipe.hpp"
#include "common/files.hpp"
#include "common/sample.hpp"
#include "vision/vision.hpp"
#include "vision/rules/rules_detail.hpp"
#include "common/config.hpp"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <set>

namespace iv {
using namespace rules_detail;
namespace {
Json parameters(const Json& cfg) {
    auto p=cfg.at("rules");
    for (auto name: {"scratch_kernel_px","dent_kernel_px"}) {
        auto k=p.at(name).get<int>();
        if (!p.at(name).is_number_integer() || k<3 || k>511 || k%2==0)
            throw std::runtime_error("Rule kernels must be odd and within [3,511]");
    }
    if (!p.at("sixfold").is_boolean() || !p.at("min_run").is_number_integer() ||
        p.at("min_run")<1 || p.at("min_run")>rays || !p.at("edge_guard_px").is_number() ||
        p.at("edge_guard_px")<0 || p.at("edge_guard_px")>=256)
        throw std::runtime_error("Invalid rule contour parameters");
    for (auto key: {"scratch_span_min_px","dent_area_min_px2","aspect_ratio"})
        if (!p.at(key).is_number() || p.at(key)<=0)
            throw std::runtime_error(std::string("Invalid rule parameter ")+key);
    if(p.contains("chip_jitter_px")) {
        const auto& jitter=p.at("chip_jitter_px");
        if(!bench(cfg) || !jitter.is_number() || jitter<0 || jitter>0.5)
            throw std::invalid_argument("轮廓量化余量仅适用于像素试运行且不得超过半个原图像素");
    }
    if(p.contains("notch_gray")) {
        auto gray=p.at("notch_gray");
        if(!bench(cfg) || !gray.is_number_integer() || gray<1 || gray>=cfg.at("alignment").at("segmentation").at("threshold"))
            throw std::invalid_argument("局部缺口检查需要低于定位阈值的灰度");
    }
    return p;
}

template<class T>
double median(std::vector<T>& v) {
    size_t m=v.size()/2;
    std::nth_element(v.begin(),v.begin()+m,v.end());
    double higher=v[m];
    return v.size()%2 ? higher : (higher+*std::max_element(v.begin(),v.begin()+m))*0.5;
}

Json reference(const std::vector<Shape>& fit, bool inner, bool sixfold) {
    Profile radius{},tol{};
    int period=sixfold ? rays/6 : rays;
    for (int i=0;i<period;++i) {
        std::vector<double> raw;
        for (const auto& s:fit)
            for (int j=i;j<rays;j+=period)
                raw.push_back(inner ? s.inner[j] : s.outer[j]);
        double r=median(raw);
        for (auto& x:raw) x=std::abs(x-r);
        double t=std::max(1.,3*1.4826*median(raw));
        for (int j=i;j<rays;j+=period) {
            radius[j]=r;
            tol[j]=t;
        }
    }
    return {{"radius",radius},{"tolerance",tol}};
}

cv::Mat buildTemplate(const std::vector<FitImage>& fit) {
    cv::Mat result(512,512,CV_8U);
    std::vector<uchar> v(fit.size());
    for (int y=0;y<512;++y) for (int x=0;x<512;++x) {
        for (size_t i=0;i<fit.size();++i) v[i]=fit[i].gray.at<uchar>(y,x);
        result.at<uchar>(y,x)=cv::saturate_cast<uchar>(median(v));
    }
    return result;
}

std::string maskHash(const cv::Mat& mask) {
    return sha256(std::string(reinterpret_cast<const char*>(mask.data),mask.total()));
}

void fitProfiles(Json& bundle,const std::vector<Shape>& shapes,bool symmetric,bool local) {
    if (!local) {
        bundle["inner"]=reference(shapes,true,symmetric);
        bundle["outer"]=reference(shapes,false,symmetric);
    } else {
        // A common annulus estimates usable metal across rotations. The
        // current binary part mask still excludes background and the bore.
        for (bool inner:{true,false}) {
            std::vector<double> limits;
            for (const auto& shape:shapes)
                limits.push_back(quantile(inner?shape.inner:shape.outer,inner?9*rays/10:rays/10));
            Profile radialLimit,guard;
            radialLimit.fill(median(limits));
            guard.fill(1.);
            bundle[inner?"inner":"outer"]={{"radius",radialLimit},{"tolerance",guard}};
        }
    }
}

Json updateThresholds(const std::string& id,const Scores& result,Json& bundle,bool local) {
    const auto& p=bundle.at("parameters");
    Json raw={{"sample",id}};
    for (auto name:channels) {
        if(!bundle.at("threshold").contains(name)) continue;
        double v=result.evidence.at(name).at("score").get<double>();
        auto& t=bundle["threshold"][name];
        const auto& channel=result.evidence.at(name);
        if(channel.contains("local_limit") && channel.at("local_score")>channel.at("local_limit"))
            throw std::runtime_error("良品样本触发局部缺口检查，请核对成像条件");
        raw[name]=v;
        if(local && std::string(name)=="chip" && p.contains("chip_jitter_px")) {
            // On a binary camera grid the edge is quantized to a
            // pixel. Bound its area uncertainty by the length of
            // the validation arc times at most half a raw pixel.
            // Freeze this once, never adapt it to the test piece.
            double arc=0;
            for(const auto& region:result.evidence.at(name).at("regions")) {
                if(region.at("score")!=v) continue;
                for(const auto& pair:region.at("radii_px")) arc+=pair.at(0).get<double>()*step;
                break;
            }
            const double margin=p.at("chip_jitter_px").get<double>()*
                                sensorScale(bundle.at("binding"))*arc;
            raw["chip_jitter_allowance_px2"]=margin;
            v+=margin;
        }
        t=std::max(t.get<double>(),v);
    }
    return raw;
}

void publish(const fs::path& dir,Json bundle,const cv::Mat& templ,const cv::Mat& texture) {
    if (fs::exists(dir)) throw std::runtime_error("Use a new rules directory for each version");
    fs::path stage=dir.string()+".pending-"+uid();
    fs::create_directories(stage);
    try {
        writePng(stage/"template.png",templ);
        writePng(stage/"texture.png",texture);
        bundle["template_sha256"]=fileHash(stage/"template.png");
        bundle["texture_sha256"]=fileHash(stage/"texture.png");
        bundle["mask_hash"]=maskHash(texture);
        writeAtomic(stage/"rules.json",bundle.dump(2)+"\n");
        writeAtomic(stage/"rules.sha256",fileHash(stage/"rules.json"));
        fs::rename(stage,dir);
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(stage,ignored);
        throw;
    }
}
} // namespace

void buildRules(const Json& cfg,const std::vector<Sample>& samples,const cv::Mat& textureArea) {
    const bool textureOnly=cfg.contains("texture_study");
    if(textureOnly==textureArea.empty()) throw std::invalid_argument("规则包与纹理对照区域不匹配");
    if(cfg.contains("bench_specs")) throw std::invalid_argument("请分别为每种规格建包，再组合已校验的模板");
    Vision vision(cfg);
    auto p=parameters(cfg);
    std::vector<FitImage> fit;
    std::vector<Shape> shapes;
    std::set<std::string> parts;
    Json inputs=Json::array(), scores=Json::array();
    Json bundle={{"method","rules-v1"},{"comparison",">"},{"binding",visionBinding(cfg)},
                 {"parameters",p},{"backend","opencv-cpu"},{"threshold",{{"scratch",0},{"dent",0},{"chip",0}}}};
    const bool local=bundle.at("binding").contains("contour_revision");
    if(textureOnly) bundle["threshold"].erase("chip");
    else if(local) {
        const auto scale=sensorScale(bundle.at("binding"));
        bundle["threshold"]["chip"]=4*scale*scale;
    }
    cv::Mat templ,texture;
    for (std::string split:{"fit","val"}) {
        size_t count=0;
        for (const auto& s:samples) {
            if (s.split!=split || !s.primary || s.label!="OK") continue;
            if (s.recipe!=cfg.at("recipe_id") || !parts.insert(s.part).second)
                throw std::runtime_error("Mismatched recipe or duplicate rule part "+s.part);
            ++count;
            Json record={{"sample",s.id},{"part",s.part},{"split",split},{"sha256",fileHash(s.image)}};
            vision.reset();
            auto image=cv::imread(s.image.string(),cv::IMREAD_COLOR | cv::IMREAD_IGNORE_ORIENTATION);
            auto obs=vision.observe(image);
            try {
                if (!obs.good) throw NeedsReview(obs.reason);
                const auto& part=obs.part.value();
                if (split=="fit") {
                    auto shape=measure(part.mask);
                    cv::Mat gray;
                    cv::cvtColor(part.bgr,gray,cv::COLOR_BGR2GRAY);
                    shapes.push_back(shape);
                    fit.push_back({gray,part.mask});
                } else {
                    auto result=scorePart(part,bundle,templ,texture);
                    scores.push_back(updateThresholds(s.id,result,bundle,local));
                }
                record["valid"]=true;
            } catch (const NeedsReview& review) {
                record["valid"]=false;
                record["reason"]=review.what();
            }
            inputs.push_back(std::move(record));
        }
        size_t valid=split=="fit" ? fit.size() : scores.size();
        bundle[split]={{"n_total",count},{"n_valid",valid}};
        if (!valid) throw std::runtime_error("No valid primary OK images in "+split+" for rule package");
        if (split=="val") break;
        bool symmetric=p.at("sixfold").get<bool>();
        fitProfiles(bundle,shapes,symmetric,local);
        texture=textureMask(bundle);
        if(textureOnly) {
            if(textureArea.type()!=CV_8UC1 || textureArea.size()!=texture.size() ||
               maskHash(textureArea)!=cfg.at("texture_study").at("pixels_sha256") ||
               cv::countNonZero(textureArea & ~texture))
                throw std::runtime_error("冻结的共同端面区域与重建的纹理区域不相容");
            texture=textureArea;
        }
        templ=buildTemplate(fit);
        bundle["pixel_threshold"]=pixelThresholds(fit,texture,bundle);
    }
    bundle["scores_hash"]=sha256(scores.dump());
    bundle["scores"]=std::move(scores);
    bundle["data_hash"]=sha256(inputs.dump());
    bundle["inputs"]=std::move(inputs);
    publish(cfg.at("rules_dir").get<std::string>(),std::move(bundle),templ,texture);
}

Rules::Rules(const Json& cfg) {
    fs::path dir=cfg.at("rules_dir").get<std::string>();
    hash_=fileHash(dir/"rules.json");
    if (sha256(hash_)!=fileHash(dir/"rules.sha256") ||
        (cfg.contains("rules_sha256") && !cfg.at("rules_sha256").is_null() && hash_!=cfg.at("rules_sha256")))
        throw std::runtime_error("Rule package checksum mismatch");
    bundle_=readJson(dir/"rules.json");
    if (bundle_.at("method")!="rules-v1" || bundle_.at("comparison")!=">" ||
        bundle_.at("binding")!=visionBinding(cfg) || bundle_.at("parameters")!=parameters(cfg) ||
        bundle_.at("template_sha256")!=fileHash(dir/"template.png") ||
        bundle_.at("texture_sha256")!=fileHash(dir/"texture.png") ||
        bundle_.at("scores_hash")!=sha256(bundle_.at("scores").dump()) ||
        bundle_.at("data_hash")!=sha256(bundle_.at("inputs").dump()))
        throw std::runtime_error("Rule package incompatible with recipe or damaged");
    if(cfg.contains("texture_study") && (bundle_.at("threshold").contains("chip") ||
       cfg.at("texture_study").at("pixels_sha256")!=bundle_.at("mask_hash")))
        throw std::runtime_error("纹理规则包包含轮廓通道或覆盖区不符");
    for (auto name:channels) {
        if(cfg.contains("texture_study") && std::string(name)=="chip") continue;
        auto& limit=bundle_.at("threshold").at(name);
        if (!limit.is_number() || limit<0) throw std::runtime_error("Invalid rule limit");
    }
    for (auto name: {"scratch","dent"}) {
        auto& limit=bundle_.at("pixel_threshold").at(name);
        if (!limit.is_number_integer() || limit<0 || limit>255) throw std::runtime_error("Invalid residual limit");
    }
    template_=cv::imread((dir/"template.png").string(),cv::IMREAD_UNCHANGED);
    texture_=cv::imread((dir/"texture.png").string(),cv::IMREAD_UNCHANGED);
    if (template_.type()!=CV_8UC1 || texture_.type()!=CV_8UC1 ||
        template_.size()!=cv::Size(512,512) || texture_.size()!=template_.size() ||
        maskHash(texture_)!=bundle_.at("mask_hash"))
        throw std::runtime_error("Invalid rule template or texture mask");
}
} // namespace iv
