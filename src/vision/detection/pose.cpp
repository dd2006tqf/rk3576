#include "vision/detection/pose.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace iv {
// rectify_ 将校正图上的目标像素映射至原始相机的采样位置。
cv::Point2d Vision::rawPoint(cv::Point2d p) const {
    if(!(p.x>=0 && p.x<=size_.width-1 && p.y>=0 && p.y<=size_.height-1)) {
        const double nan=std::numeric_limits<double>::quiet_NaN();
        return {nan,nan};
    }
    if(rectify_.empty()) return p;
    const int x=static_cast<int>(p.x), y=static_cast<int>(p.y);
    const int x1=std::min(x+1,rectify_.cols-1), y1=std::min(y+1,rectify_.rows-1);
    auto sample=[&](int u,int v) {
        auto pixel=rectify_.at<cv::Vec2f>(v,u);
        return cv::Point2d(pixel[0],pixel[1]);
    };
    const double dx=p.x-x, dy=p.y-y;
    return (sample(x,y)*(1-dx)+sample(x1,y)*dx)*(1-dy)
          +(sample(x,y1)*(1-dx)+sample(x1,y1)*dx)*dy;
}

namespace {
using Point=cv::Point2d;
using Color=cv::Scalar;
const Point origin(255.5,255.5);
const Color cyan(245,222,30,255), gold(15,192,255,255), white(255,255,255,255);
const Color pink(210,60,250,255), green(96,255,95,255);
constexpr int shift=5;

Point direction(double angle) { return {std::cos(angle),std::sin(angle)}; }
Point transform(const cv::Mat& m,Point p) {
    return {m.at<double>(0,0)*p.x+m.at<double>(0,1)*p.y+m.at<double>(0,2),
            m.at<double>(1,0)*p.x+m.at<double>(1,1)*p.y+m.at<double>(1,2)};
}
bool finite(Point p) { return std::isfinite(p.x) && std::isfinite(p.y); }
Json xy(Point p) { return finite(p) ? Json::array({p.x,p.y}) : Json(nullptr); }
cv::Point sub(Point p) { return cv::Point(p*(1<<shift)); }
void stroke(cv::Mat& image,Point a,Point b,Color c,int width) {
    cv::line(image,sub(a),sub(b),c,width,cv::LINE_AA,shift);
}

struct Geometry {
    const Vision& vision;
    const AlignedPart& part;
    Point center,hole;
    std::array<Point,6> vertex;
    std::array<bool,6> measured{};
    double scale,k=0;
    int width;
    Geometry(const Vision& v,const AlignedPart& p):vision(v),part(p) {
        const auto& e=p.evidence;
        scale=e.at("scale").get<double>();
        width=std::clamp(cvRound(1.6*scale),1,6);
        if(e.at("px_per_mm_aligned").is_number()) k=e.at("px_per_mm_aligned").get<double>();
        auto aligned=[&](const Json& pos) {
            return transform(p.A,{pos.at(0).get<double>(),pos.at(1).get<double>()});
        };
        center=aligned(e.at("center_px"));
        hole=aligned(e.at("hole_center_px"));
        auto spans=e.at("opposite_spans_px").get<std::vector<double>>();
        std::sort(spans.begin(),spans.end());
        const double half=scale*(spans[spans.size()/2]+spans[(spans.size()-1)/2])/4;
        std::array<Point,6> normals;
        std::array<double,6> offset;
        for(int i=0;i<6;++i) {
            normals[i]=direction(i*CV_PI/3);
            offset[i]=normals[i].dot(center)+half;
        }
        // 每对边共用同一法向。定位写出的两个投影都相对孔心，反向边需取负。
        for(const auto& pair:e.at("flat_pairs")) {
            int i=pair.at(0).get<int>();
            const double base=normals.at(i).dot(hole);
            offset.at(i)=base+scale*pair.at(1).get<double>();
            offset.at(i+3)=-base-scale*pair.at(2).get<double>();
            measured.at(i)=measured.at(i+3)=true;
        }
        for(int i=0;i<6;++i) {
            int j=(i+1)%6;
            auto a=normals[i], b=normals[j];
            vertex[i]=Point(offset[i]*b.y-offset[j]*a.y,offset[j]*a.x-offset[i]*b.x)/a.cross(b);
        }
    }
    Point raw(Point q) const { return vision.rawPoint(transform(part.Ai,q)); }
    Json point(Point q) const {
        Point corrected=transform(part.Ai,q);
        Json out={{"aligned_px",xy(q)},{"corrected_px",xy(corrected)},{"raw_px",xy(vision.rawPoint(corrected))}};
        if(k>0) out["offset_from_center_mm"]=xy((q-center)/k);
        return out;
    }
    Json landmarks() const {
        Json out={{"center",point(center)},{"hole_center",point(hole)},{"rotation_period_deg",60},
                  {"theta_deg",part.evidence.at("theta_deg")},{"px_per_mm_aligned",part.evidence.at("px_per_mm_aligned")},
                  {"offset_axes","aligned_xy"},{"calib_id",part.evidence.at("calib_id")}};
        for(int i=0;i<6;++i) {
            Json corner=point(vertex[i]);
            corner["inferred"]=!measured[i] || !measured[(i+1)%6];
            out["vertices"].push_back(std::move(corner));
            out["side_measured"].push_back(measured[i]);
            const auto n=direction(i*CV_PI/3);
            for(double r=0.5;r<=255;r+=0.5) {
                const auto q=origin+n*r;
                if(!part.mask.at<uchar>(cvRound(q.y),cvRound(q.x))) continue;
                out["hole_edge"].push_back(point(q));
                break;
            }
        }
        return out;
    }
};

// 抗锯齿画笔在透明黑底上生成预乘颜色。颜色与透明度一起经过 Ai 和镜头映射。
void composite(cv::Mat& target,const Geometry& g,const cv::Mat& layer) {
    auto mapped=g.vision.project(g.part,layer);
    if(target.size()!=mapped.size() || target.type()!=CV_8UC3)
        throw std::invalid_argument("原始画面与标定尺寸或通道不匹配");
    for(int y=0;y<target.rows;++y) {
        const auto* src=mapped.ptr<cv::Vec4b>(y);
        auto* dst=target.ptr<cv::Vec3b>(y);
        for(int x=0;x<target.cols;++x) {
            int alpha=src[x][3];
            if(!alpha) continue;
            for(int c=0;c<3;++c)
                dst[x][c]=cv::saturate_cast<uchar>(src[x][c]+(dst[x][c]*(255-alpha)+127)/255);
        }
    }
}

void label(cv::Mat& image,const std::string& text,Point p,Color color) {
    if(!finite(p) || p.x<0 || p.y<0 || p.x>=image.cols || p.y>=image.rows) return;
    const double scale=std::clamp(image.cols/2000.,0.42,0.95);
    int base=0;
    auto size=cv::getTextSize(text,cv::FONT_HERSHEY_SIMPLEX,scale,1,&base);
    cv::Point anchor(std::max(0,std::min(cvRound(p.x),image.cols-size.width-4)),
                     std::max(size.height+2,std::min(cvRound(p.y),image.rows-base-3)));
    cv::putText(image,text,anchor,cv::FONT_HERSHEY_SIMPLEX,scale,Color(0,0,0),3,cv::LINE_AA);
    cv::putText(image,text,anchor,cv::FONT_HERSHEY_SIMPLEX,scale,color,1,cv::LINE_AA);
}

void outline(cv::Mat& layer,const Geometry& g) {
    std::vector<std::vector<cv::Point>> contours;
    std::vector<cv::Vec4i> tree;
    cv::findContours(g.part.mask,contours,tree,cv::RETR_TREE,cv::CHAIN_APPROX_SIMPLE);
    for(int i=0;i<static_cast<int>(contours.size());++i) {
        if(cv::pointPolygonTest(contours[i],{256,256},false)<0) continue;
        if(tree[i][3]>=0 && tree[tree[i][3]][3]>=0) continue;
        cv::drawContours(layer,contours,i,cyan,g.width,cv::LINE_AA);
    }
    for(int i=0;i<6;++i) {
        Point a=g.vertex[(i+5)%6], d=g.vertex[i]-a;
        int steps=std::clamp(cvRound(cv::norm(d)/15),1,50);
        for(int j=0;j<steps;++j) {
            double t=g.measured[i]?0.58:0.16;
            stroke(layer,a+d*(double(j)/steps),a+d*((j+t)/steps),g.measured[i]?gold:white,g.width);
        }
    }
}
} // namespace

