#include "common/files.hpp"
#include "camera/samples/samples.hpp"
#include "camera/samples/sample_manifest.hpp"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <system_error>

namespace iv {
using namespace sample_detail;
namespace {
struct Lock {
    int fd;
    explicit Lock(const fs::path& path):fd(::open(path.c_str(),O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0640)){
        if(fd<0 || ::flock(fd,LOCK_EX|LOCK_NB)<0) {
            if(fd>=0) ::close(fd);
            throw std::runtime_error("采集目录不可写或正在使用");
        }
    }
    ~Lock(){::close(fd);}
};

std::string csv(const Columns& row) {
    std::string line;
    for(const auto& s:row) {
        if(!line.empty()) line+=',';
        line+='"';
        for(char c:s) { if(c=='"') line+='"'; line+=c; }
        line+='"';
    }
    return line+"\n";
}

cv::Mat polygons(const Json& a,cv::Size size,const Kinds& kinds) {
    if(!a.contains("polygons")) return {};
    const auto& outlines=a.at("polygons");
    require(outlines.is_array(),"polygons 应为数组");
    if(outlines.empty()) return {};
    require(a.value("mask","").empty(),"多边形和外部掩膜只能选择一种");
    cv::Mat mask=cv::Mat::zeros(size,CV_8UC1);
    Kinds painted;
    for(const auto& outline:outlines) {
        auto kind=outline.at("kind").get<std::string>();
        require(kinds.count(kind)!=0,"多边形类别与 defects 不符 "+kind);
        const auto& points=outline.at("points");
        require(points.is_array() && points.size()>=3,"多边形至少需要三个顶点");
        std::vector<cv::Point> contour;
        for(const auto& point:points) {
            require(point.is_array() && point.size()==2 && point[0].is_number_integer() &&
                    point[1].is_number_integer() && point[0]>=0 && point[0]<size.width &&
                    point[1]>=0 && point[1]<size.height,"标注点必须是原图内的整数坐标");
            contour.emplace_back(point[0].get<int>(),point[1].get<int>());
        }
        require(cv::contourArea(contour)>0,"多边形面积为零");
        // 分开填充，重叠区域也属于缺陷并集。
        cv::fillPoly(mask,std::vector<std::vector<cv::Point>>{contour},cv::Scalar(255),cv::LINE_8);
        painted.insert(kind);
    }
    require(painted==kinds,"提供多边形时须覆盖 defects 中的每一类");
    return mask;
}

std::string encoded(const cv::Mat& image) {
    std::vector<uchar> png;
    require(cv::imencode(".png",image,png,{cv::IMWRITE_PNG_COMPRESSION,2}),"无法编码采样 PNG");
    return std::string(reinterpret_cast<const char*>(png.data()),png.size());
}

// 仅回滚当前调用成功创建的文件。外部掩膜和先前已存在的文件不进入此列表。
struct Publication {
    std::vector<fs::path> created;
    bool keep=false;
    Publication(){ created.reserve(3); }
    ~Publication() {
        if(keep) return;
        for(auto it=created.rbegin();it!=created.rend();++it) ::unlink(it->c_str());
    }
    void add(const fs::path& dest,const std::string& bytes,bool final=false) {
        auto dir=dest.parent_path();
        auto temp=dir/("."+uid()+".pending");
        auto owned=dest;
        try {
            writeAtomic(temp,bytes);
            if(::renameat2(AT_FDCWD,temp.c_str(),AT_FDCWD,dest.c_str(),RENAME_NOREPLACE)<0)
                throw std::system_error(errno,std::generic_category(),"无法创建 "+dest.string());
        } catch(...) {
            ::unlink(temp.c_str());
            throw;
        }
        created.push_back(std::move(owned));
        if(final) keep=true;
        syncDir(dir);
    }
    void commit(const fs::path& manifest,const std::string& before,const std::string& after) {
        // writeAtomic 在 rename 后同步目录时仍可能抛出。仅当旧清单确定未被替换时回滚。
        try {
            writeAtomic(manifest,after);
            keep=true;
        } catch(...) {
            keep=true;
            try {
                if(before.empty()) keep=fs::exists(fs::symlink_status(manifest));
                else keep=contents(manifest)!=before;
            } catch(...) { /* 无法确认提交状态，保留样本供对账。 */ }
            throw;
        }
    }
};
} // namespace

void registerPilot(const std::string& part,const std::string& reason) {
    require(!part.empty() && part.find_first_of("\r\n") == std::string::npos &&
            part.find_first_not_of(" \t")==0 && part.find_last_not_of(" \t")==part.size()-1,
            "请填写有效的练习件实物号");
    fs::create_directories(pilotPath.parent_path());
    Lock lock(pilotPath.parent_path()/".capture.lock");
    auto current=pilotRegister();
    if(current.contains(part)) return;
    auto manifest=pilotPath.parent_path()/"manifest.csv";
    if(fs::exists(manifest)) {
        std::istringstream input(contents(manifest));
        std::string line;
        require(std::getline(input,line) && (line==header || line==header+"\r"),"采集清单表头异常");
        while(std::getline(input,line)) {
            if(line.empty() || line=="\r") continue;
            auto row=fields(line);
            require(row[1]!=part || row[3]=="pilot","已登记为正式样本，请更换练习件 "+part);
        }
    }
    // 即使随后保存照片失败，也不再把用过的调试件分配给正式集合。
    current[part]={{"first_use_ms",utcMs()},{"reason",reason}};
    writeAtomic(pilotPath,current.dump(2)+"\n");
}

fs::path saveSample(const Frame& f,const Json& cfg,const fs::path& out,const Json& a) {
    require(a.is_object(),"采样标注应为 JSON 对象");
    const bool labeled=!a.empty();
    require(!f.bgr.empty() && f.bgr.type()==CV_8UC3,"需要有效的 8 位三通道原图");
    if(labeled) require(f.bgr.size()==resolution(cfg),"采样尺寸与配方不符");
    auto id=a.value("sample_id",std::to_string(f.utc)+"_"+std::to_string(f.seq)+"_"+uid());
    validId(id);
    auto folder=labeled?out/"raw":out;
    auto file=folder/(id+".png"), meta=folder/(id+".json");
    auto manifest=out/"manifest.csv";
    fs::create_directories(out);
    Lock lock(out/".capture.lock");
    require(!fs::exists(file) && !fs::exists(meta),"样本编号已存在 "+id);
    auto bytes=encoded(f.bgr);
    auto digest=sha256(bytes);
    std::string before,listing;
    cv::Mat painted;
    fs::path mask;
    Json maskStamp=nullptr;
    if(labeled) {
        auto label=a.at("label").get<std::string>();
        auto split=a.at("split").get<std::string>();
        if(split=="test")
            require(fs::canonical(out)!=fs::weakly_canonical("data/station"),
                    "data/station 用于开发集，请为 test 指定独立目录");
        require(!fs::is_symlink(manifest) && !fs::is_symlink(folder),"采样清单和原图目录不能是符号链接");
        require(a.at("primary").is_number_integer() && (a.at("primary")==0 || a.at("primary")==1),
                "primary 请填整数 0 或 1");
        require(a.at("angle_deg").is_number() && std::isfinite(a.at("angle_deg").get<double>()),
                "angle_deg 应为有限数值");
        auto kinds=a.value("defects","");
        painted=polygons(a,f.bgr.size(),defects(label,kinds));
        mask=a.value("mask","");
        if(!painted.empty()) {
            mask=out/"masks"/(id+".png");
            require(!fs::exists(mask) && !fs::is_symlink(mask.parent_path()),"掩膜路径已占用或目录不安全");
        }
        Columns row={id,a.at("part_id").get<std::string>(),a.at("batch_id").get<std::string>(),
                     split,label,kinds,file.string(),mask.string(),f.session,
                     a.at("lighting").get<std::string>(),a.at("angle_deg").dump(),
                     cfg.at("recipe_id").get<std::string>(),a.at("primary")==1?"1":"0"};
        Index index;
        std::vector<Sample> known;
        if(fs::exists(manifest)) {
            before=contents(manifest);
            known=parse(before,cfg,false,index);
        }
        auto sample=index.add(row,row[11],false);
        // 分组冲突在读取已有照片前即拒绝，不打开封存图像。
        for(const auto& s:known) index.bind(s,inspect(s,f.bgr.size(),true));
        index.bind(sample,digest);
        if(painted.empty() && !mask.empty()) {
            maskStamp=stamp(mask);
            validMask(mask,f.bgr.size(),label);
        }
        listing=before.empty()?header+"\n":before;
        if(listing.back()!='\n') listing+='\n';
        listing+=csv(row);
    }

    Publication pending;
    pending.add(file,bytes);
    if(!painted.empty()) {
        pending.add(mask,encoded(painted));
        maskStamp=stamp(mask);
    }
    Json record={{"sample_id",id},{"session",f.session},{"frame_id",f.seq},{"captured_ms",f.utc},
                 {"mono_ms",f.mono},{"sha256",digest},{"camera",f.metadata},
                 {"recipe",cfg},{"annotation",a},{"image",file.string()}};
    if(!f.rgaCandidate.empty() && !labeled) {
        auto comparison=folder/"rga"/(id+".png");
        fs::create_directories(comparison.parent_path());
        auto bytes=encoded(f.rgaCandidate);
        pending.add(comparison,bytes);
        cv::Mat delta;
        cv::absdiff(f.bgr,f.rgaCandidate,delta);
        const auto mean=cv::mean(delta);
        record["rga_pair"]={{"candidate",comparison.string()},{"sha256",sha256(bytes)},
                            {"mean_abs_bgr",{mean[0],mean[1],mean[2]}},
                            {"max_abs",cv::norm(delta,cv::NORM_INF)}};
    }
    if(labeled) {
        if(!mask.empty()) {
            record["mask"]=mask.string();
            record["mask_sha256"]=fileHash(mask);
            require(stamp(mask)==maskStamp,"采样期间掩膜已变更");
        }
        record["capture_files"]={{"size",{f.bgr.cols,f.bgr.rows}},{"label",a.at("label")},
                                 {"image",stamp(file)},{"mask",maskStamp}};
    }
    pending.add(meta,record.dump(2)+"\n",!labeled);
    if(labeled) pending.commit(manifest,before,listing);
    return file;
}
} // namespace iv
