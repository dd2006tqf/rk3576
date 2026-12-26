#pragma once
#include "common/sample.hpp"
#include <map>
#include <set>

namespace iv::sample_detail {
using Columns=std::vector<std::string>;
using Kinds=std::set<std::string>;

extern const std::string header;
extern const fs::path pilotPath;

void require(bool valid,const std::string& error);
Columns fields(std::string line);
void validId(const std::string& id);
Kinds defects(const std::string& label,const std::string& text);
cv::Size resolution(const Json& cfg);
void validMask(const fs::path& path,cv::Size size,const std::string& label);
Json pilotRegister();
std::string contents(const fs::path& path);
Json stamp(const fs::path& file);
std::string inspect(const Sample& sample,cv::Size size,bool append);

// 先按清单校验分组和实物归属，再用图像摘要检查是否跨实物复用。
struct Index {
    Json pilots=pilotRegister();
    Sample add(const Columns& row,const std::string& recipe,bool training);
    void bind(const Sample& sample,const std::string& digest);

private:
    struct Part {
        std::string split,label,batch;
    };
    std::map<std::string,Part> parts;
    std::set<std::string> ids;
    std::map<std::string,std::string> owners;
    std::optional<bool> sealed;
};

std::vector<Sample> parse(const std::string& listing,const Json& cfg,bool training,Index& index);
} // namespace iv::sample_detail
