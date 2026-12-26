#include "common/files.hpp"
#include "inference/features/reference.hpp"
#include "inference/features/ort_session.hpp"
#include <algorithm>
#include <cmath>

namespace iv {
#ifdef IV_WITH_ORT
namespace {
constexpr int side = 256;
constexpr int plane = side*side;

Json describe(const fs::path& dir) {
    if (fs::file_size(dir/"model.onnx.data") != 210102276)
        throw std::runtime_error("Missing full metal_nut external weights");
    Json hashes;
    for (const auto* name : {"model.onnx","model.onnx.data","threshold.json"})
        hashes[name] = fileHash(dir/name);
    return {{"revision","caeded222ff9ac01324d6f6a2ca5fb053e246253"}, {"sha256",hashes},
        {"runtime",OrtGetApiBase()->GetVersionString()}, {"threads",1},
        {"input",{{"name","input"},{"shape",{1,3,side,side}},{"dtype","float32"},
                  {"preprocess","RGB /255, antialiased bilinear, NCHW"}}},
        {"outputs",{"pred_score","anomaly_map"}},{"comparison",">="}};
}

struct Filter {
    int start;
    std::vector<float> weights;
};

// Separable half-pixel bilinear filter, widening the support when downsampling.
std::vector<Filter> antialias(int length) {
    double scale = double(length)/side;
    double radius = std::max(1.0,scale);
    std::vector<Filter> taps(side);
    for (int i = 0; i < side; ++i) {
        double center = (i+0.5)*scale-0.5;
        int first = std::max(0,int(std::ceil(center-radius)));
        int last = std::min(length-1,int(std::floor(center+radius)));
        auto& tap = taps[i];
        tap.start = first;
        double sum = 0;
        for (int j = first; j <= last; ++j) {
            double weight = std::max(0.0,1.0-std::abs(center-j)/radius);
            tap.weights.push_back(float(weight));
            sum += weight;
        }
        for (auto& w : tap.weights) w = float(w/sum);
    }
    return taps;
}

std::vector<float> preprocess(const cv::Mat& bgr) {
    if (bgr.empty() || bgr.type() != CV_8UC3)
        throw std::runtime_error("Expected full BGR image");
    auto horizontal = antialias(bgr.cols);
    auto vertical = antialias(bgr.rows);
    cv::Mat tmp(bgr.rows,side,CV_32FC3);
    for (int y = 0; y < bgr.rows; ++y) {
        const auto* row = bgr.ptr<cv::Vec3b>(y);
        for (int x = 0; x < side; ++x) {
            const auto& f = horizontal[x];
            cv::Vec3f value(0,0,0);
            for (size_t k = 0; k < f.weights.size(); ++k) {
                auto pixel = row[f.start+k];
                for (int c = 0; c < 3; ++c)
                    value[c] += (pixel[2-c]/255.f)*f.weights[k];
            }
            tmp.at<cv::Vec3f>(y,x) = value;
        }
    }
    std::vector<float> tensor(plane*3);
    for (int y = 0; y < side; ++y) {
        const auto& f = vertical[y];
        for (int x = 0; x < side; ++x) {
            cv::Vec3f value(0,0,0);
            for (size_t k = 0; k < f.weights.size(); ++k)
                value += tmp.at<cv::Vec3f>(f.start+int(k),x)*f.weights[k];
            for (int c = 0; c < 3; ++c)
                tensor[c*plane+y*side+x] = std::clamp(value[c],0.f,1.f);
        }
    }
    return tensor;
}
} // namespace

struct Reference::Impl {
    double threshold;
    std::string hash;
    detail::OrtSession session;
    explicit Impl(const fs::path& dir)
        : threshold(readJson(dir/"threshold.json").at("threshold").get<double>()),
          hash(fileHash(dir/"manifest.json")),
          session(dir/"model.onnx",side,{"pred_score","anomaly_map"},{},{side,side}) {
        if (!std::isfinite(threshold) || threshold <= 0)
            throw std::runtime_error("Invalid reference threshold");
    }
};

void registerReference(const fs::path& dir) {
    if (fs::exists(dir/"manifest.json"))
        throw std::runtime_error("Reference already registered");
    writeAtomic(dir/"manifest.json",describe(dir).dump(2));
}

Reference::Reference(const fs::path& dir) {
    if (readJson(dir/"manifest.json") != describe(dir))
        throw std::runtime_error("Reference files or ONNX Runtime changed");
    impl_ = std::make_unique<Impl>(dir);
}

std::vector<float> Reference::input(const cv::Mat& fullBgr) {return preprocess(fullBgr);}
Scores Reference::infer(const cv::Mat& fullBgr) {return inferTensor(input(fullBgr));}

Scores Reference::inferTensor(std::vector<float> rgb) {
    if (rgb.size() != 3*plane ||
        !std::all_of(rgb.begin(),rgb.end(),[](float x){ return x >= 0 && x <= 1; }))
        throw std::runtime_error("Expected RGB float32 NCHW [1,3,256,256] in [0,1]");
    auto out = impl_->session.run(rgb);
    Scores result;
    result.score = out[0].GetTensorData<float>()[0];
    result.heatmap = cv::Mat(side,side,CV_32F,out[1].GetTensorMutableData<float>()).clone();
    if (!std::isfinite(result.score) || !cv::checkRange(result.heatmap))
        throw std::runtime_error("Non-finite PatchCore output");
    result.threshold = impl_->threshold;
    result.reject = result.score >= result.threshold;
    cv::Point hot;
    cv::minMaxLoc(result.heatmap,nullptr,nullptr,nullptr,&hot);
    result.evidence = {{"backend","ort"},{"hot_xy",{hot.x,hot.y}},
                       {"package_hash",impl_->hash},{"comparison",">="}};
    return result;
}
#else
struct Reference::Impl {};
[[noreturn]] static void noOrt() { throw std::runtime_error("Reference requires IV_WITH_ORT"); }
void registerReference(const fs::path&) { noOrt(); }
Reference::Reference(const fs::path&) { noOrt(); }
std::vector<float> Reference::input(const cv::Mat&) { noOrt(); }
Scores Reference::infer(const cv::Mat&) { noOrt(); }
Scores Reference::inferTensor(std::vector<float>) { noOrt(); }
#endif
Reference::~Reference() = default;
} // namespace iv
