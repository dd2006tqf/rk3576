#pragma once
#include "common/types.hpp"

namespace iv::device {
struct Protocol {
    std::string file, digest, encoding, order, source, samples, samplesDigest;
    Json sampleCounts=Json::object();
    int baud=0, stop=0, slave=0, fc=0, address=0, count=0;
    char parity='N';
    double scale=0, offset=0, rangeMin=0, rangeMax=0;
    std::vector<uint32_t> invalid;

    void load(const std::string& path);
    double decode(const std::vector<uint16_t>& words) const;
    void requireUnchanged() const;
};

// 仅离线复算，允许读取未签认的候选档案，不写回 verified。
Json lightEvidence(const std::string& path);
bool supportedRtuBaud(int baud);
std::vector<uint16_t> readRegistersOnce(const std::string& port,const Protocol& protocol,int timeoutMs);
} // namespace iv::device
