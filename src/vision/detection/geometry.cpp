#include "vision/detection/analysis.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace iv::vision_detail {
double median(std::vector<double> v) {
    std::sort(v.begin(),v.end());
    return (v[v.size()/2]+v[(v.size()-1)/2])*0.5;
}

namespace {
struct Edge {
    Point a,b,n;
    double angle,length;
};

std::vector<Edge> flatEdges(const Contour& outline, Point hole, double d0) {
    Contour poly;
    cv::approxPolyDP(outline,poly,0.01*cv::arcLength(outline,true),true);
    std::vector<Edge> edges;
    for (size_t i=0;i<poly.size();++i) {
        Point a=poly[i], b=poly[(i+1)%poly.size()];
        double length=cv::norm(b-a);
        if (length<0.4*d0/std::sqrt(3.)) continue;
        Point n((b.y-a.y)/length,(a.x-b.x)/length);
        if (n.dot(a-hole)<0) n=-n;
        edges.push_back({a,b,n,std::atan2(n.y,n.x),length});
    }
    return edges;
}

// Estimate orientation from the sixfold radial variation. Only the orientation
// uses the hull. Dimensions and defects must come from the original samples.
using Sides=std::array<std::vector<double>,6>;
std::string hexagonSides(const Contour& outline,double d0,Sides& side,
                         double& theta,double& coherence,Json& evidence) {
    Contour hull;
    cv::convexHull(outline,hull);
    auto m=cv::moments(hull);
    if (m.m00<=0) return "missing_flat_edges";
    Point origin(m.m10/m.m00,m.m01/m.m00);
    // Uniform angular sampling avoids giving long horizontal edges extra weight.
    constexpr int samples=180;
    Point moment;
    double sum=0;
    for (int i=0;i<samples;++i) {
        double angle=i*(2*CV_PI/samples);
        Point ray(std::cos(angle),std::sin(angle));
        double radius=std::numeric_limits<double>::infinity();
        for (size_t k=0;k<hull.size();++k) {
            Point a=Point(hull[k])-origin,b=Point(hull[(k+1)%hull.size()])-origin;
            double den=ray.cross(b-a);
            if (den>1e-10) radius=std::min(radius,a.cross(b)/den);
        }
        if (!std::isfinite(radius) || radius<=0) return "missing_flat_edges";
        sum+=radius;
        moment-=Point(std::cos(6*angle),std::sin(6*angle))*radius;
    }
    double amplitude=2*cv::norm(moment)/sum;
    evidence["hex_amplitude"]=amplitude;
    if (amplitude<0.012) return "inconsistent_edges";
    theta=std::atan2(moment.y,moment.x)/6;
    double length=0,agreement=0;
    for (int i=0;i<6;++i) {
        const double angle=theta+i*CV_PI/3;
        Point n(std::cos(angle),std::sin(angle)),t(-n.y,n.x);
        std::vector<double> offsets;
        for (Point p:outline) {
            auto q=p-origin;
            if (std::abs(q.dot(t))<=std::tan(22*deg)*q.dot(n)) offsets.push_back(q.dot(n));
        }
        if (offsets.size()<3) continue;
        double base=median(offsets),lo=d0,hi=-d0;
        double sx=0,sy=0,sxx=0,sxy=0;
        auto& pts=side[i];
        for (Point p:outline) {
            auto q=p-origin;
            double x=q.dot(t), y=q.dot(n);
            if (std::abs(x)>std::tan(22*deg)*y || std::abs(y-base)>std::max(2.,d0*.015)) continue;
            pts.push_back((i<3?1:-1)*p.dot(n));
            lo=std::min(lo,x);hi=std::max(hi,x);
            sx+=x; sy+=y; sxx+=x*x; sxy+=x*y;
        }
        const double count=pts.size(),den=count*sxx-sx*sx;
        if (hi-lo<0.4*d0/std::sqrt(3.) || count<3 || den<=0) {
            pts.clear();
            continue;
        }
        double error=std::atan((count*sxy-sx*sy)/den);
        if (std::abs(error)>8*deg) {
            pts.clear();
            continue;
        }
        length+=hi-lo;
        agreement+=(hi-lo)*std::cos(error*6);
    }
    if (length==0) return "missing_flat_edges";
    coherence=agreement/length;
    return {};
}
} // namespace

