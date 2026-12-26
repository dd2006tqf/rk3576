#pragma once
#include "common/types.hpp"

namespace iv {
class Health {
public:
    enum Loop { Ui, Controller, Writer, Inference };
    Health();
    ~Health();

    // 每个循环自行应答。写入或推理开始时传 true，结束时恢复空闲。
    void pulse(Loop loop, bool inFlight=false);
    std::string tick(bool ready,const std::string& stalled);
    Json json() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
