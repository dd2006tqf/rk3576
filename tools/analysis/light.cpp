#include "common/files.hpp"
#include "camera/exposure/lighting.hpp"
#include "jobs.hpp"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <tuple>

namespace {
using namespace iv;
int number(std::string_view word) {
    int value=0;
    auto end=word.data()+word.size();
    auto result=std::from_chars(word.data(),end,value);
    if (result.ec!=std::errc() || result.ptr!=end || value<0)
        throw std::runtime_error("Box coordinates and dimensions must be nonnegative integers");
    return value;
}

cv::Rect rectangle(char** values,cv::Size size) {
    cv::Rect r(number(values[0]),number(values[1]),number(values[2]),number(values[3]));
    if (!r.width || !r.height || r.x>size.width-r.width || r.y>size.height-r.height)
        throw std::runtime_error("Empty box or box outside the image");
    return r;
}

struct Stats {
    double mean,sd,saturation;
    explicit Stats(const cv::Mat& image) {
        cv::Scalar m,s;
        cv::meanStdDev(image,m,s);
        mean=m[0];
        sd=s[0];
        saturation=static_cast<double>(cv::countNonZero(image>=250))/image.total();
    }
};

struct Criteria {
    double stable,highlight,saturation,focus,contrast;
    explicit Criteria(const Json& j):stable(j.at("stable_delta_lx")),highlight(j.at("highlight_delta_ratio")),
        saturation(j.at("saturation_ratio_max")),focus(j.at("laplacian_variance_min")),contrast(j.at("contrast_min")) {
        if(!(stable>=0 && highlight>0 && highlight<=1 && saturation>=0 && saturation<1 && focus>0 && contrast>0))
            throw std::invalid_argument("照度差上限须非负，高光差和过曝上限使用比例，清晰度与对比度下限须为正");
    }
};

// CSV 是最后提交的清单。只按首列定位原图，其余字段从同名 JSON 读取，保留未转义的实物号与原始精度。
Json readShot(const fs::path& dir,const std::string& image,const Criteria& limits) {
    const auto file=dir/"raw"/fs::path(image).filename();
    auto meta=file;
    meta.replace_extension(".json");
    const auto data=jobs::bytes(meta);
    const auto r=Json::parse(data);
    const auto& m=r.at("metadata");
    const auto& d=r.at("devices");
    if(file.extension()!=".png" || r.at("image")!=image ||
       (fs::path("runs")/m.at("run_id").get<std::string>()/"raw"/file.filename()).string()!=image ||
       d.at("camera_session")!=r.at("session") || d.at("frame_id")!=r.at("frame_id") || d.at("mono_ms")!=r.at("mono_ms"))
        throw std::runtime_error("打光图、标注或设备快照不匹配 "+image);
    auto bytes=jobs::bytes(file);
    if(sha256(bytes)!=r.at("sha256")) throw std::runtime_error("打光原图与采集摘要不符 "+image);
    auto bgr=cv::imdecode(std::vector<uchar>(bytes.begin(),bytes.end()),cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION);
    auto stats=measureLighting(bgr,m,true);
    double saturation=stats.at("face").at("saturation_ratio");
    double focus=stats.at("laplacian_variance");
    bool usable=m.at("contour_ok")==true && saturation<=limits.saturation && focus>=limits.focus &&
                (m.at("target")=="none" || (m.at("visible")==true && stats.at("contrast")>=limits.contrast));
    Json shot={{"image",image},{"sha256",r.at("sha256")},{"metadata_sha256",sha256(data)},
               {"part_id",m.at("part_id")},{"target",m.at("target")},{"angle_deg",m.at("angle_deg")},
               {"light_id",m.at("light_id")},{"repeat",m.at("repeat")},{"saturation_ratio",saturation},
               {"laplacian_variance",focus},{"contrast",stats.at("contrast")},{"usable",usable},
               {"lux",d.at("lux")},{"lux_status",d.at("lux_status")},{"lux_age_ms",d.at("lux_age_ms")}};
    const auto& probe=d.at("light");
    const auto& status=d.at("lux_status");
    const auto& controls=r.at("camera").at("controls");
    shot["contour_ok"]=m.at("contour_ok");
    shot["visible"]=m.value("visible",Json(nullptr));
    shot["face_mean"]=stats.at("face").at("mean");
    shot["camera_locked"]=controls.contains("exposure_absolute") && controls.contains("gain") &&
        controls.value("exposure_auto",1)==1 && !controls.value("autogain",0) &&
        !controls.value("focus_auto",0) && !controls.value("white_balance_auto",0);
    shot["imaging_sha256"]=sha256(Json::array({r.at("recipe"),r.at("session"),r.at("width"),r.at("height"),
        controls,m.at("work_distance_mm"),m.at("fov_mm")}).dump());
    if(d.at("lux_fresh")!=true || (status!="OK" && status!="NO_LIMITS" && status!="OUT_OF_RANGE") ||
       !d.at("lux").is_number() || d.at("lux")<0 || probe.at("error")!="" || probe.at("session")=="" ||
       !probe.at("mono_ms").is_number_integer() || probe.at("mono_ms")<=0 ||
       d.at("lux_age_ms")!=r.at("mono_ms").get<int64_t>()-probe.at("mono_ms").get<int64_t>() ||
       d.at("lux_age_ms")<0 || d.at("lux_age_ms")>=2000) {
        shot["excluded"]="missing_or_stale_lux";
    } else if(shot.at("camera_locked")!=true) {
        shot["excluded"]="camera_not_locked";
    } else {
        shot["lux_mono_ms"]=probe.at("mono_ms");
        shot["setup_sha256"]=sha256(Json::array({r.at("recipe"),r.at("session"),r.at("width"),r.at("height"),
            controls,probe.at("session"),probe.at("protocol_sha256"),m.at("work_distance_mm"),m.at("fov_mm")}).dump());
    }
    return shot;
}

// P1 无照度计也要保留全部成像结果。按灯位和实物分开，缺角度、缺复拍不能用均值掩盖。
Json orientationReport(const Json& samples) {
    using Key=std::tuple<std::string,std::string,std::string,std::string>;
    std::map<Key,std::map<int,std::vector<const Json*>>> sets;
    for(const auto& s:samples) {
        Key key{s.at("imaging_sha256").get<std::string>(),s.at("part_id").get<std::string>(),
                s.at("target").get<std::string>(),s.at("light_id").get<std::string>()};
        sets[key][s.at("angle_deg").get<int>()].push_back(&s);
    }
    Json groups=Json::array();
    for(const auto& [key,angles]:sets) {
        const auto& [setup,part,target,light]=key;
        Json row={{"imaging_sha256",setup},{"part_id",part},{"target",target},{"light_id",light},
                  {"angles",Json::array()},{"missing",Json::array()},{"worst_contrast",nullptr},
                  {"unusable",Json::array()},{"camera_locked",true}};
        for(int angle:{0,30,60,90}) {
            auto found=angles.find(angle);
            double low=256,high=0,saturation=0;
            std::set<int> repeats;
            Json worst=nullptr;
            if(found!=angles.end()) for(const auto* item:found->second) {
                const auto& shot=*item;
                if(!repeats.insert(shot.at("repeat").get<int>()).second)
                    throw std::runtime_error("同一灯位、实物和角度下拍摄轮次重复");
                const double mean=shot.at("face_mean");
                low=std::min(low,mean);
                high=std::max(high,mean);
                saturation=std::max(saturation,shot.at("saturation_ratio").get<double>());
                if(shot.at("camera_locked")!=true) row["camera_locked"]=false;
                if(shot.at("usable")!=true) row["unusable"].push_back(shot.at("image"));
                const auto& contrast=shot.at("contrast");
                if(contrast.is_number() && (worst.is_null() || contrast<worst)) {
                    worst=contrast;
                    if(row.at("worst_contrast").is_null() || contrast<row.at("worst_contrast")) {
                        row["worst_contrast"]=contrast;
                        row["worst_angle_deg"]=angle;
                        row["worst_image"]=shot.at("image");
                    }
                }
            }
            for(int repeat:{1,2,3})
                if(!repeats.count(repeat)) row["missing"].push_back({{"angle_deg",angle},{"repeat",repeat}});
            row["angles"].push_back({{"angle_deg",angle},{"repeats",repeats.size()},
                {"min_contrast",worst},{"max_saturation_ratio",repeats.empty()?Json(nullptr):Json(saturation)},
                {"face_mean_range",repeats.size()<2?Json(nullptr):Json(high-low)}});
        }
        row["complete"]=row.at("missing").empty();
        groups.push_back(std::move(row));
    }
    return groups;
}

Json studyLighting(const fs::path& csv,const fs::path& parameters) {
    const auto data=jobs::bytes(parameters),listing=jobs::bytes(csv);
    const Json options=Json::parse(data);
    Criteria limits(options);
    std::istringstream in(listing);
    std::string line;
    if(!std::getline(in,line) || line.rfind("image,part_id,light_id,angle_deg,repeat,",0)!=0)
        throw std::invalid_argument("需要打光采集生成的 lighting.csv");
    std::set<std::string> images;
    std::map<std::string,std::vector<size_t>> groups;
    std::map<std::string,std::map<std::string,std::set<size_t>>> members;
    Json samples=Json::array(),comparisons=Json::array(),counts=Json::object();
    size_t excluded=0,changed=0,duplicates=0;
    while(std::getline(in,line)) {
        auto comma=line.find(',');
        auto image=line.substr(0,comma);
        if(comma==std::string::npos || image.empty() || !images.insert(image).second)
            throw std::runtime_error("打光清单存在缺失或重复的原图");
        auto shot=readShot(csv.parent_path(),image,limits);
        if(shot.contains("excluded")) ++excluded;
        else {
            auto key=Json::array({shot.at("part_id"),shot.at("target"),shot.at("angle_deg")});
            groups[key.dump()].push_back(samples.size());
        }
        samples.push_back(std::move(shot));
    }
    if(samples.empty()) throw std::runtime_error("没有打光采集记录");
    // 固定灯位时对照同一实物同一角度的复拍，改变灯位时按相同轮次配对。
    for(const auto& group:groups) {
        const auto& ids=group.second;
        for(size_t i=0;i<ids.size();++i) for(size_t j=i+1;j<ids.size();++j) {
            const auto& a=samples.at(ids[i]);
            const auto& b=samples.at(ids[j]);
            bool same=a.at("light_id")==b.at("light_id");
            const bool sameRepeat=a.at("repeat")==b.at("repeat");
            if((same && sameRepeat) || (!same && !sameRepeat)) continue;
            if(a.at("setup_sha256")!=b.at("setup_sha256")) {++changed;continue;}
            if(a.at("lux_mono_ms")==b.at("lux_mono_ms")) {++duplicates;continue;}
            auto delta=[&](const char* field){return std::abs(a.at(field).get<double>()-b.at(field).get<double>());};
            const double lux=delta("lux"),high=delta("saturation_ratio");
            std::string classification="other";
            if(lux<=limits.stable && high>=limits.highlight) classification="stable_lux_highlight_change";
            if(lux>limits.stable && a.at("usable")==true && b.at("usable")==true) classification="lux_drift_usable";
            auto target=a.at("target").get<std::string>();
            members[target][classification].insert({ids[i],ids[j]});
            auto& count=counts[target];
            if(count.is_null()) count={{"stable_lux_highlight_change",0},{"lux_drift_usable",0},{"other",0}};
            count[classification]=count.at(classification).get<size_t>()+1;
            comparisons.push_back({{"images",{a.at("image"),b.at("image")}},{"same_light",same},
                {"abs_delta_lx",lux},{"abs_delta_saturation_ratio",high},{"class",classification}});
        }
    }
    Json unique=Json::object();
    for(auto& [target,classes]:members)
        for(auto& [key,total]:counts.at(target).items()) unique[target][key]=classes[key].size();
    return {{"lighting_csv_sha256",sha256(listing)},{"criteria",options},{"criteria_sha256",sha256(data)},
            {"orientations",orientationReport(samples)},{"samples",samples},{"excluded_samples",excluded},
            {"different_setup_pairs",changed},
            {"duplicate_read_pairs",duplicates},{"pair_counts_by_target",counts},
            {"unique_images_by_target",unique},{"pairs",comparisons}};
}
} // namespace

