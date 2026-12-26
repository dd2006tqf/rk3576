#include "vision/recipe.hpp"
#include "inference/bank/bank.hpp"
#include "vision/rules/rules.hpp"
#include "common/files.hpp"
#include "inspection/engine/engine.hpp"
#include "inspection/cycle/cycle.hpp"
#include "vision/detection/pose.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>

namespace iv {
namespace {
double elapsed(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}

void requireScores(const Scores& s) {
    if(!std::isfinite(s.score) || !std::isfinite(s.threshold) || s.score<0 || s.threshold<0 ||
       s.heatmap.type()!=CV_32FC1 || s.heatmap.size()!=cv::Size(512,512) ||
       !cv::checkRange(s.heatmap,true,nullptr,0))
        throw std::runtime_error("检测分数或热图无效");
}
cv::Mat scaled(const cv::Mat& m) {
    double hi=0;
    cv::minMaxLoc(m,nullptr,&hi);
    cv::Mat out;
    m.convertTo(out,CV_32F,hi>0?1/hi:0);
    return out;
}

Result locate(const Vision& vision,const cv::Mat& image,const Observation& ob,bool benchSpecs=false) {
    Result r;
    r.evidence["quality"]=ob.quality;
    if(!ob.single || !ob.good || !ob.part) {
        r.decision=Decision::Review;
        r.reason=ob.reason.empty()?"单件图像质量未达标":ob.reason;
    } else if(ob.quality.contains("through_notch") || ob.part->evidence.contains("through_notch")) {
        // An open bore has no closed-hole pose. Never send one-sided or
        // inconsistent evidence through the normal, OK-capable rules.
        const auto& e=ob.part->evidence;
        if(!benchSpecs || !ob.present || ob.empty || !ob.quality.contains("through_notch") ||
           !e.contains("through_notch") || e.at("through_notch")!=ob.quality.at("through_notch") ||
           !e.contains("spec_id") || e.at("spec_id")!="large" ||
           !ob.quality.contains("spec_id") || ob.quality.at("spec_id")!="large") {
            r.decision=Decision::Review;
            r.reason="贯通缺口与锁帧证据不符，请复核";
        } else r.aligned=ob.part->bgr;
    } else {
        r.aligned=ob.part->bgr;
        r.pose=drawPose(image,vision,*ob.part);
    }
    return r;
}

// The bench detector verifies a continuous gap from the bore to the outside.
// The two raw points span its length, not its transverse opening width.
void inspectThroughNotch(Result& r,const cv::Mat& image,const AlignedPart& part,const std::string& hash) {
    auto invalid=[] { return NeedsReview("贯通缺口证据不完整，请复核"); };
    const auto& notch=part.evidence.at("through_notch");
    const auto& mask=part.mask;
    if(image.type()!=CV_8UC3 || mask.type()!=CV_8UC1 || mask.size()!=cv::Size(512,512) ||
       mask.at<uchar>(256,256) || !cv::countNonZero(mask)) throw invalid();
    cv::Mat connected=mask.clone();
    cv::Rect bore;
    cv::floodFill(connected,{256,256},cv::Scalar(128),&bore);
    if(bore.x>0 && bore.y>0 && bore.br().x<mask.cols && bore.br().y<mask.rows)
        throw NeedsReview("锁帧内孔未连通外缘，请复核");
    auto number=[&](const Json& value) {
        if(!value.is_number() || !std::isfinite(value.get<double>())) throw invalid();
        return value.get<double>();
    };
    for(const auto key:{"angle_deg","width_deg","opening_px","start_px","end_px"})
        if(!notch.contains(key)) throw invalid();
    auto point=[&](const Json& value) {
        if(!value.is_array() || value.size()!=2) throw invalid();
        const cv::Point2d p(number(value[0]),number(value[1]));
        if(p.x<0 || p.y<0 || p.x>image.cols-1 || p.y>image.rows-1) throw invalid();
        return p;
    };
    const double angle=number(notch.at("angle_deg")),width=number(notch.at("width_deg"));
    const double opening=number(notch.at("opening_px"));
    const auto start=point(notch.at("start_px")),end=point(notch.at("end_px"));
    if(angle<0 || angle>=360 || width<4 || width>45 || opening<=0 ||
       opening>std::hypot(image.cols,image.rows) || cv::norm(end-start)<1) throw invalid();

    r.overlay=image.clone();
    const cv::Scalar pink(210,60,250),black(0,0,0);
    cv::line(r.overlay,start,end,black,4,cv::LINE_AA);
    cv::line(r.overlay,start,end,pink,2,cv::LINE_AA);
    for(const auto& p:{start,end}) cv::circle(r.overlay,p,4,pink,2,cv::LINE_AA);
    const cv::Point label(std::clamp(cvRound(end.x)+8,0,std::max(0,image.cols-32)),
                          std::clamp(cvRound(end.y)-6,18,std::max(18,image.rows-4)));
    cv::putText(r.overlay,"C1",label,cv::FONT_HERSHEY_SIMPLEX,.65,black,4,cv::LINE_AA);
    cv::putText(r.overlay,"C1",label,cv::FONT_HERSHEY_SIMPLEX,.65,pink,2,cv::LINE_AA);
    Json defect={{"id","C1"},{"channel","chip"},{"side","through"},{"opening_width_px",opening},
                 {"angle_deg",angle},{"width_deg",width},{"start_px",notch.at("start_px")},
                 {"end_px",notch.at("end_px")}};
    r.evidence["rules"]={{"rules_hash",hash},{"triggered",Json::array({"chip"})},
                         {"chip",{{"method","through_notch"}}},{"defects",Json::array({defect})}};
    r.reason="贯通缺口，内孔与外缘相连";
    r.decision=Decision::NG;
}

// 判定使用各自冻结的分数和阈值，只有叠图按通道归一化。
void decide(Result& r,const Vision& vision,const cv::Mat& image,const AlignedPart& part,
            const Scores* rules,const Scores* bank) {
    auto decisionStart=Clock::now();
    cv::Mat display;
    if(rules) {
        r.difference=rules->difference;
        r.heatmap=rules->heatmap;
        display=scaled(rules->heatmap);
        r.evidence["rules"]=rules->evidence;
        for(auto& c:rules->evidence.at("triggered")) {
            if(!r.reason.empty()) r.reason+="、";
            r.reason+=c=="scratch"?"疑似划痕":c=="dent"?"疑似磕碰":"疑似缺口";
        }
    }
    if(bank) {
        r.score=bank->score;
        r.threshold=bank->threshold;
        if(rules) r.rulesHeatmap=r.heatmap;
        r.heatmap=bank->heatmap;
        auto& e=r.evidence["bank"]=bank->evidence;
        e["score"]=bank->score;
        e["threshold"]=bank->threshold;
        if(bank->reject) {
            if(!r.reason.empty()) r.reason+="、";
            r.reason+="疑似表面异常（特征距离超限）";
        }
        auto heat=scaled(bank->heatmap);
        if(display.empty()) display=heat;
        else cv::max(display,heat,display);
    }
    auto projected=vision.project(part,display);
    cv::Mat u8,color,blend;
    projected.convertTo(u8,CV_8U,255);
    cv::applyColorMap(u8,color,cv::COLORMAP_TURBO);
    cv::addWeighted(image,0.47,color,0.53,0,blend);
    r.overlay=image.clone();
    blend.copyTo(r.overlay,u8>30);
    bool ng=(rules&&rules->reject)||(bank&&bank->reject);
    r.decision=ng?Decision::NG:Decision::OK;
    if(!ng) r.reason="已启用的检查项均未超限";
    markDefects(r,vision,part);
    r.evidence["decision_ms"]=elapsed(decisionStart);
}

Scores ruleScores(Rules& rules,const AlignedPart& part) {
    auto start=Clock::now();
    auto s=rules.infer(part);
    s.evidence["compute_ms"]=elapsed(start);
    return s;
}

struct Branch {
    Scores scores;
    Decision failure=Decision::None;
    std::string reason;
    template<class F> void compute(F infer) {
        try {
            scores=infer();
            requireScores(scores);
        } catch(const NeedsReview& e) {
            failure=Decision::Review;
            reason=e.what();
        } catch(const std::exception& e) {
            failure=Decision::Error;
            reason=e.what();
        }
    }
};
} // namespace

Engine::~Engine()=default;
Engine::Engine(Engine&&)=default;
Engine& Engine::operator=(Engine&&)=default;

Engine::Engine(const Json& cfg,const fs::path& quarterDir,const fs::path& farthestDir):vision_(cfg) {
    auto mode=cfg.at("mode").get<std::string>();
    if(cfg.contains("bench_specs")) {
        Json version={{"vision",visionBinding(cfg)},{"specifications",cfg.at("bench_specs")}};
        for(const auto& spec:cfg.at("bench_specs")) {
            auto id=spec.at("id").get<std::string>();
            auto rule=std::make_unique<Rules>(specRecipe(cfg,spec));
            version["packages"][id]=rule->hash();
            specRules_.emplace(id,std::move(rule));
        }
        hash_=sha256(version.dump());
        return;
    }
    if(mode=="rules" || mode=="fusion") rules_=std::make_unique<Rules>(cfg);
    if(mode=="bank" || mode=="fusion") bank_=std::make_unique<Bank>(cfg);
    if(!bank_&&!rules_) throw std::invalid_argument("当前模式禁止检测");
    auto package=[&](const Rules* rules,const Bank* bank) {
        Json versions={{"imaging",visionBinding(cfg)},{"mode",rules?(bank?"fusion":"rules"):"bank"}};
        if(rules) versions["rules"]=rules->hash();
        if(bank) versions["bank"]=bank->hash();
        return sha256(versions.dump());
    };
    hash_=package(rules_.get(),bank_.get());
    if(mode=="fusion" && bank_->keepPercent()==100) {
        packages_={{"A",package(rules_.get(),nullptr)},{"B",package(nullptr,bank_.get())},{"C",hash_}};
    }
    auto attach=[&](const fs::path& dir,const char* sampling,const char* key,std::unique_ptr<Bank>& target) {
        if(dir.empty()) return;
        candidatePackages();
        target=std::make_unique<Bank>(sampledRecipe(cfg,dir,sampling),*bank_);
        packages_[key]=package(nullptr,target.get());
    };
    attach(quarterDir,"stratified","D",quarter_);
    attach(farthestDir,"farthest","E",farthest_);
}

bool Engine::confirmLockedNotch(const cv::Mat& locked,const cv::Mat& current,const Observation& failed,
                                const PartSignature& signature,Json& evidence) const {
    if(signature.spec!="large" || signature.angle<0 || !signature.center ||
       !failed.present || failed.single || failed.empty || failed.good || failed.part ||
       (failed.reason!="occlusion" && failed.reason!="unexpected_outline" && failed.reason!="no_central_hole"))
        return false;
    const auto q=vision_.recheckNotch(locked,current,evidence);
    if(!q) return false;
    const PartSignature match(*q);
    if(!match.center || !signature.matches(match)) return false;
    const double shift=cv::norm(*match.center-*signature.center);
    evidence["center_shift_px"]=shift;
    return shift<=4.;
}

Result Engine::inspect(const cv::Mat& image,const Observation& ob) {
    auto start=Clock::now();
    auto r=locate(vision_,image,ob,!specRules_.empty());
    r.evidence["package"]=hash_;
    if(r.decision!=Decision::None) return r;
    const auto& part=*ob.part;
    auto* rule=rules_.get();
    if(!specRules_.empty()) {
        // Use the locked frame, never the most recent preview.
        const auto id=ob.quality.value("spec_id","");
        const auto match=specRules_.find(id);
        if(match==specRules_.end() || part.evidence.value("spec_id","")!=id) {
            r.decision=Decision::Review;
            r.reason="spec_unverified";
            return r;
        }
        rule=match->second.get();
        r.evidence["spec_id"]=id;
        r.evidence["spec_rules_hash"]=rule->hash();
    }
    try {
        if(ob.quality.contains("through_notch")) {
            inspectThroughNotch(r,image,part,rule->hash());
            r.evidence["inspection_ms"]=elapsed(start);
            return r;
        }
        Scores a,b;
        if(rule) {a=ruleScores(*rule,part);requireScores(a);}
        if(bank_) {
            try { b=bank_->infer(part);requireScores(b); }
            catch(const NeedsReview&) {throw;}
            catch(const std::exception& e) {throw BackendFailure(e.what());}
        }
        decide(r,vision_,image,part,rule?&a:nullptr,bank_?&b:nullptr);
    } catch(const NeedsReview& e) {
        r.reason=e.what();
        r.decision=Decision::Review;
    }
    r.evidence["inspection_ms"]=elapsed(start);
    return r;
}

// A single-frame replay can reproduce the second contour fit. The live
// station must also verify the other two frames from this same X1 lock.
// This step can only veto an OK, never override NG or a quality review.
void Engine::confirmRim(Result& r,const std::vector<AlignedPart>& previous) {
    if(r.decision!=Decision::OK || r.evidence.value("spec_id","")!="large" ||
       !r.evidence.at("rules").at("chip").contains("bevel_check")) return;
    const auto start=Clock::now();
    const auto& locked=r.evidence.at("quality");
    const auto& check=r.evidence.at("rules").at("chip").at("bevel_check");
    auto centerOf=[](const Json& data) {
        const auto& c=data.at("center_px");
        return cv::Point2d(c.at(0).get<double>(),c.at(1).get<double>());
    };
    // A hexagon has six equivalent poses, but the suspect arc is unique.
    // Undo the actual alignment rotation before comparing its direction.
    auto direction=[](const Json& check,const Json& q) {
        const auto& arc=check.at("original_region");
        const double mid=arc.at("start_index").get<int>()+.5*(arc.at("samples").get<int>()-1);
        return mid*.5+q.at("theta_deg").get<double>();
    };
    auto& samples=r.evidence["rim_confirmation"]["previous"]=Json::array();
    bool verified=previous.size()==2;
    for(const auto& part:previous) {
        const auto& q=part.evidence;
        auto& sample=samples.emplace_back(Json{{"frame_id",q.at("frame_id")}});
        const double shift=cv::norm(centerOf(q)-centerOf(locked));
        const double rotation=std::abs(std::remainder(q.at("theta_deg").get<double>()-
                                                     locked.at("theta_deg").get<double>(),60.));
        sample["shift_px"]=shift;
        sample["rotation_deg"]=rotation;
        if(q.value("spec_id","")!="large" || q.contains("through_notch") || shift>4 || rotation>4) {
            verified=false;
            sample["status"]="pose_changed";
            continue;
        }
        try {
            const auto s=specRules_.at("large")->infer(part);
            requireScores(s);
            const auto& chip=s.evidence.at("chip");
            sample["profile_score"]=chip.at("profile_score");
            sample["local_score"]=chip.at("local_score");
            sample["rechecked"]=chip.contains("bevel_check");
            sample["triggered"]=s.evidence.at("triggered");
            if(chip.contains("bevel_check")) {
                const auto& other=chip.at("bevel_check");
                const double diff=std::abs(std::remainder(direction(other,q)-direction(check,locked),360.));
                sample["arc_shift_deg"]=diff;
                sample["side"]=other.at("side");
                sample["second_score"]=other.at("score");
                if(other.at("side")!=check.at("side") || diff>8.) verified=false;
            }
            if(s.reject) verified=false;
        } catch(const NeedsReview& e) {
            sample["status"]=e.what();
            verified=false;
        }
    }
    r.evidence["rim_confirmation"]["verified"]=verified;
    r.evidence["rim_confirmation"]["compute_ms"]=elapsed(start);
    if(!verified) {
        r.evidence["vision_decision"]={{"result",name(r.decision)},{"reason",r.reason}};
        r.decision=Decision::Review;
        r.reason="孔边或外沿复核未通过，请人工复核";
    }
}

const std::map<std::string,std::string>& Engine::candidatePackages() const {
    if(packages_.empty()) throw std::invalid_argument("配对推理要求 fusion 配方和 100% 全量库");
    return packages_;
}

std::map<std::string,Result> Engine::inspectCandidates(const cv::Mat& image,const Observation& ob) {
    const auto& packages=candidatePackages();
    const auto common=locate(vision_,image,ob);
    std::map<std::string,Result> results;
    for(auto& [key,hash]:packages) {
        auto& r=results[key]=common;
        r.evidence["package"]=hash;
    }
    if(common.decision!=Decision::None) return results;
    const auto& part=*ob.part;
    Branch a,b,d,e;
    a.compute([&]{return ruleScores(*rules_,part);});
    try {
        const auto query=bank_->extract(part);
        b.compute([&]{return bank_->search(query);});
        if(quarter_) d.compute([&]{return quarter_->search(query);});
        if(farthest_) e.compute([&]{return farthest_->search(query);});
    } catch(const std::exception& error) {
        b.failure=d.failure=e.failure=Decision::Error;
        b.reason=d.reason=e.reason=error.what();
    }

    // C 复用 A、B 的数值。某路失败不能放行 C，也不丢弃其他可用路线。
    auto finish=[&](const char* key,const Branch* rule,const Branch* feature) {
        auto& r=results.at(key);
        for(auto channel:{rule,feature}) {
            if(!channel || channel->failure==Decision::None) continue;
            if(r.decision==Decision::None || channel->failure==Decision::Error) r.decision=channel->failure;
            if(!r.reason.empty()) r.reason+="、";
            r.reason+=channel->reason;
        }
        if(r.decision!=Decision::None) return;
        auto start=Clock::now();
        try {
            decide(r,vision_,image,part,rule?&rule->scores:nullptr,feature?&feature->scores:nullptr);
            r.evidence["render_ms"]=elapsed(start);
        } catch(const std::exception& e) {
            r.decision=Decision::Error;
            r.reason=e.what();
            r.overlay.release();
        }
    };
    finish("A",&a,nullptr);
    finish("B",nullptr,&b);
    finish("C",&a,&b);
    if(quarter_) finish("D",nullptr,&d);
    if(farthest_) finish("E",nullptr,&e);
    return results;
}
}
