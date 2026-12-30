#include "inspection/cycle/cycle.hpp"
#include <cmath>
#include <iostream>
#include <string>

using namespace iv;

namespace {

int failures = 0;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::cerr << __FILE__ << ":" << __LINE__ << " CHECK failed: " #cond "\n"; \
            ++failures;                                                             \
        }                                                                           \
    } while (0)

Json quality(const std::string& spec) { return Json{{"spec_id", spec}}; }

Json notchQuality(const std::string& spec, double angle, double opening, double sx, double sy) {
    Json q = quality(spec);
    q["through_notch"] = {{"angle_deg", angle}, {"opening_px", opening}, {"start_px", {sx, sy}}};
    q["center_px"] = {200.0, 200.0};
    return q;
}

Frame frame(int64_t mono, const std::string& session = "s1") {
    Frame f;
    f.session = session;
    f.mono = mono;
    f.utc = mono;
    return f;
}

Observation emptyObs() {
    Observation ob;
    ob.empty = true;
    return ob;
}

Observation partObs(const std::string& spec = "small", bool good = true) {
    Observation ob;
    ob.present = true;
    ob.single = true;
    ob.good = good;
    if (good) ob.part = AlignedPart{};
    ob.quality = quality(spec);
    return ob;
}

DeviceSnapshot visualDev() {
    DeviceSnapshot d;  // industrial=false 的视觉档，available() 恒为 true
    return d;
}

Json gate() {
    return Json{{"clear_frames", 5}, {"stable_frames", 3}, {"max_gap_ms", 250}, {"quality_timeout_ms", 2000}};
}

void testPartSignature() {
    // 无缺口：只比较规格
    PartSignature a(quality("small")), b(quality("small")), c(quality("large"));
    CHECK(a.matches(b));
    CHECK(!a.matches(c));

    // 有缺口：角度按 360° 环绕比较，容差 8° / 开口 6px / 起点 8px
    const PartSignature base(notchQuality("large", 10, 20, 100, 100));
    CHECK(base.matches(PartSignature(notchQuality("large", 10, 20, 100, 100))));
    CHECK(base.matches(PartSignature(notchQuality("large", 18, 20, 100, 100))));      // 8° 边界
    CHECK(!base.matches(PartSignature(notchQuality("large", 18.01, 20, 100, 100))));   // 超出 8°
    CHECK(base.matches(PartSignature(notchQuality("large", 2, 20, 100, 100))));        // 相差 8° 的另一侧
    CHECK(PartSignature(notchQuality("large", 358, 20, 100, 100))
              .matches(PartSignature(notchQuality("large", 2, 20, 100, 100))));        // 跨 0° 环绕
    CHECK(base.matches(PartSignature(notchQuality("large", 10, 26, 100, 100))));      // 开口 +6 边界
    CHECK(!base.matches(PartSignature(notchQuality("large", 10, 26.01, 100, 100))));   // 开口 +6.01
    CHECK(base.matches(PartSignature(notchQuality("large", 10, 20, 106, 100))));      // 起点距离 6
    CHECK(base.matches(PartSignature(notchQuality("large", 10, 20, 105, 105))));      // 起点距离 7.07
    CHECK(!base.matches(PartSignature(notchQuality("large", 10, 20, 108.01, 100))));   // 起点距离 8.01
    CHECK(!base.matches(PartSignature(notchQuality("small", 10, 20, 100, 100))));     // 规格不同
    CHECK(!base.matches(a));                                                          // 一个有缺口一个没有
}

