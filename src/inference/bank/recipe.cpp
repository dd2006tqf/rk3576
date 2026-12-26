#include "inference/bank/bank.hpp"
#include "inference/bank/bank_detail.hpp"
#include "vision/recipe.hpp"
#include <limits>

namespace iv::bank_detail {
Settings::Settings(const Json& cfg) : layout(cfg.at("bank")) {
    static_assert(sizeof(float)==4 && std::numeric_limits<float>::is_iec559);
    uint16_t marker = 1;
    if (*reinterpret_cast<unsigned char*>(&marker) != 1)
        throw std::runtime_error("bank.f32 requires a little endian host");
    directory = cfg.at("model_dir").get<std::string>();
    backend = cfg.at("backend").get<std::string>();
    if (backend != "ort" && backend != "rknn")
        throw std::runtime_error("Expected ort or rknn");
    network = backend == "ort" ? "features.onnx" : "features.rknn";
    const auto& b = cfg.at("bank");
    input = b.value("input_px",256);
    band = b.value("edge_band_px",8);
    keep = b.value("keep_percent",100);
    sampling = b.value("sampling",keep==25?"stratified":"full");
    minFit = b.value("min_fit",1);
    minVal = b.value("min_val",2);
    seed = b.value("seed",3576u);
    method = b.value("method","MAD");
    if (directory.empty() || band < 0 || band >= detail::TileLayout::canvas/2 || (keep != 25 && keep != 100) ||
        (keep==100 ? sampling!="full" : sampling!="stratified" && sampling!="farthest") ||
        minFit < 1 || minVal < 2 || (method != "MAD" && method != "Q95"))
        throw std::runtime_error("Invalid bank configuration");
    binding = {{"vision",visionBinding(cfg)}, {"backend",backend}, {"input_px",input},
               {"edge_band_px",band}, {"keep_percent",keep}, {"seed",seed},
               {"method",method}, {"min_fit",minFit}, {"min_val",minVal},
               {"resize","INTER_AREA RGB"}, {"mean",{0.485,0.456,0.406}},
               {"std",{0.229,0.224,0.225}}, {"pool","3x3 zero pad 1 stride 1"},
               {"layers",{"l2","l3"}}, {"metric","max_min_L2"}};
    layout.bind(binding);
    // 旧包用 keep_percent 区分全量和分层。只有最远点包需要追加标识。
    if(sampling=="farthest") binding["sampling"]=sampling;
}

std::array<std::string,7> Settings::artifacts() const {
    return {"mask.png","bank.f32","index.json","samples.json","scores.json","threshold.json",network};
}
} // namespace iv::bank_detail

namespace iv {
Json bankBinding(const Json& cfg) { return bank_detail::Settings(cfg).binding; }

Json sampledRecipe(Json cfg,const fs::path& directory,const std::string& sampling) {
    cfg["model_dir"]=directory.string();
    auto& bank=cfg["bank"];
    bank["keep_percent"]=25;
    bank["sampling"]=sampling;
    bank.erase("package_sha256");
    return cfg;
}
} // namespace iv
