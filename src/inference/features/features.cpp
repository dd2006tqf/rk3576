#include "common/files.hpp"
#include "inference/features/features.hpp"
#include "inference/features/ort_session.hpp"
#include <opencv2/imgproc.hpp>
#include <cmath>
#ifdef IV_WITH_RKNN
#include <rknn_api.h>
#include <QLibrary>
#endif

namespace iv::detail {
namespace {
#ifdef IV_WITH_ORT
class CpuNet final : public FeatureNet {
    OrtSession session_;
public:
    CpuNet(const fs::path& model, int size)
        : FeatureNet(size,"ort"), session_(model, size, {"l2","l3"},
                                    {1,128,size/8,size/8}, {1,256,size/16,size/16}) {
        info_ = {{"runtime",OrtGetApiBase()->GetVersionString()}, {"threads",1},
                 {"input","RGB float32 NCHW"}, {"normalization","application"}};
    }

    Json tensorInfo(int) const override {
        return {{"layout","NCHW"},{"dtype","float32"},{"qnt_type",nullptr},
                {"scale",nullptr},{"zp",nullptr}};
    }

    Layers run(const cv::Mat& rgb, RunTimes* times) override {
        constexpr float mean[]{0.485f,0.456f,0.406f};
        constexpr float sd[]{0.229f,0.224f,0.225f};
        int pixels = size_ * size_;
        std::vector<float> x(3 * pixels);
        for (int i = 0; i < pixels; ++i)
            for (int c = 0; c < 3; ++c)
                x[c*pixels+i] = (rgb.data[3*i+c] / 255.f - mean[c]) / sd[c];
        auto out = session_.run(x,times);
        Layers layers;
        for (int k = 0; k < 2; ++k) {
            int side = size_ / (8 << k);
            layers[k] = cv::Mat(128 << k, side*side, CV_32F,
                                out[k].GetTensorMutableData<float>()).clone();
        }
        return layers;
    }
};
#endif

#ifdef IV_WITH_RKNN
void checkRc(int code, const char* operation) {
    if (code != RKNN_SUCC)
        throw std::runtime_error(std::string(operation) + " returned " + std::to_string(code));
}

// 仅在创建 NPU 会话时加载运行库。SDK 缺失或 ABI 不完整时仍允许 CPU 和工位 UI 启动。
struct Context {
    QLibrary library{QStringLiteral("librknnrt.so")};
    template<class Fn> Fn resolve(const char* symbol) {
        auto fn=library.resolve(symbol);
        if(!fn) throw std::runtime_error(std::string("RKNN 运行库不可用 ")+symbol+" "+
                                          library.errorString().toStdString());
        return reinterpret_cast<Fn>(fn);
    }
    decltype(&::rknn_init) init=resolve<decltype(&::rknn_init)>("rknn_init");
    decltype(&::rknn_destroy) destroy=resolve<decltype(&::rknn_destroy)>("rknn_destroy");
    decltype(&::rknn_query) query=resolve<decltype(&::rknn_query)>("rknn_query");
    decltype(&::rknn_inputs_set) inputs=resolve<decltype(&::rknn_inputs_set)>("rknn_inputs_set");
    decltype(&::rknn_run) run=resolve<decltype(&::rknn_run)>("rknn_run");
    decltype(&::rknn_outputs_get) outputs=resolve<decltype(&::rknn_outputs_get)>("rknn_outputs_get");
    decltype(&::rknn_outputs_release) release=resolve<decltype(&::rknn_outputs_release)>("rknn_outputs_release");
    rknn_context id = 0;
    ~Context() { if (id) destroy(id); }
};

class NpuNet final : public FeatureNet {
    Context ctx_;
    std::array<rknn_tensor_attr, 2> outputs_{};
    template<typename T>
    void query(rknn_query_cmd command, T& result) {
        checkRc(ctx_.query(ctx_.id, command, &result, sizeof(T)), "rknn_query");
    }

