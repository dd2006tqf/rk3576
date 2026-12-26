#include "vision/detection/analysis.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace iv::vision_detail {
std::optional<OpenNotch> throughNotch(const cv::Mat& gray,const cv::Mat& binary,
                                     const Contour& body,const Json& profile,
                                     const Json& ref,Point origin,int threshold,Json& quality) {
    OpenNotch cut;
    cv::convexHull(body,cut.hull);
    auto m=cv::moments(cut.hull);
    const double material=cv::contourArea(body);
    if(!within(m.m00,profile.at("area_range_px2")) ||
       material<.45*m.m00 || material>.82*m.m00) return {};
    // A highlight near the cut can split a flat into two short segments.
    // Check sixfold symmetry and opposite flats in pose(), not vertex count.
    const Point center(m.m10/m.m00,m.m01/m.m00);
    const double span=ref.at("d0_px");
    const int nominalRadius=cvRound(.61*span),dark=profile.at("notch_gray");
    // Sampling uses integer pixels. At the guide edge the last pixel can
    // still be valid, even if the unrounded endpoint is past its center.
    int radius=nominalRadius;
    while(radius>0 && (cvRound(center.x-radius)<0 || cvRound(center.y-radius)<0 ||
          cvRound(center.x+radius)>=gray.cols || cvRound(center.y+radius)>=gray.rows)) --radius;
    if(radius<nominalRadius) {
        // Never infer an opening from a truncated contour or partial ray.
        if(radius<.57*span) return {};
        for(Point p:cut.hull) if(cv::norm(p-center)+2>radius) return {};
    }
    // A path must stay open even at the lower threshold. A dull patch
    // on a closed face, two openings or a mostly hidden ring do not qualify.
    const int rimLevel=(dark+threshold)/2;
    std::vector<cv::Point2f> inner,rim;
    std::array<bool,360> gap{};
    std::array<int,360> peaks{};
    int open=0,deep=0,ring=0,rimRing=0;
    const auto& range=ref.at("hole_diameter_range_px");
    const double lo=range[0],hi=range[1];
    for(int i=0;i<360;++i) {
        Point dir(std::cos(i*deg),std::sin(i*deg));
        int first=-1,firstRim=-1,bright=0,midtone=0,peak=0;
        for(int r=0;r<=radius;++r) {
            const cv::Point p(center+dir*r);
            const int level=gray.at<uchar>(p);
            peak=std::max(peak,level);
            if(firstRim<0 && level>rimLevel) firstRim=r;
            if(level>rimLevel && r>=.35*span && r<=.45*span) ++midtone;
            if(!binary.at<uchar>(p)) continue;
            if(first<0) first=r;
            if(r>=.35*span && r<=.45*span) ++bright;
        }
        if(first<0) {
            gap[i]=true;
            peaks[i]=peak;
            ++open;
            if(peak<=dark) ++deep;
        } else {
            if(firstRim>=.38*lo && firstRim<=.53*hi && midtone>=.05*span) ++rimRing;
            if(first>=.38*lo && first<=.53*hi) {
                inner.emplace_back(center+dir*first);
                if(firstRim>=.38*lo) rim.emplace_back(center+dir*firstRim);
                if(bright>=.05*span) ++ring;
            }
        }
    }
    const int intact=360-open;
    quality["open_bore_sample"]={{"open",open},{"dark",deep},{"ring",ring},{"rim",rimRing}};
    if(open<4 || open>45 || deep<4) return {};
    int start=0;
    for(int i=0;i<360;++i) if(gap[i] && !gap[(i+359)%360]) start=i;
    for(int i=0;i<open;++i) if(!gap[(start+i)%360]) return {};
    const double angle=std::fmod(start+(open-1)*.5,360.);
    quality["open_bore_sample"]["angle_deg"]=angle;
    if(ring<.75*intact) return {};
    auto aspect=[](const cv::RotatedRect& ellipse) {
        const auto s=ellipse.size;
        return std::min(s.width,s.height)/std::max(s.width,s.height);
    };
    const auto bore=cv::fitEllipse(inner);
    cut.bore=Point(bore.center);
    cut.diameter=std::sqrt(bore.size.width*bore.size.height);
    if(!within(cut.diameter,range) || cv::norm(cut.bore-center)>.07*span) return {};
    // A dim chamfer can move the first bright pixel beyond the bore.
    // A partial bright ring is only a candidate. Below the normal support
    // limits require a continuous dark core, a second fit and both cut edges.
    const bool dimRing=ring<.87*intact && (aspect(bore)<.78 || deep<.65*open || ring<.82*intact);
    const bool checkRim=aspect(bore)<.78 || dimRing;
    // The inner lip can reflect light into one side of a wide cut. Require
    // a single uninterrupted dark sector and a darker path all the way
    // from the bore to the desk. Never bridge a break in the original mask.
    int darkCore=0;
    if(deep<.65*open || checkRim) {
        int run=0,core=0,best=0;
        for(int i=0;i<open;++i) {
            const int peak=peaks[(start+i)%360];
            run=peak<=dark ? run+1 : 0;
            core=peak<=dark-30 ? core+1 : 0;
            best=run ? std::max(best,core) : 0;
            if(run>=12 && 2*run>=open) darkCore=std::max(darkCore,best);
        }
        quality["open_bore_sample"]["core"]=darkCore;
        if(darkCore<10) return {};
    }
    // Uneven reflections can make a round bore look elongated at the face
    // threshold. Check the same intact arcs at the midtone of the chamfer.
    // Keep the primary measurements and original mask for temporal matching.
    if(checkRim) {
        if(aspect(bore)<.70 || rim.size()<.75*intact) return {};
        const auto darker=cv::fitEllipse(rim);
        const double width=std::sqrt(darker.size.width*darker.size.height);
        const double shift=cv::norm(Point(darker.center)-cut.bore);
        if(aspect(darker)<.82 || !within(width,range) || width<.88*cut.diameter ||
           width>cut.diameter || shift>4. || cv::norm(Point(darker.center)-center)>ref.at("hole_offset_max_px").get<double>())
            return {};
        cut.strongChannel=deep>=.75*open && darkCore>=12 && darkCore>=.60*open &&
                          rimRing>=.93*intact;
        cut.needsEdgeCheck=ring<.82*intact || (dimRing && rimRing<.95*intact) ||
                           rim.size()<(dimRing ? .82 : .87)*intact || width<.90*cut.diameter;
        if(cut.needsEdgeCheck && !cut.strongChannel) return {};
        if(cut.needsEdgeCheck) cut.evidence["partial_ring"]=true;
        cut.evidence["rim_check"]={{"threshold",rimLevel},{"original_aspect",aspect(bore)},
            {"aspect",aspect(darker)},{"diameter_px",width},{"shift_px",shift}};
    }
    // Only measured edge points contribute to the flat pairs. The cut
    // can remove one flat, so pose still needs two intact opposing pairs.
    for(auto p:body) if(cv::pointPolygonTest(cut.hull,p,true)<=2.5) cut.outerSamples.push_back(p);
    if(cut.outerSamples.size()<6) return {};
    const Point dir(std::cos(angle*deg),std::sin(angle*deg));
    double end=radius;
    while(end>0 && cv::pointPolygonTest(cut.hull,center+dir*end,false)<0) --end;
    const double begin=(cut.bore-center).dot(dir)+cut.diameter*.5;
    if(end-begin<.08*span) return {};
    const Point a=origin+center+dir*begin,b=origin+center+dir*end;
    cut.evidence.update({{"angle_deg",angle},{"width_deg",open},{"dark_rays",deep},
                  {"opening_px",(begin+end)*std::sin(open*deg*.5)},
                  {"start_px",{a.x,a.y}},{"end_px",{b.x,b.y}},
                  {"material_area_px2",material},{"ring_rays",ring},{"rim_ring_rays",rimRing},{"dark_threshold",dark}});
    if(darkCore) cut.evidence["dark_core_rays"]=darkCore;
    return cut;
}