cv::Mat drawPose(const cv::Mat& raw,const Vision& vision,const AlignedPart& part) {
    Geometry g(vision,part);
    cv::Mat result=raw.clone(), layer=cv::Mat::zeros(part.mask.size(),CV_8UC4);
    outline(layer,g);
    Point x=g.center+Point(66,0), y=g.center+Point(0,66);
    cv::arrowedLine(layer,sub(g.center),sub(x),pink,g.width,cv::LINE_AA,shift,0.17);
    cv::arrowedLine(layer,sub(g.center),sub(y),green,g.width,cv::LINE_AA,shift,0.17);
    cv::circle(layer,sub(g.hole),9<<shift,gold,g.width,cv::LINE_AA,shift);
    stroke(layer,g.center-Point(5,0),g.center+Point(5,0),white,g.width);
    stroke(layer,g.center-Point(0,5),g.center+Point(0,5),white,g.width);
    composite(result,g,layer);
    label(result,"X",g.raw(x)+Point(4,-4),pink);
    label(result,"Y",g.raw(y)+Point(4,12),green);
    const auto& e=part.evidence;
    label(result,cv::format("theta %.2f deg (mod 60)   RMS %.2f px   pairs %d/3",
          e.at("theta_deg").get<double>(),e.at("edge_residual_px").get<double>(),
          int(e.at("flat_pairs").size())),{10,28},white);
    std::string scale=cv::format("g %.3f",g.scale);
    if(g.k>0) scale+=cv::format("   %.2f px/mm (aligned)",g.k);
    label(result,scale,{10,55},white);
    label(result,"mask",Point(10,raw.rows-14),cyan);
    label(result,"fit / hole",Point(105,raw.rows-14),gold);
    return result;
}

