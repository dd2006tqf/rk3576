#pragma once
#include "common/types.hpp"
namespace iv {
// The field bench build has a separate config, camera policy, storage and UI.
inline bool bench(const Json& cfg) {
#ifdef IV_ENABLE_PIXEL_BENCH
    return cfg.value("bench",false);
#else
    (void)cfg;
    return false;
#endif
}
inline bool hasCpuFallback(const Json& cfg) {
    return cfg.contains("cpu_fallback") && !cfg.at("cpu_fallback").is_null();
}
Json cpuRecipe(const Json& primary);
void checkConfig(const Json& cfg);
inline bool industrial(const Json& cfg) { return cfg.at("profile")=="industrial"; }
inline bool captureOnly(const Json& cfg) { return cfg.at("mode")=="capture"; }
inline fs::path runtime(const Json& cfg) { return cfg.at("storage").at("root").get<std::string>(); }
} // namespace iv
