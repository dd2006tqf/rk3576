#pragma once
#include "common/sample.hpp"

namespace iv {
std::vector<Sample> readManifest(const fs::path& path, const Json& cfg, bool training);
// 仅供离线开发对照。保留主图和复拍，拒绝载入封存组。
std::vector<Sample> readDevelopmentViews(const fs::path& path,const Json& cfg);

Json sampleSummary(const Json& cfg);
Json exportSamples(const Json& cfg,const fs::path& destination);
void registerPilot(const std::string& part,const std::string& reason);
fs::path saveSample(const Frame& frame,const Json& config,const fs::path& out,
                    const Json& annotation=Json::object());
} // namespace iv
