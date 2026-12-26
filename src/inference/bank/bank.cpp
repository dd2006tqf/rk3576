#include "inference/bank/bank.hpp"
#include "inference/bank/bank_detail.hpp"
#include "common/files.hpp"
#include <opencv2/imgcodecs.hpp>
#include <fstream>
#include <limits>

namespace iv {
using bank_detail::Settings;
using bank_detail::SpatialBank;
using detail::featureWidth;

struct Bank::Impl {
    Settings settings;
    std::shared_ptr<detail::FeatureNet> net;
    std::unique_ptr<SpatialBank> bank;
    std::string digest,featureKey,sampleDigest;
    double threshold;

    explicit Impl(const Json& cfg,const Impl* full=nullptr) : settings(cfg) {
        const auto& s = settings;
        const auto& dir = s.directory;
        digest = fileHash(dir/"manifest.json");
        std::string expected;
        std::ifstream(dir/"manifest.sha256") >> expected;
        if (expected != digest || cfg.value("bank",Json::object()).value("package_sha256",digest) != digest)
            throw std::runtime_error("Bank manifest hash mismatch");
        auto meta = readJson(dir/"manifest.json");
        if (meta.at("schema") != 1 || meta.at("binding") != s.binding ||
            meta.at("dtype") != "<f4" || meta.at("columns") != featureWidth)
            throw std::runtime_error("Bank does not match this recipe or backend");
        const Json& hashes = meta.at("sha256");
        for (const auto& path : s.artifacts())
            if (fileHash(dir/path) != hashes.at(path).get<std::string>())
                throw std::runtime_error("Bank file hash mismatch " + path);
        const auto n = meta.at("rows").get<int64_t>();
        if (n < 1 || n > std::numeric_limits<int>::max() ||
            fs::file_size(dir/"bank.f32") != size_t(n)*featureWidth*sizeof(float))
            throw std::runtime_error("Incorrect bank byte count");
        auto limits = readJson(dir/"threshold.json");
        auto scores = readJson(dir/"scores.json");
        Json required = bank_detail::calibrate(s,scores,meta.at("counts"));
        required["scores_hash"] = hashes.at("scores.json");
        required["mask_hash"] = hashes.at("mask.png");
        if (limits != required) throw std::runtime_error("Bank threshold does not match calibration");
        threshold = limits.at("threshold").get<double>();
        auto mask = cv::imread((dir/"mask.png").string(),cv::IMREAD_UNCHANGED);
        bank = std::make_unique<SpatialBank>(mask,s.layout);
        bank->index = readJson(dir/"index.json");
        bank->rows.create(int(n),featureWidth,CV_32F);
        std::ifstream file(dir/"bank.f32",std::ios::binary);
        if (!file.read(reinterpret_cast<char*>(bank->rows.data),n*featureWidth*sizeof(float)))
            throw std::runtime_error("Failed reading bank.f32");
        bank->prepare();
        if(s.sampling=="farthest")
            bank->checkSelection(meta.at("selection"),s.seed,meta.at("counts").at("fit").at("n_valid").get<size_t>());
        featureKey=sha256(Json::array({hashes.at(s.network),hashes.at("mask.png"),s.input,meta.at("runtime"),s.layout.coordinates()}).dump());
        sampleDigest=hashes.at("samples.json").get<std::string>();
        if(full) {
            checkSubset(*full);
            net=full->net;
        } else net=detail::loadFeatures(s.backend,dir/s.network,s.input);
        if (meta.at("runtime") != net->info())
            throw std::runtime_error("Bank runtime or tensor attributes changed");
    }

    void checkSubset(const Impl& full) const {
        auto binding=settings.binding;
        binding["keep_percent"]=100;
        binding.erase("sampling");
        const auto& source=*full.bank;
        if(settings.keep!=25 || binding!=full.settings.binding || full.featureKey!=featureKey ||
           sampleDigest!=full.sampleDigest || bank->rows.rows!=source.rows.rows/4)
            throw std::runtime_error("抽样库与当前全量库的配方、特征区域或样本不同");
        int prior=-1;
        for(int i=0;i<bank->rows.rows;++i) {
            const auto& item=bank->index.at(i);
            int row=item.at("source_row").get<int>();
            if(row<=prior || row>=source.rows.rows || source.index.at(row)!=item ||
               cv::norm(bank->rows.row(i),source.rows.row(row),cv::NORM_INF)!=0)
                throw std::runtime_error("抽样向量不能追溯到全量库原始行");
            prior=row;
        }
    }
};

Bank::Bank(const Json& cfg) : impl_(std::make_unique<Impl>(cfg)) {}
Bank::Bank(const Json& cfg,const Bank& full):impl_(std::make_unique<Impl>(cfg,full.impl_.get())) {}
Bank::~Bank() = default;
std::string Bank::hash() const { return impl_->digest; }
int Bank::keepPercent() const { return impl_->settings.keep; }

Bank::Query Bank::extract(const AlignedPart& part,detail::LayerTrace* trace) {
    const auto start=Clock::now();
    auto rows=impl_->bank->geometry.extract(*impl_->net,part.bgr,trace);
    return {std::move(rows),std::chrono::duration<double,std::milli>(Clock::now()-start).count(),impl_->featureKey};
}
Scores Bank::infer(const AlignedPart& part) { return search(extract(part)); }

Scores Bank::search(const Query& query) const {
    auto& engine = *impl_;
    if(query.featureKey!=engine.featureKey || query.rows.type()!=CV_32FC1 ||
       query.rows.cols!=featureWidth || size_t(query.rows.rows)!=engine.bank->geometry.cells.size())
        throw std::invalid_argument("查询向量与当前特征库不匹配");
    auto start = Clock::now();
    auto result = engine.bank->search(query.rows);
    using Ms = std::chrono::duration<double,std::milli>;
    result.evidence["extract_ms"] = query.extractMs;
    result.evidence["search_ms"] = Ms(Clock::now()-start).count();
    result.evidence["backend"] = engine.settings.backend;
    result.evidence["package_hash"] = hash();
    result.threshold = engine.threshold;
    result.evidence["comparison"] = engine.settings.comparison();
    result.reject = engine.settings.rejects(result.score,result.threshold);
    result.evidence["rejected"]=result.reject;
    return result;
}
} // namespace iv
