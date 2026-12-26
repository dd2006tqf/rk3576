#pragma once
#include "common/files.hpp"
#include <opencv2/imgcodecs.hpp>
#include <fstream>
#include <iterator>
#include <set>

namespace iv::jobs {
struct Job {
    std::string part,sample;
    fs::path file;
};

inline std::string bytes(const fs::path& path) {
    std::ifstream file(path,std::ios::binary);
    if(!file) throw std::runtime_error("读取失败 "+path.string());
    return {std::istreambuf_iterator<char>(file),std::istreambuf_iterator<char>()};
}

inline std::vector<Job> readJobs(const Json& list,const fs::path& root) {
    std::vector<Job> jobs;
    std::set<std::string> parts,samples;
    if(!list.is_array() || list.empty()) throw std::invalid_argument("输入须为非空 JSON 数组");
    for(const auto& row:list) {
        if(!row.is_object() || row.size()!=3 || !row.contains("part_id") ||
           !row.contains("sample_id") || !row.contains("image"))
            throw std::invalid_argument("仅允许 part_id、sample_id、image 三个字段，不接收标签");
        Job j{row.at("part_id"),row.at("sample_id"),{}};
        if(j.part.empty() || j.sample.empty() || !parts.insert(j.part).second || !samples.insert(j.sample).second)
            throw std::invalid_argument("请为每个实物号指定唯一主图编号");
        if(!row.at("image").is_null()) {
            auto file=row.at("image").get<std::string>();
            if(file.find('\0')!=std::string::npos) throw std::invalid_argument("主图路径无效");
            if(!file.empty()) j.file=root/file;
        }
        jobs.push_back(std::move(j));
    }
    return jobs;
}

inline std::string quotedCsv(const std::string& field) {
    std::string out="\"";
    for(char c:field) {
        if(c=='"') out+='"';
        out+=c;
    }
    return out+'"';
}

inline cv::Mat load(const Job& job,Json& info) {
    if(job.file.empty() || !fs::is_regular_file(job.file)) throw std::runtime_error("未提供主图");
    auto data=bytes(job.file);
    info["image_sha256"]=sha256(data);
    if(data.empty()) throw std::runtime_error("主图为空");
    auto image=cv::imdecode(std::vector<uchar>(data.begin(),data.end()),cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION);
    if(image.empty()) throw std::runtime_error("主图读取失败");
    return image;
}

}
