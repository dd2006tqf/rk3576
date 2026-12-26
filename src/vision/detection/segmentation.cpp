#include "vision/detection/analysis.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>

namespace iv {
using vision_detail::Contour;
using vision_detail::Point;
using vision_detail::largestBlob;
using vision_detail::throughNotch;
using vision_detail::within;

std::string Vision::Analysis::segment() {
    binary=vision.foreground(gray,ev);
    cv::Mat clean;
    cv::morphologyEx(binary,clean,cv::MORPH_CLOSE,cv::getStructuringElement(cv::MORPH_RECT,{3,3}));
    cv::findContours(clean,contours,hierarchy,cv::RETR_TREE,cv::CHAIN_APPROX_NONE);
    expected=vision.reference_.at("outer_area_px2").get<double>();
    for (int i=0;i<static_cast<int>(contours.size());++i) {
        if (hierarchy[i][3]!=-1 || cv::contourArea(contours[i])<0.05*expected) continue;
        if (body>=0) {
            if(profile && profile->at("id")=="small") {
                const auto a=cv::boundingRect(contours[body]),b=cv::boundingRect(contours[i]);
                if((a.x==0 && b.x==0) || (a.y==0 && b.y==0) ||
                   (a.br().x==gray.cols && b.br().x==gray.cols) ||
                   (a.br().y==gray.rows && b.br().y==gray.rows)) ev["split_guide"]=true;
            }
            return "multiple_objects";
        }
        body=i;
    }
    if (body<0) return "no_part_outline";
    if(profile && profile->contains("outline_recovery")) {
        auto why=recoverOutline(clean);
        if(!why.empty()) return why;
    }

    const auto& outline=contours[body];
    if(profile && profile->at("id")=="large" && profile->contains("notch_gray") &&
       vision.hexagon_ && vision.rectify_.empty() && !ev.contains("recovery_threshold")) {
        bool closed=false;
        for(int i=hierarchy[body][2];i>=0;i=hierarchy[i][0])
            if(cv::contourArea(contours[i])>=.03*expected) closed=true;
        if(!closed) notch=throughNotch(gray,binary,outline,*profile,vision.reference_,origin,
                                      cvRound(ev.at("segmentation_threshold").get<double>()),ev);
    }
    area=cv::contourArea(notch ? notch->hull : outline);
    ev["outer_area_px2"]=area;
    if(profile && profile->at("id")=="small" && area<=profile->at("area_range_px2")[1].get<double>() &&
       !ev.contains("recovery_threshold")) {
        const auto box=cv::boundingRect(outline);
        if(box.x==0 || box.y==0 || box.br().x==gray.cols || box.br().y==gray.rows) {
            Contour hull;
            cv::convexHull(outline,hull);
            ev["guide_hull_px2"]=cv::contourArea(hull);
        }
    }
    wrongArea=area<0.7*expected || area>1.3*expected;
    if(wrongArea && !profile) return "unexpected_outline";
    return {};
}

std::string Vision::Analysis::recoverOutline(cv::Mat& clean) {
    // A dim face can break into a crescent at the reference threshold.
    // Retry only on a substantial seed with no enclosed bore. Do not
    // replace complete outlines, including out-of-spec diameters.
    const double seed=cv::contourArea(contours[body]);
    bool closed=false;
    for(int i=hierarchy[body][2];i>=0;i=hierarchy[i][0])
        if(cv::contourArea(contours[i])>=0.03*seed) closed=true;
    if(closed || !(seed>=0.18*expected && seed<=1.3*expected)) return {};

    cv::Mat candidate;
    const double threshold=cv::threshold(gray,candidate,0,255,cv::THRESH_BINARY|cv::THRESH_OTSU);
    if(!(threshold>=mean+20 && threshold<ev.at("segmentation_threshold").get<double>())) return {};
    cv::morphologyEx(candidate,clean,cv::MORPH_CLOSE,cv::getStructuringElement(cv::MORPH_RECT,{3,3}));
    std::vector<Contour> recovered;
    std::vector<cv::Vec4i> links;
    cv::findContours(clean,recovered,links,cv::RETR_TREE,cv::CHAIN_APPROX_NONE);
    int id=-1;
    for(int i=0;i<static_cast<int>(recovered.size());++i) {
        if(links[i][3]!=-1 || cv::contourArea(recovered[i])<0.05*expected) continue;
        if(id>=0) return "multiple_objects";
        id=i;
    }

    // A speck inside the C-shaped face is not a recovered bore.
    // Keep the original open contour for the notch detector.
    bool recoveredBore=false;
    if(id>=0) {
        for(int child=links[id][2];child>=0;child=links[child][0])
            if(!profile->contains("notch_gray") || cv::contourArea(recovered[child])>=.03*std::max(seed,expected))
                recoveredBore=true;
    }
    if(recoveredBore && cv::pointPolygonTest(recovered[id],contours[body].front(),false)>=0) {
        ev["primary_area_px2"]=seed;
        ev["recovery_threshold"]=threshold;
        contours.swap(recovered);
        hierarchy.swap(links);
        body=id;
        binary=candidate;
    }
    return {};
}

std::string Vision::Analysis::checkExterior() {
    const auto& outline=contours[body];
    cv::Mat exterior(gray.size(),CV_8U,cv::Scalar(255));
    if(notch) cv::fillConvexPoly(exterior,notch->hull,cv::Scalar(0));
    else cv::drawContours(exterior,contours,body,cv::Scalar(0),cv::FILLED);
    cv::erode(exterior,exterior,cv::Mat(),cv::Point(-1,-1),2);
    if(learned && vision.quality_.contains("empty_local_delta")) {
        // Medium grey debris on black can fall below both the metal level
        // and the large foreground threshold. Inspect positive residuals
        // away from the bevel, without treating a cast shadow as debris.
        cv::Mat brighter,away;
        cv::subtract(gray,adjusted,brighter);
        cv::erode(exterior,away,cv::Mat(),cv::Point(-1,-1),4);
        diff |= away & (brighter>vision.quality_.at("empty_local_delta").get<double>());
    }
    const auto outside=largestBlob(exterior & diff);
    const bool obstructed=outside>0.05*expected;
    // A through cut connects the dark bore to the exterior. With a learned
    // dark support the bore can match the desk, so its residual must not
    // decide whether to recheck an open contour. Keep requiring a clean
    // exterior, an in-spec hull and the independent two-level ray checks.
    if((obstructed || learned) && profile && profile->at("id")=="large" && !notch &&
       wrongArea && (obstructed || ev.contains("open_bore_sample"))) {
        Contour hull;
        cv::convexHull(outline,hull);
        if(within(cv::contourArea(hull),profile->at("area_range_px2"))) {
            cv::fillConvexPoly(exterior,hull,cv::Scalar(0));
            if(largestBlob(exterior & diff)<=.05*expected)
                ev["unresolved_open_outline"]=true;
        }
    }
    if(obstructed) {
        if(profile) ev["outside_blob_px2"]=outside;
        return "occlusion";
    }
    return {};
}

std::string Vision::Analysis::locateBore() {
    const auto& outline=contours[body];
    if(profile && !notch) {
        // Check the existence of a single enclosed bore independently of
        // its nominal diameter. This permits REVIEW, never an aligned part.
        const auto box=cv::boundingRect(outline);
        if(box.x>0 && box.y>0 && box.br().x<gray.cols && box.br().y<gray.rows) {
            int count=0;
            double boreArea=0;
            for(int i=hierarchy[body][2];i>=0;i=hierarchy[i][0]) {
                const double size=cv::contourArea(contours[i]);
                if(size<0.03*area) continue;
                ++count;
                boreArea=size;
            }
            if(count>1) return "multiple_holes";
            if(count==1 && boreArea>=0.08*area && boreArea<=0.65*area) {
                ev["isolated_bore"]=true;
                ev["hole_diameter_px"]=2*std::sqrt(boreArea/CV_PI);
            }
        }
    }
    if(wrongArea) return "unexpected_outline";

    if(notch) {
        hole=notch->bore;
        ev["hole_diameter_px"]=notch->diameter;
        ev["through_notch"]=notch->evidence;
    }
    double marginalHole=0;
    const auto& diameterRange=vision.reference_.at("hole_diameter_range_px");
    for (int i=hierarchy[body][2];i>=0;i=hierarchy[i][0]) {
        if (contours[i].size()<5) continue;
        double diameter=2*std::sqrt(cv::contourArea(contours[i])/CV_PI);
        if (!within(diameter,diameterRange)) {
            // On the uncalibrated bench only, a hole within one pixel of
            // the limit can identify an occupied station for manual review.
            // It never supplies an aligned part or an eligible OK frame.
            if(vision.rectify_.empty() && diameter>=diameterRange[0].get<double>()-1 &&
               diameter<=diameterRange[1].get<double>()+1) {
                if(marginalHole || hole) return "multiple_holes";
                marginalHole=diameter;
            }
            continue;
        }
        if(marginalHole) return "multiple_holes";
        if (hole) return "multiple_holes";
        holeIndex=i;
        hole=Point(cv::fitEllipse(contours[i]).center);
        ev["hole_diameter_px"]=diameter;
    }
    if(marginalHole) {
        ev["hole_diameter_px"]=marginalHole;
        ob.single=true;
        return "hole_borderline";
    }
    if (!hole) return "no_central_hole";
    ob.single=true;
    ev["hole_center_px"]={hole->x+origin.x,hole->y+origin.y};
    auto bounds=cv::boundingRect(outline);
    if (bounds.x<=0 || bounds.y<=0 || bounds.br().x>=gray.cols || bounds.br().y>=gray.rows)
        return "clipped_part";
    return {};
}
} // namespace iv
