#include "common/files.hpp"
#include "inspection/runtime/diagnostics/health.hpp"
#include <QLibrary>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <mutex>

namespace iv {
namespace {
constexpr int idleMs=3000, stageMs=5000;
constexpr std::array<const char*,4> keys={"ui","controller","writer","inference"};
constexpr std::array<const char*,4> labels={"界面主线程","工位控制线程","存储线程","推理线程"};

struct Progress {
    int64_t last=0, deadline=0;
    uint64_t count=0;
    bool busy=false;
    int missed=0;
    int budget() const { return busy ? stageMs : idleMs; }
};
bool supplied(const char* key) {
    const char* value=std::getenv(key);
    return value && *value;
}
}

struct Health::Impl {
    using Notify=int(*)(int,const char*);
    using Enabled=int(*)(int,uint64_t*);
    QLibrary library{QStringLiteral("libsystemd.so.0")};
    Notify notify=nullptr;
    uint64_t intervalUs=0;
    int64_t periodUs=0, nextUs=0;
    const std::string runId=uid();
    std::string bootId;
    const int64_t startUtc=utcMs(), startMs=monoMs();

    mutable std::mutex mu;
    std::array<Progress,4> loops{};
    bool started=false, responsive=false, readySent=false;
    int enabled=0, notifyResult=0, lastFailedResult=0;
    uint64_t sent=0, failures=0;
    int64_t lastSent=0, lastFailure=0, lastFaultUtc=0;
    std::string fault, lastFault, notifyError;

    Impl() {
        std::ifstream boot("/proc/sys/kernel/random/boot_id");
        std::getline(boot,bootId);
        if(!supplied("WATCHDOG_USEC") || !supplied("NOTIFY_SOCKET")) return;
        auto watchdog=reinterpret_cast<Enabled>(library.resolve("sd_watchdog_enabled"));
        notify=reinterpret_cast<Notify>(library.resolve("sd_notify"));
        if(!watchdog || !notify) {
            notifyError=library.errorString().toStdString();
            return;
        }
        enabled=watchdog(0,&intervalUs);
        if(enabled<=0) {
            notifyError=enabled<0 ? "读取 systemd 看门狗参数失败" : "当前进程未启用 systemd 看门狗";
            return;
        }
        if(intervalUs<=40000) {
            notifyError="看门狗间隔过短，20 毫秒监督周期无法满足半间隔要求";
            return;
        }
        periodUs=static_cast<int64_t>(std::min<uint64_t>(2000000,intervalUs/4));
    }
};

Health::Health():impl_(std::make_unique<Impl>()) {}
Health::~Health()=default;

void Health::pulse(Loop loop, bool inFlight) {
    auto& h=*impl_;
    std::lock_guard<std::mutex> lock(h.mu);
    auto& p=h.loops.at(loop);
    const auto now=monoMs();
    // 阶段可能在两次监督检查之间超时并返回，交给下一次 tick 撤销本件。
    if(h.started && now>=p.deadline) p.missed=p.budget();
    const bool busy=inFlight && (loop==Writer || loop==Inference);
    if(!busy || !p.busy) p.deadline=now+(busy ? stageMs : idleMs);
    p.busy=busy;
    p.last=now;
    ++p.count;
}

std::string Health::tick(bool ready,const std::string& stalled) {
    auto& h=*impl_;
    std::unique_lock<std::mutex> lock(h.mu);
    const auto us=std::chrono::duration_cast<std::chrono::microseconds>(
        Clock::now().time_since_epoch()).count();
    const auto now=us/1000;
    bool seenAll=true;
    std::string reason=stalled;
    for(size_t i=0;i<h.loops.size();++i) {
        auto& p=h.loops[i];
        if(!p.count) {
            seenAll=false;
            if(!h.started) p.deadline=now+idleMs;
        }
        if(p.missed || now>=p.deadline) {
            if(!reason.empty()) reason+="，";
            reason+=labels[i];
            reason+=(p.missed ? p.missed : p.budget())==stageMs ?
                "处理阶段已达 5 秒时限" : "连续 3 秒无进展";
            p.missed=0;
        }
    }
    h.started=true;
    if(!reason.empty() && reason!=h.fault) {
        h.lastFault=reason;
        h.lastFaultUtc=utcMs();
    }
    h.fault=reason;
    h.responsive=ready && seenAll && reason.empty();
    if(!h.responsive || !h.periodUs || us<h.nextUs) return reason;

    // 仅监督线程调用 tick。系统通知不持有进度锁，避免阻塞其他线程应答。
    h.nextUs=us+h.periodUs;
    const bool needReady=!h.readySent;
    lock.unlock();
    int result=needReady ? h.notify(0,"READY=1") : 1;
    const bool accepted=result>0;
    if(accepted) result=h.notify(0,"WATCHDOG=1");
    lock.lock();
    h.readySent=accepted;
    h.notifyResult=result;
    if(result>0) {
        ++h.sent;
        h.lastSent=now;
        h.notifyError.clear();
    } else {
        ++h.failures;
        h.lastFailure=now;
        h.lastFailedResult=result;
        h.notifyError=result<0 ? "systemd 通知失败" : "systemd 未收到通知，请检查通知环境与权限";
    }
    return reason;
}

Json Health::json() const {
    const auto& h=*impl_;
    std::lock_guard<std::mutex> lock(h.mu);
    Json progress=Json::object();
    for(size_t i=0;i<h.loops.size();++i) {
        const auto& p=h.loops[i];
        progress[keys[i]]={{"stage",!p.count?"starting":p.busy?"busy":"idle"},
                           {"count",p.count},{"last_progress_ms",p.last},
                           {"deadline_ms",p.deadline},{"budget_ms",p.budget()}};
    }
    return {{"run_id",h.runId},{"boot_id",h.bootId},{"start_utc_ms",h.startUtc},{"start_mono_ms",h.startMs},
            {"progress",std::move(progress)},{"responsive",h.responsive},{"fault",h.fault},
            {"last_fault",h.lastFault},{"last_fault_utc_ms",h.lastFaultUtc},
            {"watchdog_enabled_result",h.enabled},{"watchdog_usec",h.intervalUs},
            {"watchdog_period_usec",h.periodUs},{"ready_sent",h.readySent},{"watchdog_sent",h.sent},
            {"watchdog_last_ms",h.lastSent},{"notify_result",h.notifyResult},{"notify_error",h.notifyError},
            {"notify_failures",h.failures},{"notify_failure_ms",h.lastFailure},
            {"notify_last_failure_result",h.lastFailedResult}};
}
}
