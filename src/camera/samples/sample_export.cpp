#include "common/files.hpp"
#include "camera/samples/samples.hpp"
#include "camera/samples/sample_manifest.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <map>
#include <system_error>

namespace iv {
using namespace sample_detail;
namespace {
// 逐级打开固定目录，所有文件名都来自合法的 sample_id，绝不跟随清单里的任意路径。
struct SourceEntry {
    int fd=-1;
    SourceEntry(int parent,const std::string& name,bool directory,bool optional=false) {
        if(parent==-1 && optional) return;
        int flags=O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK;
        fd=::openat(parent,name.c_str(),flags|(directory?O_DIRECTORY:0));
        if(fd<0 && (!optional || errno!=ENOENT))
            throw std::system_error(errno,std::generic_category(),"无法打开采样文件 "+name);
    }
    SourceEntry(const SourceEntry&)=delete;
    ~SourceEntry(){ if(fd>=0) ::close(fd); }

    std::string bytes() const {
        struct stat info{};
        require(::fstat(fd,&info)==0 && S_ISREG(info.st_mode) && info.st_nlink<=1,
                "采样目录只允许普通文件，不能使用链接");
        std::string data;
        char block[65536];
        for(;;) {
            auto n=::read(fd,block,sizeof block);
            if(n<0 && errno==EINTR) continue;
            if(n<0) throw std::system_error(errno,std::generic_category(),"读取采样文件");
            if(!n) return data;
            data.append(block,static_cast<size_t>(n));
        }
    }
};

const std::string stationPrefix="data/station/";
const std::string stationManifest=stationPrefix+"manifest.csv";

struct BoardSamples {
    SourceEntry data{AT_FDCWD,"data",true,true};
    SourceEntry root{data.fd,"station",true,true};
    std::string listing;
    std::vector<Sample> rows;
    Index index;
    Json summary;

    explicit BoardSamples(const Json& cfg) {
        // 保存端在所有附件落盘后原子替换清单。持有打开的旧版本即可，不占用采样写锁。
        SourceEntry manifest(root.fd,"manifest.csv",false,true);
        if(manifest.fd>=0) {
            listing=manifest.bytes();
            rows=parse(listing,cfg,true,index);
        }
        summary={{"manifest_sha256",listing.empty()?std::string():sha256(listing)},
                 {"pilot_registered",index.pilots.size()},{"groups",Json::object()}};
        std::map<std::string,size_t> frames;
        for(const auto& row:rows) ++frames[row.part];
        for(const auto* split:{"pilot","fit","val"}) {
            size_t parts=0,images=0,primary=0,masks=0,ng=0,incomplete=0;
            for(const auto& row:rows) {
                if(row.split!=split) continue;
                ++images;
                if(!row.mask.empty()) ++masks;
                if(!row.primary) continue;
                ++primary;
                ++parts;
                if(row.label=="NG") ++ng;
                if(frames.at(row.part)<3) ++incomplete;
            }
            summary["groups"][split]={{"parts",parts},{"images",images},{"primary",primary},
                                       {"masks",masks},{"ng_parts",ng},{"incomplete",incomplete}};
        }
    }
};

struct SampleBundle {
    fs::path staging;
    Json files=Json::object();