std::string pose(const Contour& outline, Point hole, const Json& ref, bool hexagon,
                 Point& center, double& theta, Json& evidence, const Json* excludeCut) {
    Sides side;
    double coherence=0;
    if (hexagon) {
        auto failure=hexagonSides(outline,ref.at("d0_px"),side,theta,coherence,evidence);
        if (!failure.empty()) return failure;
    } else {
        auto edges=flatEdges(outline,hole,ref.at("d0_px").get<double>());
        Point moment;
        double weight=0;
        for (const auto& e: edges) {
            moment+=Point(std::cos(6*e.angle),std::sin(6*e.angle))*e.length;
            weight+=e.length;
        }
        if (!(weight>0) || cv::norm(moment)<1e-10) return "missing_flat_edges";
        theta=std::atan2(moment.y,moment.x)/6;
        coherence=cv::norm(moment)/weight;
        // Pool all accepted fragments on each side. Their true contour samples
        // contribute projections, so a notch never becomes a replacement vertex.
        for (const auto& e: edges) {
            int i=cvRound((e.angle-theta)*3/CV_PI);
            if (std::abs(e.angle-theta-i*CV_PI/3)>8*deg) continue;
            i=(i%6+6)%6;
            const double normalAngle=theta+(i%3)*CV_PI/3;
            const Point n(std::cos(normalAngle),std::sin(normalAngle));
            Point direction=(e.b-e.a)/e.length;
            for (Point p: outline) {
                double t=(p-e.a).dot(direction);
                if (t>=0 && t<=e.length && std::abs((p-e.a).dot(e.n))<=0.01*weight+1)
                    side[i].push_back(p.dot(n));
            }
        }
    }
    evidence["theta_deg"]=theta/deg;
    evidence["direction_coherence"]=coherence;
    if (coherence<ref.at("direction_coherence_min").get<double>()) return "inconsistent_edges";
    if(excludeCut) {
        // Select the damaged flat by direction alone, before measuring the
        // opposite pairs. An opening spanning a vertex is ambiguous.
        const double angle=excludeCut->at("angle_deg").get<double>()-theta/deg;
        if(std::abs(std::remainder(angle,60.))+.5*excludeCut->at("width_deg").get<double>()>=30.)
            return "insufficient_opposite_pairs";
        const int damaged=(cvRound(angle/60.)%6+6)%6;
        side[damaged].clear();
        evidence["excluded_flat"]=damaged;
    }

    std::array<Point,3> normals;
    for (int j=0;j<3;++j)
        normals[j]=Point(std::cos(theta+j*CV_PI/3),std::sin(theta+j*CV_PI/3));
    cv::Matx22d normal=cv::Matx22d::zeros();
    cv::Vec2d rhs(0,0);
    std::vector<double> spans;
    double rss=0;
    size_t count=0;
    for (int i=0;i<3;++i) {
        if (side[i].empty() || side[i+3].empty()) continue;
        double a=median(side[i]), b=median(side[i+3]);
        if (a<=b) continue;
        spans.push_back(a-b);
        evidence["flat_pairs"].push_back({i,a-hole.dot(normals[i]),b-hole.dot(normals[i])});
        Point n=normals[i];
        normal+=cv::Matx22d(n.x*n.x,n.x*n.y,n.x*n.y,n.y*n.y);
        rhs+=cv::Vec2d(n.x,n.y)*((a+b)*0.5);
        for (int j:{i,i+3}) {
            double m=j==i ? a : b;
            for (double v:side[j]) rss+=(v-m)*(v-m);
            count+=side[j].size();
        }
    }
    if (spans.size()<2 || cv::determinant(normal)<1e-8) return "insufficient_opposite_pairs";
    cv::Vec2d c=normal.inv()*rhs;
    center=Point(c[0],c[1]);
    const double offset=cv::norm(hole-center), rms=std::sqrt(rss/count);
    evidence["opposite_spans_px"]=spans;
    evidence["hole_offset_px"]=offset;
    evidence["edge_residual_px"]=rms;
    if (offset>ref.at("hole_offset_max_px").get<double>()) return "hole_offset";
    if (rms>ref.at("edge_residual_max_px").get<double>()) return "edge_residual";
    return {};
}
} // namespace iv::vision_detail

