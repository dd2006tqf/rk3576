#include "common/files.hpp"
#include "camera/samples/samples.hpp"
#include "camera/samples/sample_manifest.hpp"
#include <opencv2/imgcodecs.hpp>
#include <sys/stat.h>
#include <cmath>
#include <fstream>
#include <sstream>

namespace iv::sample_detail {
const std::string header="sample_id,part_id,batch_id,split,label,defects,image,mask,session,lighting,angle_deg,recipe_id,primary";
const fs::path pilotPath="data/station/pilot.json";

void require(bool valid,const std::string& error) {
    if(!valid) throw std::runtime_error(error);
}

Columns fields(std::string line) {
    if(!line.empty() && line.back()=='\r') line.pop_back();
    Columns row(1);
    bool quoted=false,closed=false;
    for(size_t i=0;i<line.size();++i) {
        char c=line[i];
        if(quoted) {
            if(c!='"') row.back()+=c;
            else if(i+1<line.size() && line[i+1]=='"') {row.back()+=c; ++i;}
            else {quoted=false;closed=true;}
        } else if(c==',') {
            row.emplace_back();
            closed=false;
        } else if(c=='"' && row.back().empty() && !closed) quoted=true;
        else {
            require(!closed && c!='"',"清单引号格式错误");
            row.back()+=c;
        }
    }
    require(!quoted && row.size()==13,"清单列格式错误");
    return row;
}

void validId(const std::string& id) {
    require(!id.empty() && id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==std::string::npos,
            "样本编号仅允许字母、数字、下划线和短横线");
}

Kinds defects(const std::string& label,const std::string& text) {
    if(label=="OK") {
        require(text.empty(),"良品不能指定缺陷类别");
        return {};
    }
    require(label=="NG" && !text.empty(),"NG 必须提供 defects，良品填 OK");
    Kinds result;
    size_t pos=0;
    for(;;) {
        auto end=text.find('|',pos);
        auto kind=text.substr(pos,end-pos);
        require((kind=="scratch" || kind=="dent" || kind=="chip") && result.insert(kind).second,
                "缺陷类别应由 scratch、dent、chip 去重后用 | 分隔");
        if(end==std::string::npos) return result;
        pos=end+1;
    }
}

cv::Size resolution(const Json& cfg) {
    const auto& camera=cfg.at("camera");
    return {camera.at("width").get<int>(),camera.at("height").get<int>()};
}

void validMask(const fs::path& path,cv::Size size,const std::string& label) {
    auto mask=cv::imread(path.string(),cv::IMREAD_UNCHANGED);
    require(!mask.empty() && mask.type()==CV_8UC1 && mask.size()==size &&
            cv::countNonZero((mask!=0)&(mask!=255))==0,"掩膜必须是原图尺寸、单通道 0/255 图 "+path.string());
    require((cv::countNonZero(mask)>0)==(label=="NG"),"掩膜前景与良品或缺陷标签不一致 "+path.string());
}

Json pilotRegister() {
    if(!fs::exists(fs::symlink_status(pilotPath))) return Json::object();
    require(fs::is_regular_file(fs::symlink_status(pilotPath)),"练习件登记表须为普通文件");
    auto ids=readJson(pilotPath);
    require(ids.is_object(),"练习件登记表损坏");
    return ids;
}

Sample Index::add(const Columns& r,const std::string& recipe,bool training) {
    for(const auto& field:r)
        require(field.find_first_of("\n\r") == std::string::npos &&
                field.find('\0')==std::string::npos,"清单字段不能包含换行或空字符");
    for(int i:{1,2,6,8,9,11})
        require(!r[i].empty() && r[i].find_first_not_of(" \t")==0 &&
                r[i].find_last_not_of(" \t")==r[i].size()-1,"清单必填字段为空或含首尾空格 "+r[0]);
    validId(r[0]);
    require(ids.insert(r[0]).second && (r[12]=="1" || r[12]=="0") && r[11]==recipe,
            "重复编号、主图标记或配方错误 "+r[0]);
    size_t used=0;
    double angle=std::stod(r[10],&used);
    require(std::isfinite(angle) && used==r[10].size(),"角度必须为有限数值 "+r[0]);
    Sample sample{r[0],r[1],r[3],r[4],r[11],r[6],r[7],r[12]=="1",angle,r[9]};
    bool test=sample.split=="test";
    require(test || sample.split=="pilot" || sample.split=="fit" || sample.split=="val",
            "未知分组 "+sample.split);
    require(!test || !training,"建库不能使用封存清单");
    require(sample.split=="pilot" || !pilots.contains(sample.part),
            "该实物已用于调试，只能划入 pilot 组 "+sample.part);
    require(!sealed || *sealed==test,"test 必须保存在独立的封存目录");
    sealed=test;
    defects(sample.label,r[5]);
    require(test || sample.split=="pilot" || sample.label=="OK","fit 和 val 仅接受良品");
    auto entry=parts.emplace(sample.part,Part{sample.split,sample.label,r[2]});
    const auto& part=entry.first->second;
    require(part.split==sample.split && part.label==sample.label && part.batch==r[2],
            "同一实物不能变更分组、标签或批次 "+sample.part);
    require(entry.second==sample.primary,"每颗实物首次必须为主图，后续只能复拍 "+sample.part);
    return sample;
}

void Index::bind(const Sample& sample,const std::string& digest) {
    auto entry=owners.emplace(digest,sample.part);
    require(entry.first->second==sample.part,"不同实物或分组重复使用同一张图 "+sample.id);
}

std::string contents(const fs::path& path) {
    std::ifstream input(path,std::ios::binary);
    require(input.is_open(),"无法打开清单 "+path.string());
    std::ostringstream buffer;
    buffer<<input.rdbuf();
    require(!input.bad() && !buffer.fail(),"无法完整读取清单 "+path.string());
    return buffer.str();
}

// 采样时只复用本工具保存过、文件身份和时间均未变动的检查结果。
Json stamp(const fs::path& file) {
    struct stat info{};
    if(::stat(file.c_str(),&info)<0 || !S_ISREG(info.st_mode))
        throw std::runtime_error("样本文件不存在或不是普通文件 "+file.string());
    return Json::array({info.st_dev,info.st_ino,info.st_size,info.st_mtim.tv_sec,info.st_mtim.tv_nsec,
                        info.st_ctim.tv_sec,info.st_ctim.tv_nsec});
}

std::string inspect(const Sample& sample,cv::Size size,bool append) {
    auto meta=sample.image;
    meta.replace_extension(".json");
    if(append && fs::is_regular_file(meta)) {
        auto info=readJson(meta);
        if(info.contains("capture_files") && info.at("sample_id")==sample.id) {
            const auto& files=info.at("capture_files");
            if(files.at("size")==Json::array({size.width,size.height}) && files.at("label")==sample.label &&
               files.at("image")==stamp(sample.image) &&
               (sample.mask.empty()?files.at("mask").is_null():files.at("mask")==stamp(sample.mask)))
                return info.at("sha256").get<std::string>();
        }
    }
    auto image=cv::imread(sample.image.string(),cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION);
    require(!image.empty() && image.size()==size,"图像尺寸或内容无效 "+sample.id);
    if(!sample.mask.empty()) validMask(sample.mask,size,sample.label);
    return fileHash(sample.image);
}

std::vector<Sample> parse(const std::string& listing,const Json& cfg,bool training,Index& index) {
    std::istringstream input(listing);
    std::string line;
    require(std::getline(input,line) && (line==header || line==header+"\r"),"缺少标准样本清单表头");
    std::vector<Sample> rows;
    auto recipe=cfg.at("recipe_id").get<std::string>();
    while(std::getline(input,line)) {
        if(line.empty() || line=="\r") continue;
        rows.push_back(index.add(fields(line),recipe,training));
    }
    require(!input.bad(),"清单读取错误");
    return rows;
}

namespace {
enum class Selection { All,Training,Development };
std::vector<Sample> selectedRows(const fs::path& path,const Json& cfg,Selection selection) {
    Index index;
    // 先检查整份清单的分组，再访问其中的图片。
    auto rows=parse(contents(path),cfg,selection!=Selection::All,index);
    std::vector<Sample> selected;
    const auto size=resolution(cfg);
    for(auto& row:rows) {
        index.bind(row,inspect(row,size,false));
        if(selection!=Selection::Training || (row.primary && (row.split=="fit" || row.split=="val")))
            selected.push_back(std::move(row));
    }
    require(!selected.empty(),"无法读取有效样本");
    return selected;
}
} // namespace
} // namespace iv::sample_detail

namespace iv {
using namespace sample_detail;

std::vector<Sample> readManifest(const fs::path& path,const Json& cfg,bool training) {
    return selectedRows(path,cfg,training?Selection::Training:Selection::All);
}

std::vector<Sample> readDevelopmentViews(const fs::path& path,const Json& cfg) {
    return selectedRows(path,cfg,Selection::Development);
}
} // namespace iv
