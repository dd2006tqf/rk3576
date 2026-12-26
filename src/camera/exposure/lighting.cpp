#include "common/files.hpp"
#include "camera/exposure/lighting.hpp"
#include "camera/samples/samples.hpp"
#include "common/config.hpp"
#include <opencv2/imgproc.hpp>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <system_error>
#include <utility>

namespace iv {
namespace {
const std::string header="image,part_id,light_id,angle_deg,repeat,exposure,gain,work_distance_mm,fov_mm,"
                         "saturation_ratio,contrast,contour_ok,visible,lux,lux_age_ms,lux_status,notes";
void need(bool valid,const std::string& why) {
    if(!valid) throw std::invalid_argument(why);
}

cv::Mat polygon(const Json& points,cv::Size size) {
    need(points.is_array() && points.size()>=3,"端面与内孔各需至少三个顶点");
    std::vector<cv::Point> contour;
    for(const auto& p:points) {
        need(p.is_array() && p.size()==2 && p[0].is_number_integer() && p[1].is_number_integer() &&
             p[0]>=0 && p[0]<size.width && p[1]>=0 && p[1]<size.height,"选区顶点超出原图");
        contour.emplace_back(p[0].get<int>(),p[1].get<int>());
    }
    need(cv::contourArea(contour)>0,"选区面积为零");
    cv::Mat mask=cv::Mat::zeros(size,CV_8U);
    cv::fillPoly(mask,std::vector<std::vector<cv::Point>>{contour},cv::Scalar(255));
    return mask;
}

cv::Rect box(const Json& xywh,const cv::Mat& face) {
    need(xywh.is_array() && xywh.size()==4,"划痕与邻近区需要两个矩形");
    for(size_t i=0;i<4;++i)
        need(xywh[i].is_number_integer() && xywh[i]>=0 && xywh[i]<=(i%2?face.rows:face.cols),
             "选框须使用原图像素坐标");
    cv::Rect r(xywh[0].get<int>(),xywh[1].get<int>(),xywh[2].get<int>(),xywh[3].get<int>());
    need(r.width>0 && r.height>0 && r.x<=face.cols-r.width && r.y<=face.rows-r.height &&
         cv::countNonZero(face(r))==r.area(),"划痕与邻近区必须完全位于端面内，避开孔与背景");
    return r;
}

Json distribution(const cv::Mat& gray,const cv::Mat& mask={}) {
    cv::Scalar mean,sd;
    cv::meanStdDev(gray,mean,sd,mask);
    std::array<int,256> bins{};
    int count=0,saturated=0;
    for(int y=0;y<gray.rows;++y) {
        auto pixels=gray.ptr<uchar>(y);
        auto selected=mask.empty()?nullptr:mask.ptr<uchar>(y);
        for(int x=0;x<gray.cols;++x) {
            if(selected && !selected[x]) continue;
            ++bins[pixels[x]];
            ++count;
            saturated+=pixels[x]>=250;
        }
    }
    need(count>0,"没有可测量的端面像素");
    return {{"pixels",count},{"mean",mean[0]},{"stddev",sd[0]},{"histogram",bins},
            {"saturation_ratio",double(saturated)/count}};
}

Json measure(const cv::Mat& bgr,const Json& m,bool focus=false) {
    need(!bgr.empty() && bgr.type()==CV_8UC3,"需要有效的三通道锁帧原图");
    cv::Mat gray;
    cv::cvtColor(bgr,gray,cv::COLOR_BGR2GRAY);
    auto face=polygon(m.at("outer"),bgr.size());
    auto hole=polygon(m.at("hole"),bgr.size());
    need(cv::countNonZero(hole & ~face)==0,"孔区必须位于外轮廓内");
    face.setTo(0,hole);
    Json result={{"face",distribution(gray,face)},{"contrast",nullptr}};
    if(focus) {
        cv::Mat lap,interior;
        cv::erode(face,interior,cv::Mat(),cv::Point(-1,-1),3);
        need(cv::countNonZero(interior)>0,"端面内缩后没有可测清晰度的区域");
        cv::Laplacian(gray,lap,CV_32F);
        cv::Scalar mean,sd;
        cv::meanStdDev(lap,mean,sd,interior);
        result["laplacian_variance"]=sd[0]*sd[0];
    }
    auto target=m.at("target").get<std::string>();
    need(target=="none" || target=="scratch" || target=="simulated","未知照明目标");
    if(target=="none") {
        for(auto key:{"scratch","adjacent","visible"})
            need(!m.contains(key) || m.at(key).is_null(),"无划痕目标时不填局部选框和可见性");
    } else {
        need(m.at("visible").is_boolean(),"请记录目标的可见性");
        auto a=box(m.at("scratch"),face), b=box(m.at("adjacent"),face);
        need((a&b).empty(),"划痕与邻近区不能重叠");
        auto scratch=distribution(gray(a)), adjacent=distribution(gray(b));
        result["contrast"]=std::abs(scratch.at("mean").get<double>()-adjacent.at("mean").get<double>())/
                           std::max(1.,adjacent.at("stddev").get<double>());
        result["scratch"]=std::move(scratch);
        result["adjacent"]=std::move(adjacent);
    }
    return result;
}

std::string cell(const Json& value) {
    if(value.is_null()) return {};
    if(value.is_boolean()) return value.get<bool>()?"1":"0";
    if(value.is_number()) return value.dump();
    const auto& text=value.get_ref<const std::string&>();
    need(text.find_first_of("\r\n")==std::string::npos && text.find('\0')==std::string::npos,
         "照明记录的文本字段须为单行");
    std::string field="\"";
    auto first=text.find_first_not_of(" \t");
    if(first!=std::string::npos && std::string("=+-@").find(text[first])!=std::string::npos)
        field+='\'';
    for(char c:text) {
        if(c=='"') field+='"';
        field+=c;
    }
    return field+'"';
}
Json optional(const Json& object,const char* key) {
    return object.contains(key)?object.at(key):Json(nullptr);
}

void directory(const fs::path& dir) {
    if(fs::create_directory(dir)) syncDir(dir.parent_path());
    need(!fs::is_symlink(dir) && fs::is_directory(dir),"照明输出路径必须为普通目录");
}
fs::path lightingRun(const Json& metadata) {
    auto run=metadata.at("run_id").get<std::string>();
    need(!run.empty() && run.size()<=96 &&
         run.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==std::string::npos,
         "实验编号限 1 至 96 位字母、数字、下划线或短横线");
    return fs::path("runs")/run;
}
struct RunLock {
    int fd;
    explicit RunLock(const fs::path& dir):fd(::open(dir.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC)) {
        if(fd<0 || ::flock(fd,LOCK_EX|LOCK_NB)<0) {
            if(fd>=0) ::close(fd);
            throw std::runtime_error("照明实验目录不可用或正由其他采集任务使用");
        }
    }
    ~RunLock(){ ::close(fd); }
};

std::string previous(const fs::path& csv,const std::string& frameId,const std::string& setting) {
    need(!fs::is_symlink(csv),"照明 CSV 不能是符号链接");
    if(!fs::exists(csv)) return header+"\n";
    need(fs::is_regular_file(csv),"照明 CSV 文件类型错误");
    std::ifstream in(csv);
    std::string line;
    need(std::getline(in,line) && line==header,"照明 CSV 表头不符，不能追加");
    std::string listing=header+"\n";
    while(std::getline(in,line)) {
        auto image=line.substr(0,line.find(','));
        need(image.find(frameId)==std::string::npos,"该锁帧已记录，请重新取帧");
        need(image.find(setting)==std::string::npos,"该实物、灯位、角度和轮次已有记录");
        listing+=line+"\n";
    }
    need(in.eof() && !in.bad(),"照明 CSV 读取失败");
    return listing;
}

// 清单最后提交。只回滚本次新建且确定未登记的附件。
struct Pending {
    fs::path photo,metadata,temp;
    bool havePhoto=false,haveMeta=false,committed=false;
    ~Pending() {
        ::unlink(temp.c_str());
        if(committed) return;
        if(haveMeta) ::unlink(metadata.c_str());
        if(havePhoto) ::unlink(photo.c_str());
    }
    void install(const fs::path& path,bool& owned) {
        if(::renameat2(AT_FDCWD,temp.c_str(),AT_FDCWD,path.c_str(),RENAME_NOREPLACE)<0)
            throw std::system_error(errno,std::generic_category(),"照明文件已存在或无法写入");
        owned=true;
    }
};
} // namespace

Json measureLighting(const cv::Mat& bgr,const Json& metadata,bool focus) {
    return measure(bgr,metadata,focus);
}

Json saveLighting(const Frame& f,const Json& cfg,const Json& m,const Json& devices) {
    auto base=lightingRun(m);
    need(!f.session.empty(),"缺少锁帧会话");
    for(auto key:{"part_id","light_id"})
        need(m.at(key).is_string() && m.at(key).get<std::string>().find_first_not_of(" \t")!=std::string::npos,
             "请填写实物号和灯位");
    need(m.at("repeat").is_number_integer() && m.at("repeat")>0 && m.at("angle_deg").is_number_integer(),
         "拍摄角度需为整数，轮次从 1 开始");
    for(auto key:{"work_distance_mm","fov_mm"})
        need(m.at(key).is_number() && m.at(key)>0 && std::isfinite(m.at(key).get<double>()),
             "工距和水平视野必须为正数");
    need(m.at("contour_ok").is_boolean(),"请记录轮廓是否完整");
    auto stats=measure(f.bgr,m);
    registerPilot(m.at("part_id").get<std::string>(),"lighting");
    auto frameId=sha256(Json::array({f.session,f.seq}).dump());
    auto setting=sha256(Json::array({m.at("part_id"),m.at("light_id"),m.at("angle_deg"),m.at("repeat")}).dump());
    auto csv=base/"lighting.csv", raw=base/"raw";
    auto stem=frameId+"-"+setting;
    auto image=raw/(stem+".png"), meta=raw/(stem+".json");
    const auto& saturation=stats.at("face").at("saturation_ratio");
    auto controls=optional(f.metadata,"controls");
    auto status=devices.value("lux_status","UNCONFIGURED");
    bool configured=status!="UNCONFIGURED";
    Json fields=Json::array({m.at("part_id"),m.at("light_id"),m.at("angle_deg"),m.at("repeat"),
        optional(controls,"exposure_absolute"),optional(controls,"gain"),
        m.at("work_distance_mm"),m.at("fov_mm"),saturation,stats.at("contrast"),m.at("contour_ok"),
        optional(m,"visible"),configured?optional(devices,"lux"):Json(nullptr),
        configured?optional(devices,"lux_age_ms"):Json(nullptr),status,m.value("notes","")});
    auto row=image.string();
    for(const auto& value:fields) row+=","+cell(value);
    directory("runs");
    directory(base);
    RunLock lock(base);
    directory(raw);
    auto listing=previous(csv,frameId,setting);
    Pending files{image,meta,base/("."+uid()+".pending")};
    writePng(files.temp,f.bgr);
    files.install(image,files.havePhoto);
    Json record={{"image",image.string()},{"sha256",fileHash(image)},{"width",f.bgr.cols},{"height",f.bgr.rows},
                 {"session",f.session},{"frame_id",f.seq},{"captured_ms",f.utc},{"mono_ms",f.mono},
                 {"camera",f.metadata},{"recipe",cfg},{"metadata",m},{"devices",devices},{"measurements",stats}};
    writeAtomic(files.temp,record.dump(2)+"\n");
    files.install(meta,files.haveMeta);
    syncDir(raw);
    writeAtomic(files.temp,listing+row+"\n");
    fs::rename(files.temp,csv);
    files.committed=true;
    syncDir(base);
    return {{"path",image.string()},{"contrast",stats.at("contrast")},{"saturation_ratio",saturation}};
}
namespace {
Json sweepSetup(const Frame& frame,const Json& devices) {
    const auto& light=devices.at("light");
    const auto& status=devices.at("lux_status");
    need(devices.at("camera_session")==frame.session && devices.at("frame_id")==frame.seq &&
         devices.at("mono_ms")==frame.mono,"照度快照与图像不匹配");
    // 旧配方越界也是真实读数。复测按新填的图像质量要求判断。
    need(devices.at("lux_fresh")==true && (status=="OK" || status=="NO_LIMITS" || status=="OUT_OF_RANGE") &&
         devices.at("lux").is_number() && std::isfinite(devices.at("lux").get<double>()) && devices.at("lux")>=0 &&
         devices.at("lux_sample_ms").is_number_integer() && devices.at("lux_sample_ms")>0 &&
         light.at("mono_ms").is_number_integer() && light.at("mono_ms")>0 &&
         devices.at("lux_age_ms")==frame.mono-light.at("mono_ms").get<int64_t>() &&
         devices.at("lux_age_ms")>=0 && devices.at("lux_age_ms")<2000 &&
         light.at("error")=="" && !light.at("session").get<std::string>().empty() &&
         light.at("reads").is_number_integer() && light.at("reads")>0,
         "需要有效照度与时间戳，请检查采集配方和探头，恢复后重新锁帧");

    const auto& camera=frame.metadata;
    need(!frame.session.empty() && camera.contains("controls") && camera.contains("controls_mono_ms") &&
         camera.at("width")==frame.bgr.cols && camera.at("height")==frame.bgr.rows &&
         std::abs(frame.mono-camera.at("controls_mono_ms").get<int64_t>())<2000,
         "相机参数缺失或回读已过期");
    const auto& c=camera.at("controls");
    need(c.contains("exposure_absolute") && c.at("exposure_absolute").is_number_integer() &&
         c.contains("gain") && c.at("gain").is_number_integer() &&
         c.value("exposure_auto",1)==1 && !c.value("autogain",0) &&
         !c.value("focus_auto",0) && !c.value("white_balance_auto",0),
         "请先固定曝光、增益、焦点和白平衡，并确认可回读曝光和增益");
    return {{"camera_session",frame.session},{"identity",camera.at("identity")},
            {"width",frame.bgr.cols},{"height",frame.bgr.rows},{"format",camera.at("format")},
            {"controls",c},{"light_session",light.at("session")},{"port",light.at("port")},
            {"slave_id",light.at("slave_id")},{"protocol_sha256",light.at("protocol_sha256")},
            {"sample_log_sha256",light.at("sample_log_sha256")},{"errors",light.at("errors")}};
}

void keepFrame(const fs::path& dir,const Frame& frame,const Json& devices,const Json& stats,const Json& cfg) {
    auto stem=std::to_string(frame.seq);
    auto image=dir/(stem+".png");
    auto reserve=cfg.at("storage").at("min_free_mib").get<uint64_t>()*1048576;
    need(fs::space(dir).available>reserve+frame.bgr.total()*frame.bgr.elemSize()+1048576,
         "照度原图目录空间不足，已停止复测");
    writePng(image,frame.bgr);
    Json record={{"image",image.filename().string()},{"sha256",fileHash(image)},
                 {"session",frame.session},{"frame_id",frame.seq},{"captured_ms",frame.utc},
                 {"mono_ms",frame.mono},{"camera",frame.metadata},{"devices",devices},
                 {"recipe_version",cfg.at("version")},{"measurements",stats}};
    writeAtomic(dir/(stem+".json"),record.dump(2)+"\n");
}
} // namespace

LightingSweep::LightingSweep(const Frame& ref,Json metadata,Json cfg,Json limits)
    :recipe(std::move(cfg)),regions(std::move(metadata)),criteria(std::move(limits)) {
    need(captureOnly(recipe) && !industrial(recipe),"照度复测仅限 vision 采集模式");
    need(regions.at("target")!="none" && regions.at("contour_ok")==true && regions.at("visible")==true,
         "请在目标可见、轮廓完整的练习件上固定选区");
    auto devices=std::move(regions.at("devices"));
    regions.erase("devices");
    baseline=sweepSetup(ref,devices);
    auto stats=measure(ref.bgr,regions,true);
    poll=recipe.at("light").at("poll_ms").get<int>();
    maxGap=std::min({2*poll,2000,recipe.at("light").at("stale_ms").get<int>()});
    need(poll<maxGap,"轮询周期过长，请使用短于 2 秒的照度轮询周期");
    auto run=lightingRun(regions);
    registerPilot(regions.at("part_id").get<std::string>(),"lux_sweep");
    directory("runs");
    directory(run);
    root=run/("lux-"+uid());
    need(fs::create_directory(root),"无法创建独立的照度复测目录");
    syncDir(run);
    Json setup={{"recipe",recipe},{"pilot",regions},{"baseline",baseline},{"criteria",criteria},
                {"reference_frame",ref.seq},{"step_duration_ms",durationMs},{"max_gap_ms",maxGap},
                {"order","1..N,N..1"},{"focus","laplacian_variance_face_eroded_3px"}};
    writeAtomic(root/"setup.json",setup.dump(2)+"\n");
    keepFrame(root,ref,devices,stats,recipe);
}

void LightingSweep::begin() {
    int n=criteria.at("levels"),i=int(rows.size());
    need(i<2*n,"本次复测已完成");
    step=root/("step-"+std::to_string(i+1));
    directory(step);
    started=monoMs();
    current={{"step",i+1},{"direction",i<n?"up":"down"},{"level",i<n?i+1:2*n-i},
             {"start_mono_ms",started},{"samples",0},{"coverage_ms",0}};
}

int LightingSweep::observe(const Frame& frame,const Json& devices,const Json& cfg) {
    need(cfg==recipe && sweepSetup(frame,devices)==baseline,
         "配方、相机参数或设备会话已变化，需重新锁帧复测");
    auto sampled=devices.at("light").at("mono_ms").get<int64_t>();
    auto reads=devices.at("light").at("reads").get<uint64_t>();
    int count=current.at("samples");
    need(monoMs()-(count?lastLight:started)<2*maxGap,"等待新读数超时，采样覆盖不足");
    if(!count && sampled<=started) return 0;
    if(count && reads==lastRead && sampled==lastLight) return current.at("coverage_ms").get<int>();
    if(count) {
        need(reads==lastRead+1 && sampled>lastLight && sampled-lastLight<maxGap &&
             frame.seq>lastSeq && frame.mono>lastImage && frame.mono-lastImage<maxGap,
             "照度或图像采样不连续，本次复测不能用于选窗");
    } else {
        need(sampled-started<maxGap,"首个有效读数到达过晚");
        firstLight=sampled;
        firstImage=frame.mono;
    }
    auto stats=measure(frame.bgr,regions,true);
    keepFrame(step,frame,devices,stats,recipe);
    lastSeq=frame.seq;
    lastRead=reads;
    lastImage=frame.mono;
    lastLight=sampled;
    auto update=[&](const char* name,double value,bool takeMax) {
        if(!count || (takeMax?value>current.at(name):value<current.at(name))) current[name]=value;
    };
    update("low_lx",devices.at("lux"),false);
    update("high_lx",devices.at("lux"),true);
    update("saturation_ratio_max",stats.at("face").at("saturation_ratio"),true);
    update("laplacian_variance_min",stats.at("laplacian_variance"),false);
    update("contrast_min",stats.at("contrast"),false);
    int coverage=int(std::min(lastImage-firstImage,lastLight-firstLight));
    current["coverage_ms"]=coverage;
    current["samples"]=count+1;
    return coverage;
}

Json LightingSweep::candidate() const {
    int n=criteria.at("levels");
    double margin=criteria.at("margin_lx"),previous=-1,lower=0,width=0;
    int first=-1;
    Json best=nullptr;
    for(int i=0;i<n;++i) {
        auto& up=rows.at(i);
        auto& down=rows.at(2*n-i-1);
        double low=std::min(up.at("low_lx"),down.at("low_lx"));
        double high=std::max(up.at("high_lx"),down.at("high_lx"));
        if(low<=previous)
            return {{"candidate_lx",nullptr},{"reason","档间实测照度交叠或顺序不符，请调整档距后复测"}};
        previous=high;
        if(!up.at("pass").get<bool>() || !down.at("pass").get<bool>()) {
            first=-1;
            continue;
        }
        // 同档取双向极值，连续合格段用低档峰值与高档谷值内收。
        if(first<0) {
            first=i;
            lower=high+margin;
        } else if(low-margin<low && low-margin-lower>width) {
            width=low-margin-lower;
            best={{"candidate_lx",{lower,low-margin}},{"levels",{first+1,i+1}}};
        }
    }
    if(best.is_null())
        return {{"candidate_lx",nullptr},{"reason","没有连续两档双向合格，或内收后没有剩余区间"}};
    return best;
}

Json LightingSweep::finish() {
    need(current.at("coverage_ms")>=durationMs &&
         current.at("samples")>=(durationMs+poll-1)/poll+1,"有效照度和图像未连续覆盖 30 秒");
    current["pass"]=current.at("saturation_ratio_max")<=criteria.at("saturation_ratio_max") &&
                    current.at("laplacian_variance_min")>=criteria.at("laplacian_variance_min") &&
                    current.at("contrast_min")>=criteria.at("contrast_min");
    writeAtomic(step/"step.json",current.dump(2)+"\n");
    rows.push_back(current);
    Json result={{"row",current}};
    if(int(rows.size())==2*criteria.at("levels").get<int>()) {
        auto report=candidate();
        report.update({{"steps",rows},{"criteria",criteria},{"target",regions.at("target")},
                       {"recommendation_only",true},{"recipe_version",recipe.at("version")},
                       {"method","widest consecutive passing levels, first peak + margin to last trough - margin"}});
        writeAtomic(root/"window.json",report.dump(2)+"\n");
        result["report"]=std::move(report);
    }
    return result;
}

void LightingSweep::abort(const std::string& reason,const Json& devices) const {
    Json record={{"candidate_lx",nullptr},{"reason",reason},{"steps",rows},
                 {"incomplete",current},{"devices",devices},{"mono_ms",monoMs()}};
    writeAtomic(root/"aborted.json",record.dump(2)+"\n");
}
} // namespace iv
