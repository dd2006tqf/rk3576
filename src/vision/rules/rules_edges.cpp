#include "vision/rules/rules_detail.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>

namespace iv::rules_detail {
Shape measure(const cv::Mat& mask) {
    // The extra black frame joins background components along all four sides.
    cv::Mat regions;
    cv::copyMakeBorder(mask,regions,1,1,1,1,cv::BORDER_CONSTANT,cv::Scalar(0));
    cv::floodFill(regions,{0,0},cv::Scalar(1));
    if (regions.at<uchar>(257,257)!=0) throw NeedsReview("open_or_missing_hole");
    cv::floodFill(regions,{257,257},cv::Scalar(2));
    Shape shape{};
    for (int i=0;i<rays;++i) {
        double x=std::cos(step*i),y=std::sin(step*i);
        auto label=[&](double r) {
            return regions.at<uchar>(1+cvRound(center+y*r),1+cvRound(center+x*r));
        };
        double inner=0,outer=255;
        while (inner<255 && label(inner)==2) inner+=0.5;
        while (outer>inner && label(outer)==1) outer-=0.5;
        if (outer<=inner || outer==255 || inner<=0) throw NeedsReview("boundary_not_visible");
        shape.inner[i]=inner;
        shape.outer[i]=outer;
    }
    return shape;
}

// Work in aligned pixels, but express sampling noise in sensor pixels.
double quantile(Profile values,int index) {
    std::nth_element(values.begin(),values.begin()+index,values.end());
    return values[index];
}

namespace {
cv::Point radial(int i, double r) {
    return {cvRound(center+r*std::cos(i*step)),cvRound(center+r*std::sin(i*step))};
}

Shape localReference(const cv::Mat& mask,const Shape& measured) {
    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(mask,contours,cv::RETR_EXTERNAL,cv::CHAIN_APPROX_SIMPLE);
    for (const auto& contour:contours) {
        if (cv::pointPolygonTest(contour,{255.5f,255.5f},false)<0) continue;
        std::vector<cv::Point> hull;
        cv::convexHull(contour,hull);
        cv::Mat filled=cv::Mat::zeros(mask.size(),CV_8U);
        cv::fillConvexPoly(filled,hull,cv::Scalar(255));
        Shape expected{};
        // Reflections and a displaced bore should not act as angular landmarks.
        expected.inner.fill(quantile(measured.inner,9*rays/10));
        for (int i=0;i<rays;++i) {
            double r=measured.outer[i];
            while (r<254.5 && filled.at<uchar>(radial(i,r+.5))) r+=.5;
            expected.outer[i]=r;
        }
        // A flat cut can be convex too. Compare homologous directions at
        // 60-degree intervals. Allow perspective and chamfer variation before
        // applying the sensor-pixel tolerance used by the chip integrator.
        for (int i=0;i<rays/6;++i) {
            std::array<double,6> r;
            for (int j=0;j<6;++j) r[j]=expected.outer[i+j*rays/6];
            std::sort(r.begin(),r.end());
            const double lowerBound=(r[2]+r[3])*.5*.95;
            for (int j=0;j<6;++j) {
                auto& edge=expected.outer[i+j*rays/6];
                edge=std::max(edge,lowerBound);
            }
        }
        return expected;
    }
    throw NeedsReview("boundary_not_visible");
}

double chips(const Profile& measured,const Profile& radius,const Profile& tol,bool inner,int minRun,
             double k,cv::Mat& heat,Json& regions) {
    auto loss=[&](int i) { return (radius[i]-measured[i])*(inner ? -1 : 1); };
    auto exceeds=[&](int i) { return loss(i)>tol[i]; };
    // Begin just after any non-exceedance, preserving runs across 359.5° -> 0°.
    int start=0;
    while (start<rays && exceeds(start)) ++start;
    start=start==rays ? 0 : start+1;
    double best=0;
    for (int j=start;j<start+rays;) {
        if (!exceeds(j%rays)) { ++j; continue; }
        int begin=j;
        double depth=0,area=0,score=0;
        while (j<start+rays && exceeds(j%rays)) {
            int i=j++%rays;
            depth=std::max(depth,loss(i));
            area+=std::abs(radius[i]*radius[i]-measured[i]*measured[i])*step/2;
            score+=(loss(i)-tol[i])*radius[i]*step;
        }
        if (j-begin<minRun) continue;
        Json segment={{"side",inner ? "inner" : "outer"},{"start_index",begin%rays},
                      {"samples",j-begin},{"depth_px",depth},{"area_px2",area},{"score",score}};
        // 两端取超差与正常射线之间的半步参考点。弦长只估计可见超差段的开口。
        if(j-begin<rays) {
            auto endpoint=[&](int boundary) {
                const double a=(boundary-.5)*step;
                const double r=(radius[(boundary+rays-1)%rays]+radius[boundary%rays])/2.;
                return cv::Point2d(center+r*std::cos(a),center+r*std::sin(a));
            };
            const auto left=endpoint(begin),right=endpoint(j);
            const double width=cv::norm(right-left);
            segment["opening_endpoints_px"]={{left.x,left.y},{right.x,right.y}};
            segment["opening_width_px"]=width;
            if(k>0) segment["chip_opening_mm"]=width/k;
        }
        if (k>0) {
            segment["chip_depth_mm"]=depth/k;
            segment["chip_area_mm2"]=area/(k*k);
            segment["chip_score_mm2"]=score/(k*k);
        }
        regions.push_back(std::move(segment));
        for (int n=begin;n<j;++n) {
            int i=n%rays;
            regions.back()["radii_px"].push_back({radius[i],measured[i]});
            cv::line(heat,radial(i,radius[i]),radial(i,measured[i]),cv::Scalar(score),2);
        }
        best=std::max(best,score);
    }
    return best;
}

// A wide chamfer can dominate the full-profile score. Also check narrow
// losses against both shoulders at a lower threshold, so metallic bevels
// stay connected. Keep only the component overlapping the located face.
cv::Mat faceAt(const cv::Mat& gray,const cv::Mat& metal,int threshold) {
    cv::Mat labels;
    int n=cv::connectedComponents(gray>threshold,labels);
    std::vector<int> overlap(n);
    for(int y=0;y<labels.rows;++y) {
        auto lab=labels.ptr<int>(y);
        auto m=metal.ptr<uchar>(y);
        for(int x=0;x<labels.cols;++x)
            if(m[x] && lab[x]) ++overlap[lab[x]];
    }
    auto best=std::max_element(overlap.begin(),overlap.end());
    if(*best*2<cv::countNonZero(metal)) throw NeedsReview("boundary_not_visible");
    return labels==int(best-overlap.begin());
}

Profile shoulders(const Profile& radius,bool inner,double scale) {
    // Compare both shoulders ~13 sensor pixels away along the boundary.
    const int offset=std::clamp(cvRound(13*scale/(step*quantile(radius,rays/2))),1,rays/6);
    Profile ref;
    for(int i=0;i<rays;++i) {
        auto a=radius[(i+rays-offset)%rays],b=radius[(i+offset)%rays];
        ref[i]=inner?std::max(a,b):std::min(a,b);
    }
    return ref;
}

void followDarkRecesses(Shape& shape,const cv::Mat& gray,int threshold,double scale) {
    // A specular thread can split a dark recess from the main bore.
    // Follow sustained dark runs within the inner half of the face, even
    // when separated from the bore by a thin reflective ridge.
    const double mid=(quantile(shape.inner,rays/2)+quantile(shape.outer,rays/2))/2.;
    for(int i=0;i<rays;++i) {
        int dark=0;
        for(double r=shape.inner[i];r<mid;r+=.5) {
            dark=gray.at<uchar>(radial(i,r))<threshold*0.75 ? dark+1 : 0;
            if(dark>=4*scale) shape.inner[i]=r;
        }
    }
}

double localNotches(const cv::Mat& gray,const cv::Mat& metal,int threshold,double scale,
                    int run,cv::Mat& heat,Json& regions) {
    auto shape=measure(faceAt(gray,metal,threshold));
    followDarkRecesses(shape,gray,threshold,scale);
    Profile tolerance;
    double score=0;
    for(bool inner:{true,false}) {
        const auto& radius=inner?shape.inner:shape.outer;
        tolerance.fill((inner?2.5:4.)*scale);
        const auto ref=shoulders(radius,inner,scale);
        score=std::max(score,chips(radius,ref,tolerance,inner,run,0,heat,regions));
    }
    return score;
}

// The bright rim can stop at a bevel or a thread instead of the metal edge.
// Re-measure a single marginal arc only. A dark core, an abrupt step, a
// second independent loss or an unmeasurable boundary keeps the original NG.
bool bevelCheck(const cv::Mat& gray,const cv::Mat& metal,int level,double scale,int run,
                const Json& peaks,Json& chip,cv::Mat& heat) {
    const double limit=chip.at("profile_limit"),localLimit=chip.at("local_limit");
    const double profile=chip.at("profile_score"),local=chip.at("local_score");
    const bool bore=local>localLimit;
    if(bore ? (profile>limit || local>3*localLimit) : (profile<=limit || profile>1.25*limit))
        return false;
    const auto& candidates=bore?peaks:chip.at("regions");
    const Json* arc=nullptr;
    for(const auto& r:candidates) {
        if(r.at("score")<=(bore?localLimit:limit)) continue;
        if(arc || r.at("side")!=(bore?"inner":"outer")) return false;
        arc=&r;
    }
    if(!arc || arc->at("depth_px")>(bore?5.5:9.)*scale ||
       (!bore && arc->at("samples")<rays/24)) return false;

    const int low=bore?cvRound(.8*level):level;
    const int start=arc->at("start_index"),count=arc->at("samples");
    const auto& pairs=arc->at("radii_px");
    int supported=0;
    Profile gradients{};
    for(int j=0;j<count;++j) {
        const int i=(start+j)%rays;
        const double ref=pairs[j][0],edge=pairs[j][1];
        if(edge+scale>255 || edge<scale) return false;
        auto sample=[&](double r) { return gray.at<uchar>(radial(i,r)); };
        // Check the missing material itself, not just a bright border.
        const double inside=sample(edge+(ref-edge)*(bore?.5:.25));
        if(inside<=.9*low) return false;
        if(inside>low) ++supported;
        const double delta=bore?scale:-scale;
        gradients[j]=std::abs(sample(edge+delta)-sample(edge-delta));
    }
    std::nth_element(gradients.begin(),gradients.begin()+count/2,gradients.begin()+count);
    if(supported<.85*count || gradients[count/2]>60) return false;

    // Refit both shoulders (or all six flats) on the same connected face.
    // Never use the second mask for locating, scratch or dent analysis.
    auto mask=faceAt(gray,metal,low);
    auto shape=measure(mask);
    if(bore) followDarkRecesses(shape,gray,level,scale);
    const auto ref=bore?shoulders(shape.inner,true,scale):localReference(mask,shape).outer;
    const auto& radius=bore?shape.inner:shape.outer;
    Profile tolerance;
    tolerance.fill(2.5*scale);
    int recovered=0;
    for(int j=0;j<count;++j) {
        const int i=(start+j)%rays;
        const double target=pairs[j][0],edge=pairs[j][1];
        if(bore && (radius[i]-ref[i]>tolerance[i] || radius[i]-target>scale))
            return false;
        if((radius[i]-edge)/(target-edge)>=.25) ++recovered;
    }
    if(recovered<.85*count) return false;
    Json regions=Json::array();
    cv::Mat second=cv::Mat::zeros(heat.size(),heat.type());
    const double score=chips(radius,ref,tolerance,bore,run,0,second,regions);
    if(score>.5*(bore?localLimit:limit)) return false;
    chip["bevel_check"]={{"revision",1},{"side",bore?"inner":"outer"},{"gray",low},{"score",score},
                         {"recovered_rays",recovered},
                         {"supported_rays",supported},{"edge_gradient",gradients[count/2]},
                         {"original_region",*arc}};
    if(!bore) chip["regions"]=std::move(regions);
    heat=std::move(second);
    return true;
}
} // namespace

void scoreEdges(const AlignedPart& part,const cv::Mat& gray,const Json& bundle,
                int run,double k,ChannelScores& scores,Scores& out) {
    auto& values=scores.values;
    auto& evidence=out.evidence;
    auto shape=measure(part.mask);
    auto& regions=evidence["chip"]["regions"];
    regions=Json::array();
    const bool local=bundle.at("binding").contains("contour_revision");
    Shape ref;
    Profile innerTol,outerTol;
    if (local) {
        ref=localReference(part.mask,shape);
        innerTol.fill(2.5*sensorScale(bundle.at("binding")));
        outerTol=innerTol;
    } else {
        ref.inner=bundle.at("inner").at("radius").get<Profile>();
        ref.outer=bundle.at("outer").at("radius").get<Profile>();
        innerTol=bundle.at("inner").at("tolerance").get<Profile>();
        outerTol=bundle.at("outer").at("tolerance").get<Profile>();
    }
    const bool checkBevel=local && part.evidence.value("spec_id","")=="large" &&
        !part.evidence.contains("through_notch") && bundle.at("parameters").contains("notch_gray");
    cv::Mat chipHeat;
    if(checkBevel) chipHeat=cv::Mat::zeros(out.heatmap.size(),CV_32F);
    else chipHeat=out.heatmap;
    values[2]=chips(shape.inner,ref.inner,innerTol,true,run,k,chipHeat,regions);
    values[2]=std::max(values[2],chips(shape.outer,ref.outer,outerTol,false,run,k,chipHeat,regions));
    if(bundle.at("parameters").contains("notch_gray")) {
        const int threshold=bundle.at("parameters").at("notch_gray");
        const auto scale=sensorScale(bundle.at("binding"));
        Json peaks=Json::array();
        const double score=localNotches(gray,part.mask,threshold,scale,run,chipHeat,peaks);
        const double limit=4*scale*scale;
        auto& chip=evidence["chip"];
        chip["profile_score"]=values[2];
        chip["profile_limit"]=bundle.at("threshold").at("chip");
        chip["local_score"]=score;
        chip["local_limit"]=limit;
        // A local rejection must be visible with its own threshold and
        // overlay. Keep both scores; calibrate the broad profile separately.
        bool bevel=false;
        if(checkBevel && values[0]<=bundle.at("threshold").at("scratch") &&
           values[1]<=bundle.at("threshold").at("dent")) {
            try {
                bevel=bevelCheck(gray,part.mask,threshold,scale,run,peaks,chip,chipHeat);
            } catch(const NeedsReview&) {
                // An inconclusive second pass cannot clear a rejection.
            }
        }
        if(bevel) {
            if(score<=limit) values[2]=chip.at("bevel_check").at("score");
        } else if(score>limit && values[2]<=chip.at("profile_limit").get<double>()) {
            values[2]=score;
            scores.localLimit=limit;
            regions=std::move(peaks);
            chip["local_trigger"]=true;
        }
        if(checkBevel) cv::max(out.heatmap,chipHeat,out.heatmap);
    }
}
} // namespace iv::rules_detail

namespace iv {
std::vector<Rules::Radius> Rules::edgeRadii(const cv::Mat& mask) const {
    using namespace rules_detail;
    if(mask.type()!=CV_8UC1 || mask.size()!=template_.size())
        throw std::invalid_argument("轮廓对照需要标准画布的二值掩膜");
    auto measured=measure(mask);
    auto expected=bundle_.at("binding").contains("contour_revision") ? localReference(mask,measured) :
        Shape{bundle_.at("inner").at("radius").get<Profile>(),bundle_.at("outer").at("radius").get<Profile>()};
    std::vector<Radius> samples;
    samples.reserve(rays);
    for(int i=0;i<rays;++i) samples.push_back({expected.inner[i],measured.inner[i],expected.outer[i],measured.outer[i]});
    return samples;
}
} // namespace iv