// Surface texture can be smooth even when the edges of a deep cut
// are sharp. Check both flanks across five cross-sections of the gap.
// Each value is the weaker side's maximum rise over four sensor pixels.
double notchEdgeContrast(const cv::Mat& gray,const Json& cut,Point origin) {
    const auto local=[&](const Json& p) {return Point(p[0].get<double>(),p[1].get<double>())-origin;};
    const Point a=local(cut.at("start_px")),b=local(cut.at("end_px"));
    const Point normal=Point(a.y-b.y,b.x-a.x)/cv::norm(b-a);
    const int reach=cvRound(cut.at("opening_px").get<double>()*.5)+8;
    std::vector<double> edges;
    for(int i=1;i<=5;++i) {
        const Point mid=a+(b-a)*(i/6.);
        int weakest=255;
        for(int side:{-1,1}) {
            int rise=0;
            for(int k=4;k<=reach;++k) {
                const cv::Point p(mid+normal*(side*k)),q(mid+normal*(side*(k-4)));
                if(!cv::Rect({},gray.size()).contains(p) || !cv::Rect({},gray.size()).contains(q)) return 0.;
                rise=std::max(rise,gray.at<uchar>(p)-gray.at<uchar>(q));
            }
            weakest=std::min(weakest,rise);
        }
        edges.push_back(weakest);
    }
    return median(edges);
}

