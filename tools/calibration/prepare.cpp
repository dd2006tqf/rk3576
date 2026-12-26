#include "common/files.hpp"
#include "common/config.hpp"
#include "vision/vision.hpp"
#include <opencv2/calib3d.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <iostream>
#include <map>
#include <set>

namespace {
using namespace iv;

struct Values {
    std::vector<double> data;
    void add(double x) {
        if (!std::isfinite(x)) throw std::runtime_error("无效观测值");
        data.push_back(x);
    }
    void require() const {
        if (data.empty()) throw std::runtime_error("缺少门限所需的观测值");
    }
    double low() const { require(); return *std::min_element(data.begin(),data.end()); }
    double high() const { require(); return *std::max_element(data.begin(),data.end()); }
    double median() const {
        require();
        auto sorted=data;
        std::sort(sorted.begin(),sorted.end());
        return (sorted[(sorted.size()-1)/2]+sorted[sorted.size()/2])/2;
    }
};

struct Photo {
    fs::path file;
    std::string hash,session;
    uint64_t seq=0;
    cv::Mat read(cv::Size size) const {
        auto image=cv::imread(file.string(),cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION);
        if (image.empty() || image.size()!=size)
            throw std::runtime_error("图片无法解码或尺寸与相机不符 "+file.string());
        if (fileHash(file)!=hash) throw std::runtime_error("照片已变更 "+file.string());
        return image;
    }
};
struct Series {
    std::string part;
    std::vector<Photo> photos;
};

bool imageFile(const fs::path& file) {
    auto ext=file.extension().string();
    for (char& c:ext) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext==".png" || ext==".jpg" || ext==".jpeg" || ext==".bmp" ||
           ext==".tif" || ext==".tiff";
}

Series gather(const fs::path& dir,const std::string& part,std::set<std::string>& seen) {
    Series series{part,{}};
    for (const auto& entry:fs::directory_iterator(dir)) {
        if (!entry.is_regular_file() || !imageFile(entry.path())) continue;
        Photo p;
        p.file=fs::canonical(entry.path());
        p.hash=fileHash(p.file);
        if (!seen.insert(p.hash).second) throw std::runtime_error("样本重复 "+p.file.string());
        auto meta=p.file;
        meta.replace_extension(".json");
        if (fs::is_regular_file(meta)) {
            auto info=readJson(meta);
            if (info.contains("session") && info.contains("frame_id")) {
                if (info.contains("sha256") && info.at("sha256")!=p.hash)
                    throw std::runtime_error("照片与采集记录不一致 "+meta.string());
                p.session=info.at("session").get<std::string>();
                p.seq=info.at("frame_id").get<uint64_t>();
            }
        }
        series.photos.push_back(std::move(p));
    }
    auto& photos=series.photos;
    if (photos.size()<2) throw std::runtime_error("每组至少需要两张不同的静态连拍 "+dir.string());
    for (auto& p:photos)
        if (p.session!=photos.front().session)
            throw std::runtime_error("一组连拍应来自同一采集会话 "+dir.string());
    std::sort(photos.begin(),photos.end(),[](const Photo& a,const Photo& b) {
        return a.session.empty() ? a.file<b.file : a.seq<b.seq;
    });
    for (size_t i=1;i<photos.size();++i)
        if (!photos[i].session.empty() && photos[i-1].seq==photos[i].seq)
            throw std::runtime_error("同组内帧号重复 "+photos[i].file.string());
    return series;
}

struct Rectified {
    cv::Size size;
    cv::Rect roi;
    cv::Mat map;
    Rectified(const Json& cfg,const Json& c) {
        size={cfg.at("camera").at("width").get<int>(),cfg.at("camera").at("height").get<int>()};
        auto box=cfg.at("roi_xywh").get<std::vector<int>>();
        roi={box.at(0),box.at(1),box.at(2),box.at(3)};
        auto k=c.at("K").get<std::vector<double>>(), d=c.at("D").get<std::vector<double>>();
        if (c.at("width")!=size.width || c.at("height")!=size.height || k.size()!=9 || d.size()!=5 ||
            !c.at("px_per_mm").is_number() || !(c.at("px_per_mm").get<double>()>0))
            throw std::runtime_error("需要与相机分辨率匹配且已测比例尺的标定文件");
        cv::Mat camera(3,3,CV_64F,k.data()), local=camera.clone(),aux;
        local.at<double>(0,2)-=roi.x;
        local.at<double>(1,2)-=roi.y;
        cv::initUndistortRectifyMap(camera,d,cv::Mat(),local,roi.size(),CV_32FC2,map,aux);
    }
    cv::Mat gray(const cv::Mat& bgr) const {
        cv::Mat corrected,gray;
        cv::remap(bgr,corrected,map,cv::Mat(),cv::INTER_LINEAR);
        cv::cvtColor(corrected,gray,cv::COLOR_BGR2GRAY);
        return gray;
    }
};

int percentile(const cv::Mat& gray,double fraction,const cv::Mat& mask={}) {
    std::array<int,256> bins{};
    int total=0;
    for (int y=0;y<gray.rows;++y) {
        auto* p=gray.ptr<uchar>(y);
        auto* m=mask.empty()?nullptr:mask.ptr<uchar>(y);
        for (int x=0;x<gray.cols;++x) {
            if (m && !m[x]) continue;
            ++bins[p[x]];
            ++total;
        }
    }
    if (!total) throw std::runtime_error("没有可用像素");
    int rank=static_cast<int>(std::ceil(total*fraction));
    for (int i=0;i<256;++i) if ((rank-=bins[i])<=0) return i;
    return 255;
}

// 仅为首次 observe 取得面积、孔径和前景对比度的初值。精确对边距由运行时定位器测量。
Json seed(const cv::Mat& gray,const cv::Mat& diff,const Json& seg) {
    bool otsu=seg.at("method")=="otsu";
    int type=seg.at("polarity")=="bright"?cv::THRESH_BINARY:cv::THRESH_BINARY_INV;
    cv::Mat binary;
    cv::threshold(gray,binary,otsu?0.:seg.at("threshold").get<double>(),255,
                  type|(otsu?cv::THRESH_OTSU:0));
    cv::morphologyEx(binary,binary,cv::MORPH_CLOSE,cv::getStructuringElement(cv::MORPH_RECT,{3,3}));
    std::vector<std::vector<cv::Point>> contours;
    std::vector<cv::Vec4i> tree;
    cv::findContours(binary,contours,tree,cv::RETR_TREE,cv::CHAIN_APPROX_NONE);
    int body=-1;
    double area=0,hole=0;
    for (size_t i=0;i<tree.size();++i) {
        if (tree[i][3]!=-1) continue;
        double a=cv::contourArea(contours[i]);
        if (a>area) { area=a; body=static_cast<int>(i); }
    }
    if (body<0) throw std::runtime_error("缺少工件外轮廓");
    for (int i=tree[body][2];i>=0;i=tree[i][0])
        if (contours[i].size()>=5) hole=std::max(hole,cv::contourArea(contours[i]));
    if (hole<=0) throw std::runtime_error("未找到孔，请核对底板、光照与分割极性");
    cv::Mat metal=cv::Mat::zeros(gray.size(),CV_8U);
    cv::drawContours(metal,contours,body,cv::Scalar(255),cv::FILLED);
    cv::bitwise_and(metal,binary,metal);
    cv::erode(metal,metal,cv::Mat(),{-1,-1},3);
    return {{"outer_area_px2",area},{"hole_diameter_px",2*std::sqrt(hole/CV_PI)},
            {"contrast_p10",percentile(diff,0.10,metal)}};
}

struct Initial {
    Values area,hole,contrast,noise,motion;
    void apply(Json& cfg,const cv::Rect& roi) const {
        const auto span=std::hypot(roi.width,roi.height);
        const double d=std::sqrt(2*area.median()/std::sqrt(3.));
        const auto low=std::max(1.,hole.low()*0.7), high=std::min(d,hole.high()*1.3);
        if (d>std::min(roi.width,roi.height) || low>=high)
            throw std::runtime_error("初始几何尺寸异常，请核对分割极性、孔径与检测区");
        if (contrast.low()<=noise.high()+1)
            throw std::runtime_error("工件与空台灰度差不足，请调整固定照明和底板");
        cfg["alignment"]["reference"]={{"d0_px",d},{"outer_area_px2",area.median()},
            {"hole_diameter_range_px",{low,high}},{"center_offset_max_px",span},
            {"hole_offset_max_px",d},{"edge_residual_max_px",d},{"direction_coherence_min",0}};
        cfg["gate"]["quality"]={{"frame_mean_range",{0,255}},
            {"foreground_delta",std::floor((noise.high()+contrast.low())/2)},
            {"motion_delta",std::clamp(motion.median(),1.,254.)},
            {"empty_ratio_max",0},{"present_ratio_min",0.5/roi.area()},
            {"motion_ratio_max",1},{"center_shift_max_px",span},{"laplacian_variance_min",0},
            {"saturation_ratio_max",1},{"dark_ratio_max",1},{"clipped_area_max_px2",roi.area()}};
    }
};

struct Observations {
    Values means,empty,present,areas,diameters;
    std::map<std::string,Values> metrics;
    void record(const Json& q,const cv::Rect& roi) {
        present.add(q.at("foreground_ratio"));
        for (auto key:{"hole_diameter_px","hole_offset_px","edge_residual_px","direction_coherence",
                       "laplacian_variance","saturation_ratio","dark_ratio","clipped_area_px2",
                       "center_shift_px","motion_ratio"})
            if (q.contains(key)) metrics[key].add(q.at(key));
        auto center=q.at("center_px").get<std::vector<double>>();
        metrics["center_offset_px"].add(std::hypot(center.at(0)-roi.x-(roi.width-1)*0.5,
                                                  center.at(1)-roi.y-(roi.height-1)*0.5));
    }
    void apply(Json& cfg,const cv::Rect& roi) const {
        const auto gap=present.low()-empty.high();
        if (!(gap>0)) throw std::runtime_error("空台和有件前景比例重叠，无法设置回差");
        const auto span=std::hypot(roi.width,roi.height);
        const auto area=static_cast<double>(roi.area());
        const auto d=diameters.median();
        const auto& holes=metrics.at("hole_diameter_px");
        const auto hmin=std::max(1.,holes.low()*0.95-0.5);
        const auto hmax=std::min(d,holes.high()*1.05+0.5);
        if (d>std::min(roi.width,roi.height) || hmax<=hmin || holes.high()>d)
            throw std::runtime_error("孔径或对边距超出可用范围");
        auto upper=[&](const char* key,double margin,double limit) {
            return std::min(limit,metrics.at(key).high()*1.1+margin);
        };
        auto& ref=cfg["alignment"]["reference"];
        ref["d0_px"]=d;
        ref["outer_area_px2"]=areas.median();
        ref["hole_diameter_range_px"]={hmin,hmax};
        ref["center_offset_max_px"]=upper("center_offset_px",1,span);
        ref["hole_offset_max_px"]=upper("hole_offset_px",0.5,d);
        ref["edge_residual_max_px"]=upper("edge_residual_px",0.25,d);
        ref["direction_coherence_min"]=std::min(1.,metrics.at("direction_coherence").low()*0.95);
        auto& q=cfg["gate"]["quality"];
        double margin=std::max(1.,(means.high()-means.low())*0.05);
        q["frame_mean_range"]={std::max(0.,means.low()-margin),std::min(255.,means.high()+margin)};
        q["empty_ratio_max"]=empty.high()+gap/3;
        q["present_ratio_min"]=present.low()-gap/3;
        q["motion_ratio_max"]=upper("motion_ratio",1/area,1);
        q["center_shift_max_px"]=upper("center_shift_px",0.5,span);
        q["laplacian_variance_min"]=metrics.at("laplacian_variance").low()*0.9;
        q["saturation_ratio_max"]=upper("saturation_ratio",1/area,1);
        q["dark_ratio_max"]=upper("dark_ratio",1/area,1);
        q["clipped_area_max_px2"]=std::ceil(upper("clipped_area_px2",1,area));
    }
};

void prepare(const fs::path& config,const fs::path& calibration,const fs::path& empty,
             const fs::path& parts,const fs::path& out) {
    if (fs::exists(out)) throw std::runtime_error("请指定全新的输出目录");
    auto cfg=readJson(config);
    cfg["mode"]="capture";
    cfg["profile"]="vision";
    cfg["tcp"]["enabled"]=false;
    checkConfig(cfg);
    cfg["calibration_file"]=calibration.string();
    cfg["calibration_sha256"]=fileHash(calibration);
    Rectified view(cfg,readJson(calibration));
    std::set<std::string> seen;
    std::vector<Series> series;
    series.push_back(gather(empty,"",seen));
    for (const auto& entry:fs::directory_iterator(parts)) {
        if (entry.is_directory())
            series.push_back(gather(entry.path(),entry.path().filename().string(),seen));
        else if (imageFile(entry.path()))
            throw std::runtime_error("良品图片需按实物号分子目录 "+entry.path().string());
    }
    if (series.size()<3) throw std::runtime_error("至少需要两组实物号不同的良品连拍");
    std::sort(series.begin()+1,series.end(),[](const Series& a,const Series& b){ return a.part<b.part; });

    cv::Mat sum=cv::Mat::zeros(view.size,CV_64FC3), background;
    for (auto& p:series.front().photos) cv::accumulate(p.read(view.size),sum);
    sum.convertTo(background,CV_8UC3,1.0/series.front().photos.size());
    sum.release();
    const auto reference=view.gray(background);

    Initial initial;
    Json sources={{"config",config.string()},{"config_sha256",fileHash(config)},
                  {"calibration",calibration.string()},{"calibration_sha256",cfg.at("calibration_sha256")},
                  {"samples",Json::array()}};
    Json measurements={{"status","draft"},{"background_method","pixel_mean_bgr"},
                       {"sample_scope","static_empty_and_static_good_only"},
                       {"frames",Json::array()}};
    auto& frames=measurements["frames"];
    for (const auto& group:series) {
        cv::Mat previous;
        Values areas;
        for (const auto& photo:group.photos) {
            Json source={{"path",photo.file.string()},{"sha256",photo.hash},
                         {"kind",group.part.empty()?"empty":"good"},{"part_id",group.part}};
            if (!photo.session.empty()) {
                source["session"]=photo.session;
                source["frame_id"]=photo.seq;
            }
            sources["samples"].push_back(std::move(source));
            Json frame={{"source_index",frames.size()}};
            auto gray=view.gray(photo.read(view.size));
            cv::Mat diff;
            if (!previous.empty()) {
                cv::absdiff(gray,previous,diff);
                int motion=percentile(diff,0.99);
                initial.motion.add(motion);
                frame["static_diff_p99"]=motion;
            }
            previous=gray;
            cv::absdiff(gray,reference,diff);
            if (group.part.empty()) {
                int noise=percentile(diff,0.999);
                initial.noise.add(noise);
                frame["background_diff_p999"]=noise;
            } else {
                try {
                    auto measured=seed(gray,diff,cfg.at("alignment").at("segmentation"));
                    areas.add(measured.at("outer_area_px2"));
                    initial.hole.add(measured.at("hole_diameter_px"));
                    initial.contrast.add(measured.at("contrast_p10"));
                    frame["initial"]=std::move(measured);
                } catch (const std::exception& e) {
                    throw std::runtime_error(photo.file.string()+" "+e.what());
                }
            }
            frames.push_back(std::move(frame));
        }
        if (!group.part.empty()) initial.area.add(areas.median());
    }
    initial.apply(cfg,view.roi);
    if (!fs::create_directories(out)) throw std::runtime_error("输出目录已存在");
    const auto backgroundFile=out/"background.png";
    writePng(backgroundFile,background);
    cfg["background_file"]=backgroundFile.string();
    cfg["background_sha256"]=fileHash(backgroundFile);
    sources["background_sha256"]=cfg.at("background_sha256");
    writeAtomic(out/"sources.json",sources.dump(2)+"\n");

    Vision vision(cfg);
    Observations measured;
    measured.means.add(cv::mean(reference)[0]);
    size_t index=0;
    for (const auto& group:series) {
        vision.reset();
        Values areas,spans;
        for (const auto& photo:group.photos) {
            auto result=vision.observe(photo.read(view.size));
            const auto& q=result.quality;
            measured.means.add(q.at("frame_mean"));
            auto& frame=frames.at(index++);
            if (group.part.empty()) {
                measured.empty.add(q.at("foreground_ratio"));
                frame["frame_mean"]=q.at("frame_mean");
                frame["foreground_ratio"]=q.at("foreground_ratio");
                continue;
            }
            if (!result.good) throw std::runtime_error("良品定位失败 "+photo.file.string()+" "+result.reason);
            measured.record(q,view.roi);
            areas.add(q.at("outer_area_px2"));
            for (auto& span:q.at("opposite_spans_px")) spans.add(span);
            frame["observed"]=q;
        }
        // 每个实物号对参考尺寸贡献一次，避免某组连拍较多而主导参考值。
        if (!group.part.empty()) {
            measured.areas.add(areas.median());
            measured.diameters.add(spans.median());
        }
    }
    measured.apply(cfg,view.roi);
    measurements["empty_ratio_observed_max"]=measured.empty.high();
    measurements["present_ratio_observed_min"]=measured.present.low();
    measurements["reference_mean"]=cv::mean(reference)[0];
    writeAtomic(out/"measurements.json",measurements.dump(2)+"\n");
    writeAtomic(out/"station.draft.json",cfg.dump(2)+"\n");
    std::cout<<Json{{"draft",(out/"station.draft.json").string()},{"mode","capture"},
                    {"parts",series.size()-1},{"photos",frames.size()},
                    {"notice","仅根据静态空台与良品估算，未覆盖失焦、运动和遮挡"}}.dump(2)<<'\n';
}
} // namespace

int main(int argc,char** argv) try {
    std::map<std::string,iv::fs::path> paths{
        {"--config",{}},{"--calibration",{}},{"--empty",{}},{"--parts",{}},{"--out",{}}};
    const char* usage="iv_prepare --config config/station.json --calibration scaled.json "
                      "--empty empty_dir --parts parts_dir --out new_dir";
    for (int i=1;i<argc;++i) {
        std::string key=argv[i];
        if (key=="--help") {
            std::cout<<usage<<"\n空台目录至少两张原图，良品目录下至少两个实物号子目录。"
                       "每个子目录至少两张同一摆放的静态连拍，无采集记录时按文件名排序。\n";
            return 0;
        }
        if (!paths.count(key) || !paths.at(key).empty() || i+1==argc)
            throw std::invalid_argument(usage);
        paths[key]=argv[++i];
    }
    for (auto& item:paths) {
        if (item.second.empty()) throw std::invalid_argument(usage);
        item.second=iv::fs::absolute(item.second).lexically_normal();
    }
    prepare(paths.at("--config"),paths.at("--calibration"),paths.at("--empty"),
            paths.at("--parts"),paths.at("--out"));
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
