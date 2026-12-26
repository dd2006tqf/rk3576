#pragma once
#include "common/types.hpp"

namespace iv {
struct DeskReference {
    std::string slot="factory",digest;
    cv::Mat bgr;
};
bool deskSlot(const std::string& slot);
DeskReference readDeskReference(const fs::path& root,const Json& cfg,
                                const std::string& slot,const std::string& digest);

// The operator's presence reference is independent of the signed-off
// inspection templates. Old images remain available for historical replay.
struct DeskProfiles {
    DeskReference active;
    Json archive=Json::object();
    std::string error;
    Json status() const;
    static DeskProfiles load(const Json& cfg);
    DeskProfiles prepare(const Json& cfg,const std::string& slot,const cv::Mat& sample) const;
    void commit(const Json& cfg) const;
};
}
