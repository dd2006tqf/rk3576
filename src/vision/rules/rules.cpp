#include "vision/rules/rules_detail.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>

namespace iv::rules_detail {
double sensorScale(const Json& binding) {
    const auto& a=binding.at("alignment");
    return a.at("across_flats_px").get<double>()/a.at("reference").at("d0_px").get<double>();
}

cv::Mat textureMask(const Json& bundle) {
    const auto& hole=bundle.at("inner");
    const auto& edge=bundle.at("outer");
    auto ri=hole.at("radius").get<Profile>(), ro=edge.at("radius").get<Profile>();
    auto ti=hole.at("tolerance").get<Profile>(), to=edge.at("tolerance").get<Profile>();
    double guard=bundle.at("parameters").at("edge_guard_px").get<double>();
    for (int i=0;i<rays;++i)
        if (!(ri[i]>0 && ti[i]>=1 && to[i]>=1 && ro[i]<255 &&
              ri[i]+ti[i]+guard<ro[i]-to[i]-guard))
            throw std::runtime_error("Invalid reference radii or empty inspection band");
    cv::Mat mask(512,512,CV_8U,cv::Scalar(0));
    for (int y=0;y<512;++y) for (int x=0;x<512;++x) {
        double r=std::hypot(x-center,y-center);
        int i=(cvRound(std::atan2(y-center,x-center)/step)+rays)%rays;
        if (r>ri[i]+ti[i]+guard && r<ro[i]-to[i]-guard) mask.at<uchar>(y,x)=255;
    }
    return mask;
}

namespace {
using Histogram=std::array<uint64_t,256>;

cv::Mat residual(const cv::Mat& gray,int k) {
    auto kernel=cv::getStructuringElement(cv::MORPH_ELLIPSE,{k,k});
    cv::Mat bright,dark;
    cv::morphologyEx(gray,bright,cv::MORPH_TOPHAT,kernel);
    cv::morphologyEx(gray,dark,cv::MORPH_BLACKHAT,kernel);
    cv::max(bright,dark,bright);
    return bright;
}

cv::Mat smoothed(const cv::Mat& gray) {
    cv::Mat out;
    cv::GaussianBlur(gray,out,{3,3},0);
    return out;
}

void addHistogram(Histogram& hist,const cv::Mat& image,const cv::Mat& mask) {
    for (int y=0;y<image.rows;++y) {
        const auto row=image.ptr<uchar>(y), valid=mask.ptr<uchar>(y);
        for (int x=0;x<image.cols;++x) if (valid[x]) ++hist[row[x]];
    }
}

int candidateLimit(const Histogram& h) {
    uint64_t total=0,cumulative=0;
    for (auto n:h) total+=n;
    if (!total) throw std::runtime_error("No valid fit pixels");
    for (int i=0;i<256;++i) {
        cumulative+=h[i];
        if (cumulative>=total-total/200) return i;
    }
    throw std::runtime_error("Invalid residual histogram");
}

double surface(const cv::Mat& gray,const cv::Mat& visible,const Json& bundle,
               bool line,double k,cv::Mat& heat,Json& evidence) {
    const auto& p=bundle.at("parameters");
    auto name=line ? "scratch" : "dent";
    int kernel=p.at(line ? "scratch_kernel_px" : "dent_kernel_px").get<int>();
    int limit=bundle.at("pixel_threshold").at(name).get<int>();
    const bool local=bundle.at("binding").contains("contour_revision");
    const double scale=local ? sensorScale(bundle.at("binding")) : 0.;
    auto contrast=residual(gray,kernel);
    cv::Mat labels,stats,centroids;
    int n=cv::connectedComponentsWithStats((contrast>limit)&visible,labels,stats,centroids,8);
    double maxScore=0;
    Json regions=Json::array();
    std::vector<std::vector<cv::Point>> points(n);
    for (int y=0;y<labels.rows;++y) {
        const auto row=labels.ptr<int>(y);
        for (int x=0;x<labels.cols;++x) if (row[x]) points[row[x]].emplace_back(x,y);
    }
    for (int i=1;i<n;++i) {
        auto box=cv::minAreaRect(points[i]);
        double span=std::max(box.size.width,box.size.height);
        double width=std::min(box.size.width,box.size.height);
        double aspect=span/std::max(1.,width);
        double boundary=p.at("aspect_ratio").get<double>();
        if (line && (span<p.at("scratch_span_min_px").get<double>() || aspect<boundary)) continue;
        if (!line && (points[i].size()<p.at("dent_area_min_px2").get<double>() || aspect>=boundary)) continue;
        double excess=0;
        for (auto pt:points[i]) excess+=contrast.at<uchar>(pt)-limit;
        excess/=points[i].size();
        // In upscaled crops a one-level quantization step can occupy many
        // connected pixels. Require actual contrast as well as spatial extent.
        if (local && (excess<4. || (line ? span<4*scale : points[i].size()<4*scale*scale))) continue;
        double score=excess*(line ? span : static_cast<double>(points[i].size()));
        for (auto pt:points[i]) heat.at<float>(pt)=std::max(heat.at<float>(pt),static_cast<float>(score));
        Json area={{"score",score},{"mean_excess",excess},{"span_px",span},{"pixel_count",points[i].size()},
                   {"rect",{box.center.x,box.center.y,box.size.width,box.size.height,box.angle}}};
        if (line && k>0) area["scratch_span_mm"]=span/k;
        regions.push_back(std::move(area));
        maxScore=std::max(maxScore,score);
    }
    evidence["regions"]=std::move(regions);
    evidence["pixel_threshold"]=limit;
    return maxScore;
}

// A dark scratch may fall below the segmentation threshold. Close narrow
// breaks only for surface analysis. The actual mask drives chip measurements.
cv::Mat surfaceMask(const cv::Mat& mask,const cv::Mat& texture,const Json& bundle) {
    if (!bundle.at("binding").contains("contour_revision")) return texture & mask;
    const int kernel=bundle.at("parameters").at("dent_kernel_px");
    cv::Mat metal;
    cv::morphologyEx(mask,metal,cv::MORPH_CLOSE,cv::getStructuringElement(cv::MORPH_ELLIPSE,{kernel,kernel}));
    return texture & metal;
}
} // namespace

Json pixelThresholds(const std::vector<FitImage>& fit,const cv::Mat& texture,const Json& bundle) {
    const auto& p=bundle.at("parameters");
    Histogram small{},large{};
    for (const auto& part:fit) {
        auto blurred=smoothed(part.gray);
        cv::Mat visible=surfaceMask(part.mask,texture,bundle);
        addHistogram(small,residual(blurred,p.at("scratch_kernel_px").get<int>()),visible);
        addHistogram(large,residual(blurred,p.at("dent_kernel_px").get<int>()),visible);
    }
    return {{"scratch",candidateLimit(small)},{"dent",candidateLimit(large)}};
}

Scores scorePart(const AlignedPart& part,const Json& bundle,const cv::Mat& templ,const cv::Mat& texture) {
    if (part.bgr.size()!=templ.size() || part.mask.size()!=templ.size() ||
        part.bgr.type()!=CV_8UC3 || part.mask.type()!=CV_8UC1)
        throw std::runtime_error("Invalid aligned rule input");
    bool textureOnly=bundle.at("binding").contains("texture_study");
    cv::Mat visible=surfaceMask(part.mask,texture,bundle);
    if (!cv::countNonZero(visible)) throw NeedsReview("texture_not_visible");
    Scores out;
    out.heatmap=cv::Mat::zeros(templ.size(),CV_32F);
    cv::Mat gray;
    cv::cvtColor(part.bgr,gray,cv::COLOR_BGR2GRAY);
    cv::absdiff(gray,templ,out.difference);

    auto smooth=smoothed(gray);
    double k=0;
    if (part.evidence.contains("px_per_mm_aligned") && part.evidence.at("px_per_mm_aligned").is_number())
        k=part.evidence.at("px_per_mm_aligned").get<double>();
    Json& evidence=out.evidence;
    evidence["comparison"]=">";
    if(textureOnly) evidence["scope"]="common_texture";
    else evidence["ray_step_deg"]=0.5;
    evidence["triggered"]=Json::array();

    // 倒角复核依赖划痕、凹坑两个分数，轮廓通道最后执行。
    int run=bundle.at("parameters").at("min_run").get<int>();
    ChannelScores scores;
    auto& values=scores.values;
    values[0]=surface(smooth,visible,bundle,true,k,out.heatmap,evidence["scratch"]);
    values[1]=surface(smooth,visible,bundle,false,k,out.heatmap,evidence["dent"]);
    if(!textureOnly) scoreEdges(part,gray,bundle,run,k,scores,out);

    const char* units[]={"px*gray","px2*gray","px2"};
    // The summary pair belongs to the channel closest to or beyond its own
    // limit, without dividing by zero or mixing units in the decision.
    double rank=-1;
    for (int i=0;i<(textureOnly?2:3);++i) {
        auto channel=channels[i];
        auto& e=evidence[channel];
        double t=bundle.at("threshold").at(channel).get<double>();
        if(i==2 && scores.localLimit>0) t=scores.localLimit;
        e["score"]=values[i];
        e["threshold"]=t;
        e["unit"]=units[i];
        if (values[i]>t) {
            out.reject=true;
            evidence["triggered"].push_back(channel);
        }
        double r=(values[i]+1)/(t+1);
        if (r>rank) {
            rank=r;
            out.score=values[i];
            out.threshold=t;
            evidence["summary_channel"]=channel;
        }
    }
    return out;
}
} // namespace iv::rules_detail

namespace iv {
Scores Rules::infer(const AlignedPart& part) {
    auto result=rules_detail::scorePart(part,bundle_,template_,texture_);
    result.evidence["rules_hash"]=hash_;
    result.evidence["mask_hash"]=bundle_.at("mask_hash");
    return result;
}
} // namespace iv