    void record(const rknn_tensor_attr& a, int channels, int side) {
        bool nchw = a.fmt == RKNN_TENSOR_NCHW;
        if ((!nchw && a.fmt != RKNN_TENSOR_NHWC) || a.n_dims != 4 || a.dims[0] != 1 ||
            int(a.dims[nchw ? 1 : 3]) != channels || int(a.dims[2]) != side ||
            int(a.dims[nchw ? 3 : 1]) != side || int(a.n_elems) != channels*side*side ||
            (a.type != RKNN_TENSOR_FLOAT16 && a.type != RKNN_TENSOR_FLOAT32 &&
             a.type != RKNN_TENSOR_INT8 && a.type != RKNN_TENSOR_UINT8))
            throw std::runtime_error(std::string("Unsupported RKNN tensor ") + a.name);
        if (a.qnt_type == RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC &&
            (!std::isfinite(a.scale) || a.scale <= 0))
            throw std::runtime_error("Invalid RKNN quantization scale");
        info_["tensors"][a.name] = {{"index",a.index}, {"layout",nchw ? "NCHW" : "NHWC"},
            {"dtype",get_type_string(a.type)}, {"qnt_type",get_qnt_type_string(a.qnt_type)},
            {"scale",a.scale}, {"zp",a.zp}, {"fl",a.fl}, {"channels",channels}, {"side",side}};
    }

public:
    NpuNet(const fs::path& model, int size) : FeatureNet(size,"rknn") {
        auto path = model.string();
        checkRc(ctx_.init(&ctx_.id, path.data(), 0, 0, nullptr), "rknn_init");
        rknn_sdk_version version{};
        query(RKNN_QUERY_SDK_VERSION, version);
        info_ = {{"runtime",version.api_version}, {"driver",version.drv_version},
                 {"input","RGB uint8 NHWC"}, {"normalization","model"}};
        rknn_input_output_num count{};
        query(RKNN_QUERY_IN_OUT_NUM, count);
        if (count.n_input != 1 || count.n_output != 2)
            throw std::runtime_error("Expected one RKNN input and two outputs");
        rknn_tensor_attr input{};
        query(RKNN_QUERY_INPUT_ATTR, input);
        if (std::string(input.name) != "input")
            throw std::runtime_error("RKNN input name must be input");
        record(input, 3, size);
        for (uint32_t i = 0; i < 2; ++i) {
            rknn_tensor_attr a{};
            a.index = i;
            query(RKNN_QUERY_OUTPUT_ATTR, a);
            int k = std::string(a.name) == "l2" ? 0 : 1;
            if ((k == 1 && std::string(a.name) != "l3") || outputs_[k].n_dims)
                throw std::runtime_error("Expected RKNN outputs l2 and l3");
            record(a, 128 << k, size / (8 << k));
            outputs_[k] = a;
        }
    }

    Json tensorInfo(int layer) const override {
        const auto& a = outputs_.at(layer);
        auto result = info_.at("tensors").at(a.name);
        if (a.qnt_type != RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC) {
            result["scale"] = nullptr;
            result["zp"] = nullptr;
        }
        if (a.qnt_type != RKNN_TENSOR_QNT_DFP) result["fl"] = nullptr;
        return result;
    }

