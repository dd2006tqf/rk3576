#include "common/files.hpp"
#include "camera/source_detail.hpp"
#include <opencv2/imgcodecs.hpp>
#ifdef IV_VIDEO
#include <opencv2/videoio.hpp>
#endif
#include <algorithm>
#include <climits>
#include <thread>
#include <cmath>
#include <fstream>
#include <iterator>

namespace iv {
namespace {
class Replay final: public Source {
    fs::path path;
    std::vector<fs::path> images;
    std::string session=uid();
    int64_t origin=0, first=-1;
    uint64_t pos=0;
    double fps=30;
    bool recorded=false;
    std::vector<int64_t> offsets;
    struct Origin {
        int64_t stamp;
        fs::path image;
        std::string hash;
        uint64_t frame;
    };
    std::vector<Origin> series;
    std::string originalSession;
    int64_t previous=-1;
    void imageTimes() {
        std::string clock,hashes;
        const bool bundle=fs::is_directory(path) && fs::is_regular_file(path/"sequence.json");
        for(const auto& image:images) {
            auto meta=image;
            meta.replace_extension(".json");
            if(!fs::is_regular_file(meta)) throw std::runtime_error("缺少图像时标 "+image.string());
            std::ifstream stream(meta,std::ios::binary);
            std::string bytes((std::istreambuf_iterator<char>(stream)),std::istreambuf_iterator<char>());
            if(stream.bad() || bytes.empty()) throw std::runtime_error("帧记录读取失败 "+meta.string());
            if(bundle) hashes+=sha256(bytes);
            auto row=Json::parse(bytes);
            if(row.contains("annotation") && row.at("annotation").is_object() &&
               row.at("annotation").value("split","")=="test")
                throw std::invalid_argument("回放序列不能使用封存件");
            std::string key=row.contains("mono_ms")?"mono_ms":"captured_ms";
            auto current=row.value("session","");
            if(series.empty()) {originalSession=current;clock=key;}
            if(originalSession!=current || clock!=key || !row.at(key).is_number_integer() ||
               row.at(key)<0 || row.at(key)>INT64_MAX/2)
                throw std::runtime_error("图像序列须来自同一会话和时钟");
            auto hash=row.value("sha256","");
            auto id=row.value("frame_id",uint64_t(0));
            if(bundle && (id!=series.size()+1 || hash.size()!=64))
                throw std::runtime_error("回放帧序号或摘要缺失");
            series.push_back({row.at(key).get<int64_t>(),image,std::move(hash),id});
        }
        if(bundle) {
            auto manifest=readJson(path/"sequence.json");
            if(manifest.at("format")!="iv-timed-frames-v1" || manifest.at("frames")!=series.size() ||
               manifest.at("metadata_sha256")!=sha256(hashes))
                throw std::runtime_error("回放帧序列有缺失或时标记录已改变");
        }
        std::sort(series.begin(),series.end(),[](const auto& a,const auto& b){return a.stamp<b.stamp;});
        images.clear();
        for(const auto& entry:series) {
            offsets.push_back(entry.stamp-series.front().stamp);
            images.push_back(entry.image);
        }
    }
#ifdef IV_VIDEO
    cv::VideoCapture video;
#endif
public:
    explicit Replay(const fs::path& file,bool fixed=false,std::vector<int64_t> times={})
        :path(file),recorded(fixed),offsets(std::move(times)) {
        if(fixed && !fs::is_directory(path) && !fs::is_regular_file(path))
            throw std::invalid_argument("回放仅接受本地录像文件或图像目录");
        if(fs::is_directory(path)) {
            for(const auto& item:fs::directory_iterator(path)) {
                auto ext=item.path().extension().string();
                if(ext==".png" || ext==".jpg" || ext==".bmp" || ext==".jpeg") images.push_back(item.path());
            }
            if(recorded) for(const auto& image:images)
                if(!fs::is_regular_file(image)) throw std::invalid_argument("回放序列包含非普通文件");
            std::sort(images.begin(),images.end());
            if(images.empty()) throw std::runtime_error("目录没有可回放图像");
        } else if(cv::haveImageReader(path.string())) images.push_back(path);
        else {
#ifdef IV_VIDEO
            if(!fs::is_regular_file(path)||!video.open(path.string())) throw std::runtime_error("无法打开录像");
            if(auto rate=video.get(cv::CAP_PROP_FPS); rate>0) fps=rate;
#else
            throw std::runtime_error("请提供图片或图片目录，此版本未链接 videoio");
#endif
        }
        if(!recorded) return;
        if(!images.empty()) {
            if(offsets.empty()) imageTimes();
            if(offsets.size()!=images.size()) throw std::invalid_argument("序列图像与时标数量不同");
        }
        for(size_t i=0;i<offsets.size();++i)
            if((!i && offsets[i]!=0) || (i && offsets[i]<=offsets[i-1]) || offsets[i]>INT64_MAX/2)
                throw std::invalid_argument("帧时标必须从 0 毫秒开始严格递增");
    }
    std::optional<Frame> next(int) override {
        Frame f;
        int64_t offset=int64_t(pos*1000/fps);
        auto input=path;
        if(!images.empty()) {
            if(pos==images.size()) return {};
            input=images[pos];
            if(!series.empty() && !series.at(pos).hash.empty()) {
                std::ifstream stream(input,std::ios::binary);
                std::string bytes((std::istreambuf_iterator<char>(stream)),std::istreambuf_iterator<char>());
                if(stream.bad() || bytes.empty() || bytes.size()>INT_MAX || sha256(bytes)!=series.at(pos).hash)
                    throw std::runtime_error("回放原图与帧摘要不符 "+input.string());
                f.bgr=cv::imdecode(cv::Mat(1,static_cast<int>(bytes.size()),CV_8UC1,bytes.data()),
                                  cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION);
            } else f.bgr=cv::imread(input.string(),cv::IMREAD_COLOR);
            if(f.bgr.empty()) throw std::runtime_error("无法读取 "+input.string());
            auto json=input;
            json.replace_extension(".json");
            if(!recorded && fs::exists(json)) {
                auto stamp=readJson(json).value("captured_ms",int64_t(-1));
                if(stamp>=0) {
                    if(first<0) first=stamp;
                    offset=stamp-first;
                }
            }
        }
#ifdef IV_VIDEO
        else {
            if(!video.read(f.bgr)) {
                if(recorded && !offsets.empty() && pos!=offsets.size())
                    throw std::runtime_error("录像提前结束，仍有未匹配的时标");
                return {};
            }
            auto pts=video.get(cv::CAP_PROP_POS_MSEC);
            if(recorded && offsets.empty()) {
                if(!std::isfinite(pts) || pts<0 || pts>=double(INT64_MAX/2))
                    throw std::runtime_error("录像没有有效 PTS，请提供 frame_offsets_ms");
                if(first<0) first=std::llround(pts);
                offset=std::llround(pts)-first;
            } else if(!recorded && pts>0) offset=int64_t(pts);
        }
#endif
        if(recorded) {
            if(!offsets.empty()) {
                if(pos>=offsets.size()) throw std::runtime_error("录像帧数超过时标数量");
                offset=offsets[pos];
            }
            if(offset<=previous) throw std::runtime_error("时标重复或倒序，请提供正确的 frame_offsets_ms");
            previous=offset;
            f.session=session;
            f.seq=++pos;
            f.mono=offset+1; // 0 是 Cycle 尚未启动的标记。
            f.metadata={{"source","recorded"},{"path",input.string()},{"offset_ms",offset}};
            if(!series.empty()) {
                const auto& origin=series.at(pos-1);
                f.metadata["original"]={{"frame_id",origin.frame},{"session",originalSession},
                                        {"timestamp_ms",origin.stamp},{"image_sha256",origin.hash}};
            }
            return f;
        }
        if(!origin) origin=monoMs();
        auto wait=origin+offset-monoMs();
        if(wait>0) std::this_thread::sleep_for(std::chrono::milliseconds(wait));
        f.session=session; f.seq=++pos; f.mono=origin+offset; f.utc=utcMs();
        f.metadata={{"source","replay"},{"path",input.string()},{"offset_ms",offset}};
        return f;
    }
};
}
std::unique_ptr<Source> openRecorded(const fs::path& input,std::vector<int64_t> offsets) {
    if(input.empty()) throw std::invalid_argument("请指定回放文件");
    return std::make_unique<Replay>(input,true,std::move(offsets));
}
std::unique_ptr<Source> source_detail::openReplay(const fs::path& input) {
    return std::make_unique<Replay>(input);
}
} // namespace iv