// An open cut can truncate one flat while glare shortens another. Only
// remeasure the outline of an independently confirmed through-cut. The
// original bore, cut endpoints and unfilled mask stay authoritative.
bool recheckCutFlats(const cv::Mat& gray,const OpenNotch& cut,const Json& profile,
                     const Json& ref,Point origin,const std::string& why,
                     Point& center,double& theta,Json& ev) {
    if((why!="insufficient_opposite_pairs" && why!="hole_offset" && why!="position") || cut.needsEdgeCheck ||
       ev.value("direction_coherence",0.)<.90 || !ev.contains("flat_pairs") ||
       ev.value("hole_offset_px",0.)>ref.at("hole_offset_max_px").get<double>()+2. ||
       ev.value("edge_residual_px",0.)>1.) return false;
    for(const auto& pair:ev.at("flat_pairs"))
        if(!within(pair.at(1).get<double>()-pair.at(2).get<double>(),profile.at("flats_range_px"))) return false;
    auto distinct=[&](const Json& notch) {
        const int dark=notch.at("dark_rays"),width=notch.at("width_deg");
        return dark>=10 && dark>=.75*width && notch.at("rim_ring_rays")>=.93*(360-width) &&
               notchEdgeContrast(gray,notch,origin)>=100;
    };
    if(!distinct(cut.evidence)) return false;
    const int dark=profile.at("notch_gray"),primary=cvRound(ev.at("segmentation_threshold").get<double>());
    const int level=(dark+primary)/2;
    if(level<=dark || level>=primary) return false;
    cv::Mat binary=gray>level,clean;
    cv::morphologyEx(binary,clean,cv::MORPH_CLOSE,cv::Mat());
    std::vector<Contour> contours;
    std::vector<cv::Vec4i> links;
    cv::findContours(clean,contours,links,cv::RETR_TREE,cv::CHAIN_APPROX_NONE);
    const double area=ref.at("outer_area_px2");
    const Contour* body=nullptr;
    for(size_t i=0;i<contours.size();++i) {
        // The lower threshold may enclose small shadow patches in the
        // chamfer. Reject bore-sized holes and separate material bodies.
        const double size=cv::contourArea(contours[i]);
        if(links[i][3]!=-1) {
            if(size>=.08*area) return false;
            continue;
        }
        if(size<.03*area) continue;
        if(body) return false;
        body=&contours[i];
    }
    if(!body || cv::pointPolygonTest(*body,cut.bore,false)>=0) return false;
    Json check=Json::object();
    auto second=throughNotch(gray,binary,*body,profile,ref,origin,level,check);
    if(!second || second->needsEdgeCheck || !distinct(second->evidence) ||
       cv::norm(second->bore-cut.bore)>3. || std::abs(second->diameter-cut.diameter)>6. ||
       std::abs(std::remainder(second->evidence.at("angle_deg").get<double>()-
                              cut.evidence.at("angle_deg").get<double>(),360.))>4. ||
       std::abs(second->evidence.at("width_deg").get<int>()-cut.evidence.at("width_deg").get<int>())>5)
        return false;
    Point refit;
    double angle=0.;
    Json measured=Json::object();
    const auto failure=pose(second->outerSamples,cut.bore,ref,true,refit,angle,measured,&cut.evidence);
    if((!failure.empty() && failure!="hole_offset") ||
       std::abs(std::remainder(angle-theta,CV_PI/3))>4*deg ||
       measured.at("direction_coherence")<.90 || measured.at("edge_residual_px")>1.) return false;
    const Point guide((gray.cols-1)*.5,(gray.rows-1)*.5);
    const double maxDistance=ref.at("center_offset_max_px"),maxOffset=ref.at("hole_offset_max_px");
    if(!failure.empty() || cv::norm(refit-guide)>maxDistance) {
        // An off-axis view separates the top opening and the silhouette.
        // Only a strong, repeatable open cut can use the bore for placement.
        // Keep the actual offset and both measured centers for review.
        const auto box=cv::boundingRect(*body);
        if(ev.at("flat_pairs").size()<2 || cv::norm(refit-guide)>maxDistance+maxOffset ||
           cv::norm(cut.bore-guide)>maxDistance || cv::norm(second->bore-guide)>maxDistance ||
           cv::norm(cut.bore-second->bore)>2. || cv::norm(refit-center)>2. ||
           measured.at("hole_offset_px")>maxOffset+2. || cv::norm(refit-second->bore)>maxOffset+2. ||
           measured.at("edge_residual_px")>ref.at("edge_residual_max_px") ||
           std::min({box.x,box.y,gray.cols-box.br().x,gray.rows-box.br().y})<8 ||
           cut.evidence.at("dark_rays")<.85*cut.evidence.at("width_deg").get<int>() ||
           notchEdgeContrast(gray,cut.evidence,origin)<115) return false;
        check["bore_placement"]=true;
        check["second_bore_px"]={second->bore.x+origin.x,second->bore.y+origin.y};
        check["original_center_px"]={center.x+origin.x,center.y+origin.y};
    }
    for(const auto& span:measured.at("opposite_spans_px"))
        if(!within(span.get<double>(),profile.at("flats_range_px"))) return false;
    check["threshold"]=level;
    check["reason"]=why;
    check["original_theta_deg"]=ev.at("theta_deg");
    check["original_pairs"]=ev.at("flat_pairs");
    if(ev.contains("hole_offset_px")) check["original_offset_px"]=ev.at("hole_offset_px");
    check["excluded_flat"]=measured.at("excluded_flat");
    measured.erase("excluded_flat");
    ev["cut_flat_check"]=std::move(check);
    ev.update(measured);
    center=refit;
    theta=angle;
    return true;
}
} // namespace iv::vision_detail