namespace {
Point markSurface(cv::Mat& layer,const Geometry& g,const Json& region,Json& detail,Color color) {
    const auto& r=region.at("rect");
    cv::RotatedRect box({r.at(0).get<float>(),r.at(1).get<float>()},
                        {r.at(2).get<float>(),r.at(3).get<float>()},r.at(4).get<float>());
    cv::Point2f corners[4];
    box.points(corners);
    for(int i=0;i<4;++i) {
        detail["corners_raw_px"].push_back(xy(g.raw(corners[i])));
        stroke(layer,corners[i],corners[(i+1)%4],color,g.width);
    }
    double span=region.at("span_px").get<double>();
    double pixels=region.at("pixel_count").get<double>();
    detail["span_px"]=span;
    detail["pixel_count"]=region.at("pixel_count");
    if(g.k>0) {
        detail["span_mm"]=span/g.k;
        detail["visible_area_mm2"]=pixels/(g.k*g.k);
    }
    detail["box_center"]=g.point(box.center);
    return box.center;
}

Point markChip(cv::Mat& layer,const Geometry& g,const Json& region,Json& detail,double step) {
    const auto& radii=region.at("radii_px");
    int start=region.at("start_index").get<int>();
    int count=region.at("samples").get<int>();
    const bool inner=region.at("side")=="inner";
    Point peak,reference,previous,previousRef;
    double best=-1;
    for(int j=0;j<count;++j) {
        const auto& pair=radii.at(j);
        double r0=pair.at(0).get<double>(),r=pair.at(1).get<double>();
        Point n=direction((start+j)*step);
        Point ref=origin+n*r0,actual=origin+n*r;
        detail["edge_raw_px"].push_back(xy(g.raw(actual)));
        detail["reference_raw_px"].push_back(xy(g.raw(ref)));
        double depth=inner?r-r0:r0-r;
        if(depth>best) {
            best=depth;
            peak=actual;
            reference=ref;
            detail["peak_sample"]=j;
        }
        if(j) {
            stroke(layer,previous,actual,pink,g.width);
            stroke(layer,previousRef,ref,gold,g.width);
        }
        if(!j || j==count-1) stroke(layer,actual,ref,pink,g.width);
        previous=actual;
        previousRef=ref;
    }
    stroke(layer,reference,peak,white,g.width);
    detail["peak_edge"]=g.point(peak);
    detail["peak_reference"]=g.point(reference);
    if(region.contains("opening_endpoints_px")) {
        for(const auto& p:region.at("opening_endpoints_px"))
            detail["opening_endpoints"].push_back(g.point(Point(p[0].get<double>(),p[1].get<double>())));
    }
    for(auto field:{"side","depth_px","area_px2","chip_depth_mm","chip_area_mm2","chip_score_mm2",
                   "opening_width_px","chip_opening_mm"})
        if(region.contains(field)) detail[field]=region.at(field);
    return peak;
}
} // namespace