    Layers run(const cv::Mat& rgb, RunTimes* times) override {
        rknn_input input{};
        input.buf = rgb.data;
        input.size = static_cast<uint32_t>(rgb.total() * 3);
        input.pass_through = 0;
        input.fmt = RKNN_TENSOR_NHWC;
        input.type = RKNN_TENSOR_UINT8;
        checkRc(ctx_.inputs(ctx_.id, 1, &input), "rknn_inputs_set");
        if (times) (*times)[0] = Clock::now();
        checkRc(ctx_.run(ctx_.id, nullptr), "rknn_run");
        if (times) (*times)[1] = Clock::now();
        rknn_output out[2]{};
        for (int i = 0; i < 2; ++i) {
            out[i].index = i;
            out[i].want_float = 1;
        }
        checkRc(ctx_.outputs(ctx_.id, 2, out, nullptr), "rknn_outputs_get");
        Layers layers;
        try {
            for (int k = 0; k < 2; ++k) {
                const auto& a = outputs_[k];
                const auto& data = out[a.index];
                if (!data.buf || data.size != sizeof(float)*a.n_elems)
                    throw std::runtime_error("Truncated RKNN output");
                int channels = 128 << k;
                int pixels = int(a.n_elems) / channels;
                if (a.fmt == RKNN_TENSOR_NCHW)
                    layers[k] = cv::Mat(channels,pixels,CV_32F,data.buf).clone();
                else
                    cv::transpose(cv::Mat(pixels,channels,CV_32F,data.buf), layers[k]);
            }
        } catch (...) {
            ctx_.release(ctx_.id, 2, out);
            throw;
        }
        checkRc(ctx_.release(ctx_.id, 2, out), "rknn_outputs_release");
        return layers;
    }
};
#endif
} // namespace

std::unique_ptr<FeatureNet> loadFeatures(const std::string& backend,
                                        const fs::path& model, int inputPx) {
    if (inputPx != 256 && inputPx != 512)
        throw std::runtime_error("bank.input_px must be 256 or 512");
    if (!fs::is_regular_file(model) || fs::file_size(model) < 256)
        throw std::runtime_error("Missing or incomplete feature model " + model.string());
#ifdef IV_WITH_ORT
    if (backend == "ort") return std::make_unique<CpuNet>(model,inputPx);
#endif
#ifdef IV_WITH_RKNN
    if (backend == "rknn") return std::make_unique<NpuNet>(model,inputPx);
#endif
    throw std::runtime_error("Unavailable inference backend " + backend);
}

cv::Mat featureImage(const cv::Mat& bgr,int side) {
    if (bgr.type()!=CV_8UC3 || bgr.cols!=bgr.rows ||
        (bgr.cols!=512 && bgr.cols!=256 && bgr.cols!=128))
        throw std::runtime_error("Expected an aligned BGR image or square feature tile");
    cv::Mat resized;
    cv::resize(bgr, resized, {side,side}, 0, 0, cv::INTER_AREA);
    return resized;
}

cv::Mat FeatureNet::extract(const cv::Mat& bgr, const std::vector<cv::Point>& cells,
                            LayerTrace* trace) {
    if (trace) *trace = LayerTrace{};
    using Ms = std::chrono::duration<double,std::milli>;
    Clock::time_point start, rgbReady, backendStart, poolStart;
    RunTimes times;
    if (trace) start = Clock::now();
    cv::Mat rgb;
    cv::cvtColor(featureImage(bgr,size_), rgb, cv::COLOR_BGR2RGB);
    if (!rgb.isContinuous()) rgb = rgb.clone();
    if (trace) {
        rgbReady = Clock::now();
        // Digest the common HWC bytes before backend-specific normalization.
        trace->metadata["rgb_sha256"] = sha256(std::string(
            reinterpret_cast<const char*>(rgb.data), rgb.total()*rgb.elemSize()));
        backendStart = Clock::now();
    }
    auto layers = run(rgb, trace ? &times : nullptr);
    if (trace) {
        const auto returned = Clock::now();
        // Both backends already own the converted float buffers. Retain their
        // Mat handles before validation so a non-finite result can be diagnosed.
        trace->layers = layers;
        auto& meta = trace->metadata;
        meta["backend"] = backend_;
        meta["runtime"] = info_;
        meta["input_px"] = size_;
        meta["input_ms"] = Ms((rgbReady-start)+(times[0]-backendStart)).count();
        meta["run_ms"] = Ms(times[1]-times[0]).count();
        meta["output_ms"] = Ms(returned-times[1]).count();
        meta["pool_ms"] = nullptr;
        for (int k = 0; k < 2; ++k) {
            auto& tensor = meta["tensors"][k ? "l3" : "l2"];
            tensor = tensorInfo(k);
            int side = size_ / (8 << k);
            tensor["shape_nchw"] = {1,128 << k,side,side};
            tensor["export_dtype"] = "float32";
            tensor["export_layout"] = "NCHW";
        }
        poolStart = Clock::now();
    }
    int grid = size_/8;
    cv::Mat features(int(cells.size()), featureWidth, CV_32F);
    cv::Mat pooled, upsampled;
    for (int k = 0; k < 2; ++k) {
        if (!cv::checkRange(layers[k]))
            throw std::runtime_error("Non-finite l2/l3 features");
        int side = grid >> k;
        for (int c = 0; c < layers[k].rows; ++c) {
            cv::Mat channel(side, side, CV_32F, layers[k].ptr<float>(c));
            cv::blur(channel, pooled, {3,3}, {-1,-1}, cv::BORDER_CONSTANT);
            if (k == 1)
                cv::resize(pooled, upsampled, {grid,grid}, 0, 0, cv::INTER_LINEAR);
            const auto& plane = k ? upsampled : pooled;
            for (int i = 0; i < features.rows; ++i)
                features.at<float>(i,128*k+c) = plane.at<float>(cells[i]);
        }
    }
    if (!cv::checkRange(features))
        throw std::runtime_error("Non-finite pooled features");
    if (trace) trace->metadata["pool_ms"] = Ms(Clock::now()-poolStart).count();
    return features;
}
} // namespace iv::detail
