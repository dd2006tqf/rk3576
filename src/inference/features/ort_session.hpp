#pragma once
#include "common/types.hpp"
#ifdef IV_WITH_ORT
#include <onnxruntime_cxx_api.h>
#include <algorithm>
#include <array>
#include <string_view>

namespace iv::detail {
class OrtSession {
    using Shape = std::vector<int64_t>;
    Ort::Env env_{ORT_LOGGING_LEVEL_WARNING, "IndustrialVision"};
    Ort::Session session_{nullptr};
    Shape input_;
    std::array<const char*, 2> names_;
    std::array<Shape, 2> shapes_;

    template<class T>
    static Shape shape(const T& info) {
        if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT)
            throw std::runtime_error("Expected ONNX float32 tensor");
        return info.GetShape();
    }

    void checkOutput(size_t index, Shape dims) const {
        // PatchCore exports singleton axes on its scalar and spatial outputs.
        if (std::string_view(names_[0]) == "pred_score")
            dims.erase(std::remove(dims.begin(), dims.end(), 1), dims.end());
        if (dims != shapes_[index])
            throw std::runtime_error(std::string("Unexpected shape for ") + names_[index]);
    }

public:
    OrtSession(const fs::path& path, int size, std::array<const char*, 2> names,
               Shape first, Shape second)
        : input_{1,3,size,size}, names_(names), shapes_{first,second} {
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(1);
        session_ = Ort::Session(env_, path.c_str(), options);
        Ort::AllocatorWithDefaultOptions alloc;
        if (session_.GetInputCount() != 1 || session_.GetOutputCount() != 2 ||
            std::string(session_.GetInputNameAllocated(0, alloc).get()) != "input" ||
            shape(session_.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo()) != input_)
            throw std::runtime_error("Expected ONNX input NCHW RGB and two outputs");
        std::array<bool, 2> seen{};
        for (size_t i = 0; i < 2; ++i) {
            std::string name(session_.GetOutputNameAllocated(i, alloc).get());
            size_t k = name == names_[0] ? 0 : 1;
            if (name != names_[k] || seen[k])
                throw std::runtime_error("Unexpected ONNX output " + name);
            seen[k] = true;
            checkOutput(k, shape(session_.GetOutputTypeInfo(i).GetTensorTypeAndShapeInfo()));
        }
    }

    std::vector<Ort::Value> run(std::vector<float>& input,
                                std::array<Clock::time_point,2>* times = nullptr) {
        const char* name = "input";
        auto cpu = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        auto tensor = Ort::Value::CreateTensor<float>(cpu, input.data(), input.size(),
                                                       input_.data(), input_.size());
        if (times) (*times)[0] = Clock::now();
        auto result = session_.Run(Ort::RunOptions{nullptr}, &name, &tensor, 1,
                                   names_.data(), names_.size());
        if (times) (*times)[1] = Clock::now();
        for (size_t i = 0; i < names_.size(); ++i)
            checkOutput(i, shape(result.at(i).GetTensorTypeAndShapeInfo()));
        return result;
    }
};
} // namespace iv::detail
#endif
