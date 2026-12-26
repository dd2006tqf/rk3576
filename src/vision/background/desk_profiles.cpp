#include "common/files.hpp"
#include "vision/background/desk_profiles.hpp"
#include "vision/background/desk_sample.hpp"
#include "vision/recipe.hpp"
#include "common/config.hpp"
#include <opencv2/imgcodecs.hpp>

namespace iv {
namespace {
bool isDigest(const std::string& s) {
    return s.size()==64 && s.find_first_not_of("0123456789abcdef")==std::string::npos;
}
std::string binding(const Json& cfg) {
    auto b=visionBinding(cfg);
    b["specs"]=cfg.at("bench_specs");
    return sha256(b.dump());
}
fs::path indexFile(const Json& cfg) {return runtime(cfg)/"desks"/"profiles.json";}
}

bool deskSlot(const std::string& slot) {
    return slot=="wood" || slot=="black" || slot=="gray";
}

DeskReference readDeskReference(const fs::path& root,const Json& cfg,
                                const std::string& slot,const std::string& digest) {
    if(!bench(cfg) || !cfg.contains("bench_specs") || !deskSlot(slot) || !isDigest(digest))
        throw std::runtime_error("背景编号或摘要无效");
    const auto file=root/"desks"/(digest+".png");
    if(!fs::is_regular_file(file) || fileHash(file)!=digest)
        throw std::runtime_error("背景图缺失或摘要不符，请重新学习");
    auto image=cv::imread(file.string(),cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION);
    if(auto why=deskIssue(image,cfg);!why.empty()) throw std::runtime_error(why);
    return {slot,digest,std::move(image)};
}

Json DeskProfiles::status() const {
    Json slotsUsed=Json::array();
    for(auto it=archive.begin();it!=archive.end();++it) slotsUsed.push_back(it.key());
    return {{"active",active.slot},{"slots",slotsUsed},{"busy",false},{"progress",0},
            {"total",deskSampleCount},{"error",error},{"sha256",active.digest}};
}

DeskProfiles DeskProfiles::load(const Json& cfg) {
    DeskProfiles out;
    out.active.digest=cfg.at("background_sha256");
    try {
        auto path=indexFile(cfg);
        if(!fs::exists(path)) return out;
        auto doc=readJson(path);
        auto checksum=doc.at("sha256");
        doc.erase("sha256");
        if(checksum!=sha256(doc.dump()) || doc.at("schema")!=1 || doc.at("binding")!=binding(cfg) ||
           !doc.at("profiles").is_object())
            throw std::runtime_error("背景配置与当前相机或配方不符");
        auto& profiles=doc.at("profiles");
        for(auto it=profiles.begin();it!=profiles.end();++it)
            if(!deskSlot(it.key()) || !isDigest(it.value().get<std::string>()))
                throw std::runtime_error("背景索引无效");
        out.archive=profiles;
        const std::string id=doc.at("active");
        if(id!="factory") out.active=readDeskReference(runtime(cfg),cfg,id,profiles.at(id));
    } catch(const std::exception& e) {
        out.error=std::string("背景加载失败，请恢复原木桌或重新学习。")+e.what();
    }
    return out;
}

DeskProfiles DeskProfiles::prepare(const Json& cfg,const std::string& slot,const cv::Mat& sample) const {
    if(!bench(cfg) || !cfg.contains("bench_specs") ||
       (!deskSlot(slot) && (slot!="factory" || !sample.empty())))
        throw std::runtime_error("请选择可用的底板");
    auto next=*this;
    next.error.clear();
    if(slot=="factory") {
        next.active={"factory",cfg.at("background_sha256"),{}};
        return next;
    }
    if(!sample.empty()) {
        if(auto why=deskIssue(sample,cfg);!why.empty()) throw std::runtime_error(why);
        std::vector<uchar> bytes;
        if(!cv::imencode(".png",sample,bytes,{cv::IMWRITE_PNG_COMPRESSION,2}))
            throw std::runtime_error("空台图编码失败");
        const std::string png(bytes.begin(),bytes.end());
        const auto hash=sha256(png);
        writeAtomic(runtime(cfg)/"desks"/(hash+".png"),png);
        next.archive[slot]=hash;
    }
    if(!next.archive.contains(slot)) throw std::runtime_error("请先学习该底板");
    next.active=readDeskReference(runtime(cfg),cfg,slot,next.archive.at(slot));
    return next;
}

void DeskProfiles::commit(const Json& cfg) const {
    Json doc={{"schema",1},{"binding",binding(cfg)},{"profiles",archive},{"active",active.slot}};
    doc["sha256"]=sha256(doc.dump());
    writeAtomic(indexFile(cfg),doc.dump(2)+"\n");
}
}