namespace iv {
using vision_detail::Contour;
using vision_detail::Point;
using vision_detail::within;
namespace {
// Glare from the chamfer can pull the apparent center of the bright rim.
// Cross-check a subpixel overrun on the large bench part against two nested
// dark contours. Keep the original mask, flats and hole for all defect scores.
bool confirmInnerBore(const cv::Mat& gray,Point hole,Point center,const Json& profile,
                      const Json& ref,Json& ev) {
    const double limit=ref.at("hole_offset_max_px");
    const double diameter=ev.at("hole_diameter_px");
    const auto& range=ref.at("hole_diameter_range_px");
    const double lo=range[0],hi=range[1],margin=(hi-lo)*.25;
    if(profile.at("id")!="large" || !profile.contains("notch_gray") ||
       ev.contains("recovery_threshold") || !ev.value("isolated_bore",false) ||
       ev.at("hole_offset_px")>limit+1. || ev.at("edge_residual_px")>1. ||
       ev.at("opposite_spans_px").size()!=3 || diameter<lo+margin || diameter>hi-margin ||
       !within(ev.at("outer_area_px2"),profile.at("area_range_px2"))) return false;
    const int lower=profile.at("notch_gray");
    const int upper=cvRound((lower+ev.at("segmentation_threshold").get<double>())*.5);
    if(lower>=upper) return false;
    Point first;
    Json checks=Json::array();
    for(int level:{lower,upper}) {
        std::vector<Contour> contours;
        const cv::Point seed(hole);
        cv::Mat dark=gray<=level;
        if(!dark.at<uchar>(seed)) return false;
        // The wood outside the nut is dark too. Isolate the connected lumen.
        cv::floodFill(dark,seed,cv::Scalar(128));
        cv::findContours(dark==128,contours,cv::RETR_EXTERNAL,cv::CHAIN_APPROX_NONE);
        if(contours.size()!=1 || contours.front().size()<5) return false;
        const double width=2*std::sqrt(cv::contourArea(contours.front())/CV_PI);
        if(width<diameter*.85 || width>diameter) return false;
        const auto ellipse=cv::fitEllipse(contours.front());
        const Point inner(ellipse.center);
        const auto axes=ellipse.size;
        const double offset=cv::norm(inner-center);
        if(std::min(axes.width,axes.height)<.92*std::max(axes.width,axes.height) ||
           offset>limit-1 || cv::norm(inner-hole)>.05*diameter) return false;
        if(level==lower) first=inner;
        else if(cv::norm(inner-first)>1.) return false;
        checks.push_back({{"gray",level},{"offset_px",offset},{"diameter_px",width}});
    }
    ev["inner_bore_checks"]=std::move(checks);
    return true;
}
} // namespace

std::string Vision::Analysis::locatePose() {
    using vision_detail::pose;
    using vision_detail::recheckCutFlats;
    const auto& outline=contours[body];
    const auto& ref=vision.reference_;
    Point center;
    auto why=pose(notch ? notch->outerSamples : outline,*hole,ref,vision.hexagon_,center,theta,ev);
    const Point guide((gray.cols-1)*.5,(gray.rows-1)*.5);
    const double maxDistance=ref.at("center_offset_max_px");
    if(notch && why.empty() && cv::norm(center-guide)>maxDistance) why="position";
    if(notch && !why.empty() && recheckCutFlats(gray,*notch,*profile,ref,origin,why,center,theta,ev))
        why.clear();
    if(!why.empty() && !(profile && why=="hole_offset" &&
                         confirmInnerBore(gray,*hole,center,*profile,ref,ev))) return why;
    full=center+origin;
    vision.previousCenter_=full;
    ev["center_px"]={full.x,full.y};
    // Open cuts already passed the placement check above or in the refit.
    if(!notch && cv::norm(center-guide)>maxDistance) return "position";
    centerShift=last ? cv::norm(full-*last) : 0.;
    if (last) ev["center_shift_px"]=centerShift;
    return {};
}
} // namespace iv