void testCycleBasics() {
    Cycle c(gate());
    int64_t t = 1000;
    CHECK(c.state() == State::WaitClear);
    CHECK(c.hint() == "请清空检测区");

    for (int i = 0; i < 4; ++i) {
        t += 100;
        c.advance(frame(t), emptyObs(), visualDev());
    }
    CHECK(c.state() == State::WaitClear);

    // 同一时间戳（非严格递增）的帧不参与计数
    c.advance(frame(t), emptyObs(), visualDev());
    CHECK(c.state() == State::WaitClear);

    t += 100;  // 第 5 个新空台帧 → 可放件
    c.advance(frame(t), emptyObs(), visualDev());
    CHECK(c.state() == State::WaitPart);
    CHECK(c.hint() == "可放件");

    // 第 1 帧在位 → 开始稳定，周期号 +1
    t += 100;
    c.advance(frame(t), partObs("small"), visualDev());
    CHECK(c.state() == State::Stabilizing);
    CHECK(c.number() == 1);
    CHECK(c.hint() == "请松手，等待工件稳定");

    // 第 2 帧稳定
    t += 100;
    c.advance(frame(t), partObs("small"), visualDev());
    CHECK(c.state() == State::Stabilizing);

    // 一帧质量不合格会把 stable 清零
    t += 100;
    c.advance(frame(t), partObs("small", false), visualDev());
    CHECK(c.state() == State::Stabilizing);

    // 重新连续 3 帧合格 → 锁帧
    t += 100;
    c.advance(frame(t), partObs("small"), visualDev());
    t += 100;
    c.advance(frame(t), partObs("small"), visualDev());
    CHECK(c.state() == State::Stabilizing);
    t += 100;
    CHECK(c.advance(frame(t), partObs("small"), visualDev()) == Cycle::Lock);
    CHECK(c.state() == State::Inspecting);
    CHECK(c.hint() == "正在处理本件");

    // 锁帧后必须等 reset()，期间新帧不改变状态
    t += 100;
    CHECK(c.advance(frame(t), partObs("small"), visualDev()) == Cycle::Wait);
    CHECK(c.state() == State::Inspecting);

    // 提交后 reset：重新清台 5 帧才能再放件，周期号继续累加
    c.reset(t);
    CHECK(c.state() == State::WaitClear);
    for (int i = 0; i < 5; ++i) {
        t += 100;
        c.advance(frame(t), emptyObs(), visualDev());
    }
    CHECK(c.state() == State::WaitPart);
    t += 100;
    c.advance(frame(t), partObs("large"), visualDev());
    CHECK(c.number() == 2);
}

void testCycleGapBreaksClearCount() {
    Cycle c(gate());
    int64_t t = 1000;
    for (int i = 0; i < 3; ++i) {
        t += 100;
        c.advance(frame(t), emptyObs(), visualDev());
    }
    // 帧间隔 400ms > max_gap_ms=250 → 已累计的清台计数作废
    t += 400;
    c.advance(frame(t), emptyObs(), visualDev());
    CHECK(c.state() == State::WaitClear);
    for (int i = 0; i < 3; ++i) {
        t += 100;
        c.advance(frame(t), emptyObs(), visualDev());
    }
    CHECK(c.state() == State::WaitClear);  // 只累计到 4 帧
    t += 100;
    c.advance(frame(t), emptyObs(), visualDev());
    CHECK(c.state() == State::WaitPart);
}

void testCycleSignatureMismatchTimesOutToReview() {
    Cycle c(gate());
    int64_t t = 1000;
    for (int i = 0; i < 5; ++i) {
        t += 100;
        c.advance(frame(t), emptyObs(), visualDev());
    }
    CHECK(c.state() == State::WaitPart);

    t += 100;
    c.advance(frame(t), partObs("small"), visualDev());
    const int64_t firstSingle = t;
    CHECK(c.state() == State::Stabilizing);

    // 规格来回跳（small/large 交替），稳定计数一直复位；超过 quality_timeout_ms → Review
    int idx = 0;
    Cycle::Action act = Cycle::Wait;
    while (t - firstSingle < 2000 - 1) {
        t += 200;
        act = c.advance(frame(t), partObs((idx++ % 2) ? "small" : "large"), visualDev());
    }
    CHECK(t - firstSingle >= 2000);
    CHECK(act == Cycle::Review);
    CHECK(c.state() == State::Inspecting);
}

}  // namespace

int main() {
    testPartSignature();
    testCycleBasics();
    testCycleGapBreaksClearCount();
    testCycleSignatureMismatchTimesOutToReview();
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "cycle and part signature tests passed\n";
    return 0;
}