void markDefects(Result& result,const Vision& vision,const AlignedPart& part) {
    Geometry g(vision,part);
    result.evidence["landmarks"]=g.landmarks();
    if(result.evidence.contains("bank")) {
        auto& bank=result.evidence.at("bank");
        const auto& cell=bank.at("hot_grid_xy");
        const int pitch=part.bgr.cols/bank.at("grid_side").get<int>();
        const Point point(cell.at(0).get<int>()*pitch+pitch/2,cell.at(1).get<int>()*pitch+pitch/2);
        bank["hot_location"]=g.point(point);
        if(bank.at("rejected")==true && !result.overlay.empty()) {
            // 标明最大距离对应的采样中心，不把网格范围当成缺陷尺寸。
            const auto p=g.raw(point);
            if(finite(p)) {
                cv::circle(result.overlay,sub(p),9<<shift,white,2,cv::LINE_AA,shift);
                label(result.overlay,"B",p+Point(12,5),white);
            }
        }
    }
    if(!result.evidence.contains("rules")) return;
    auto& rules=result.evidence.at("rules");
    auto& defects=rules["defects"]=Json::array();
    struct Tag { std::string text; Point anchor; Color color; };
    std::vector<Tag> tags;
    cv::Mat layer;
    for(const auto& item:rules.at("triggered")) {
        const auto name=item.get<std::string>();
        if(name!="scratch" && name!="dent" && name!="chip") continue;
        const auto& channel=rules.at(name);
        double threshold=channel.at("threshold").get<double>();
        const auto& regions=channel.at("regions");
        int number=0;
        for(size_t i=0;i<regions.size();++i) {
            const auto& region=regions.at(i);
            double score=region.at("score").get<double>();
            if(!(score>threshold)) continue;
            if(layer.empty()) layer=cv::Mat::zeros(part.mask.size(),CV_8UC4);
            std::string id=(name=="scratch"?"S":name=="dent"?"D":"C")+std::to_string(++number);
            Color color=name=="scratch"?cyan:name=="dent"?gold:pink;
            Json detail={{"id",id},{"channel",name},{"region_index",i},{"score",score},
                         {"threshold",threshold},{"unit",channel.at("unit")}};
            Point at=name=="chip" ?
                markChip(layer,g,region,detail,rules.at("ray_step_deg").get<double>()*CV_PI/180) :
                markSurface(layer,g,region,detail,color);
            tags.push_back({id,g.raw(at),color});
            defects.push_back(std::move(detail));
        }
    }
    if(layer.empty() || result.overlay.empty()) return;
    composite(result.overlay,g,layer);
    for(const auto& tag:tags) label(result.overlay,tag.text,tag.anchor+Point(6,-6),tag.color);
}
} // namespace iv
