#pragma once
#include "inspection/station.hpp"
#include <utility>

namespace iv {
// 工位锁内跟踪 X2 边沿和 NG 的确认时间。暂停或撤销输出不会代替操作员确认。
class AlarmAck {
    View& view;
    uint64_t lastX2=0,baseline=0;
    int64_t confirmed=0;
public:
    explicit AlarmAck(View& v):view(v) {}
    bool observeX2(uint64_t count) { return std::exchange(lastX2,count)!=count; }
    void latchNg(uint64_t count) {
        baseline=count;
        confirmed=0;
        view.ngNeedsAck=true;
    }

    // 监督线程取样后才取得工位锁。结果出现前的 X2 不能预先消音。
    enum class Press { Stale, General, NgConfirmed };
    Press press(bool physical) {
        if(!view.ngNeedsAck) return Press::General;
        if(physical && lastX2<=baseline) return Press::Stale;
        view.ngNeedsAck=false;
        confirmed=monoMs();
        return Press::NgConfirmed;
    }
    int64_t confirmedAt() const { return confirmed; }
};
} // namespace iv
