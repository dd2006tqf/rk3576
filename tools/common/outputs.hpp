#pragma once
#include "common/files.hpp"

namespace iv {
inline void saveEvidenceImage(const fs::path& dir,Json& record,const char* name,const cv::Mat& mat) {
    if(mat.empty()) return;
    writePng(dir/name,mat);
    record["sha256"][name]=fileHash(dir/name);
}
inline void saveInputImages(const fs::path& dir,Json& record,const cv::Mat& raw,const Result& r) {
    saveEvidenceImage(dir,record,"raw.png",raw);
    saveEvidenceImage(dir,record,"pose.png",r.pose);
    saveEvidenceImage(dir,record,"aligned.png",r.aligned);
}
// 离线批处理和时序回放共享证据格式。每个输出目录只写入一件。
inline void saveOutputs(const fs::path& dir,const cv::Mat& raw,const Result& r,Json& record) {
    if(!fs::create_directories(dir)) throw std::runtime_error("输出目录已存在 "+dir.string());
    if(!record.contains("shared_input")) saveInputImages(dir,record,raw,r);
    saveEvidenceImage(dir,record,"overlay.png",r.overlay);
    saveEvidenceImage(dir,record,"difference.png",r.difference);
    auto heat=[&](const char* file,const cv::Mat& map) {
        if(map.empty()) return;
        auto m=map.isContinuous()?map:map.clone();
        writeAtomic(dir/file,std::string(reinterpret_cast<const char*>(m.data),m.total()*sizeof(float)));
        record["map_shape"]={m.rows,m.cols};
        record["sha256"][file]=fileHash(dir/file);
    };
    heat("map.f32",r.heatmap);
    heat("rules_map.f32",r.rulesHeatmap);
    record["decision"]=name(r.decision);
    record["reason"]=r.reason;
    record["score"]=r.score?Json(*r.score):Json(nullptr);
    record["threshold"]=r.threshold?Json(*r.threshold):Json(nullptr);
    record["evidence"]=r.evidence;
    writeAtomic(dir/"record.json",record.dump(2)+"\n");
}
}