    explicit SampleBundle(const fs::path& parent):staging(parent/(".iv-samples-"+uid()+".tmp")) {
        if(::mkdir(staging.c_str(),0700)!=0)
            throw std::system_error(errno,std::generic_category(),"创建样本导出临时目录");
    }
    SampleBundle(const SampleBundle&)=delete;
    ~SampleBundle() {
        if(!staging.empty()) {
            std::error_code ignored;
            fs::remove_all(staging,ignored);
        }
    }
    void add(const std::string& relative,const std::string& bytes,const std::string& digest) {
        writeAtomic(staging/relative,bytes);
        files[relative]=digest;
    }
    void publish(const fs::path& destination,const Json& summary) {
        writeAtomic(staging/"summary.json",summary.dump(2)+"\n");
        syncDir(staging/"data");
        syncDir(staging);
        if(::renameat2(AT_FDCWD,staging.c_str(),AT_FDCWD,destination.c_str(),RENAME_NOREPLACE)<0)
            throw std::system_error(errno,std::generic_category(),"发布样本目录，目标必须为新目录");
        staging.clear();
        syncDir(destination.parent_path());
    }
};

void copySample(SampleBundle& bundle,Index& index,const Sample& sample,int raw,int masks) {
    const std::string png=sample.id+".png",meta=sample.id+".json";
    const auto imagePath=stationPrefix+"raw/"+png, maskPath=stationPrefix+"masks/"+png;
    require(sample.image.string()==imagePath && (sample.mask.empty() || sample.mask.string()==maskPath),
            "仅可导出板端标准原图及掩膜路径 "+sample.id);
    auto record=SourceEntry(raw,meta,false).bytes();
    auto info=Json::parse(record);
    const auto& annotation=info.at("annotation");
    require(info.at("sample_id")==sample.id && info.at("image")==imagePath &&
            info.at("recipe").at("recipe_id")==sample.recipe && annotation.at("part_id")==sample.part &&
            annotation.at("split")==sample.split && annotation.at("label")==sample.label &&
            annotation.at("primary")==int(sample.primary),"元数据与采样清单不一致 "+sample.id);
    auto recordedMask=annotation.value("mask","");
    require((recordedMask.empty() || recordedMask==sample.mask.string()) &&
            info.value("mask",sample.mask.string())==sample.mask.string() &&
            (!sample.mask.empty() || !annotation.contains("polygons") || annotation.at("polygons").empty()),
            "外部掩膜或未登记掩膜不能随样本导出 "+sample.id);
    {
        auto image=SourceEntry(raw,png,false).bytes();
        auto digest=sha256(image);
        require(info.at("sha256")==digest,"原图与采集摘要不一致 "+sample.id);
        index.bind(sample,digest);
        bundle.add(imagePath,image,digest);
    }
    if(!sample.mask.empty()) {
        auto mask=SourceEntry(masks,png,false).bytes();
        auto digest=sha256(mask);
        require(info.contains("mask_sha256") && info.at("mask_sha256")==digest,
                "缺少有效的板端掩膜摘要 "+sample.id);
        bundle.add(maskPath,mask,digest);
    }
    bundle.add(stationPrefix+"raw/"+meta,record,sha256(record));
}
} // namespace

Json sampleSummary(const Json& cfg) {
    return BoardSamples(cfg).summary;
}

Json exportSamples(const Json& cfg,const fs::path& destination) {
    require(!destination.empty() && destination.native().find('\0')==std::string::npos,
            "请指定新的样本导出目录");
    auto target=fs::absolute(destination);
    if(target.filename().empty()) target=target.parent_path();
    require(target.filename()!="." && target.filename()!=".." && !fs::exists(fs::symlink_status(target)),
            "目标目录已存在，请选择新目录");
    BoardSamples board(cfg);
    require(!board.rows.empty(),"尚无可导出的开发样本");
    SourceEntry raw(board.root.fd,"raw",true);
    SourceEntry masks(board.root.fd,"masks",true,true);
    fs::create_directories(target.parent_path());
    SampleBundle bundle(target.parent_path());
    Json pilot=Json::array();
    for(const auto& row:board.rows) {
        copySample(bundle,board.index,row,raw.fd,masks.fd);
        if(row.split=="pilot" && row.primary)
            pilot.push_back({{"sample_id",row.id},{"part_id",row.part},{"image",row.image.string()}});
    }
    if(!pilot.empty()) {
        auto data=pilot.dump(2)+"\n";
        bundle.add("pilot-input.json",data,sha256(data));
    }
    bundle.add(stationManifest,board.listing,board.summary.at("manifest_sha256").get<std::string>());
    if(!board.index.pilots.empty()) {
        auto data=board.index.pilots.dump(2)+"\n";
        bundle.add(stationPrefix+"pilot.json",data,sha256(data));
    }
    auto& summary=board.summary;
    summary["exported_ms"]=utcMs();
    summary["recipe"]=cfg;
    summary["files"]=std::move(bundle.files);
    bundle.publish(target,summary);
    summary["path"]=target.string();
    return std::move(summary);
}
} // namespace iv
