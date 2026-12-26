#pragma once
#include "common/files.hpp"

namespace iv {
// 两条算法可以拒收不同的图像，但候选的 fit/val 原始清单必须逐实物相同。
inline Json cohort(const Json& rows,const char* id,const char* part) {
    Json result=Json::object();
    if(!rows.is_array() || rows.empty()) throw std::runtime_error("缺少建库来源清单");
    for(const auto& row:rows) {
        const auto& key=row.at(id).get_ref<const std::string&>();
        if(key.empty() || result.contains(key)) throw std::runtime_error("来源清单样本号为空或重复");
        result[key]={{"part_id",row.at(part)},{"split",row.at("split")},{"sha256",row.at("sha256")}};
    }
    return result;
}

// 来源文件路径可能随发布而改变。用实物、分组与图片哈希标识同一批建库样本。
inline std::string sourceDigest(const fs::path& directory) {
    const auto samples=readJson(directory/"samples.json");
    return sha256(cohort(samples.at("samples"),"sample_id","part_id").dump());
}
}