int main(int argc,char** argv) {
    using namespace iv;
    try {
        if(argc==7 && std::string_view(argv[1])=="--study" && std::string_view(argv[3])=="--criteria" &&
           std::string_view(argv[5])=="--out") {
            const fs::path out=argv[6];
            if(fs::exists(fs::symlink_status(out))) throw std::runtime_error("请指定新的报告文件");
            auto report=studyLighting(argv[2],argv[4]);
            writeAtomic(out,report.dump(2)+"\n");
            std::cout<<report.at("pair_counts_by_target").dump(2)<<'\n';
            return 0;
        }
        if (argc!=10) {
            std::cerr<<"iv_light image x y width height adjacent_x adjacent_y width height\n"
                     <<"iv_light --study lighting.csv --criteria limits.json --out report.json\n"
                     <<"限值 JSON 需 stable_delta_lx、highlight_delta_ratio、saturation_ratio_max、"
                       "laplacian_variance_min、contrast_min。两项 ratio 均为 0 至 1 的比例。\n";
            return 2;
        }
        auto input=cv::imread(argv[1],cv::IMREAD_UNCHANGED);
        if (input.empty() || (input.type()!=CV_8UC1 && input.type()!=CV_8UC3))
            throw std::runtime_error("Expected an 8-bit grayscale or BGR image");
        cv::Mat gray;
        if (input.channels()==3) cv::cvtColor(input,gray,cv::COLOR_BGR2GRAY);
        else gray=input;
        auto first=rectangle(argv+2,gray.size()), second=rectangle(argv+6,gray.size());
        if (!(first&second).empty()) throw std::runtime_error("Measurement boxes overlap");
        Stats a(gray(first)), b(gray(second));
        double contrast=std::abs(a.mean-b.mean)/std::max(1.,b.sd);
        std::cout<<"scratch_mean,scratch_sd,adjacent_mean,adjacent_sd,contrast,scratch_saturation,adjacent_saturation\n"
                 <<std::setprecision(12)<<a.mean<<','<<a.sd<<','<<b.mean<<','<<b.sd<<','
                 <<contrast<<','<<a.saturation<<','<<b.saturation<<'\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr<<e.what()<<'\n';
        return 1;
    }
}
