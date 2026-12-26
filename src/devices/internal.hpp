#pragma once
#include "devices/devices.hpp"
#include "devices/config.hpp"
#include "devices/light/light_protocol.hpp"
#include "devices/traffic.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace iv {
namespace device {
using Lock = std::lock_guard<std::mutex>;
using Words = std::array<uint16_t,40>;
inline Json optionalTime(int64_t t) { return t>0 ? Json(t) : Json(nullptr); }
inline Json age(int64_t t,int64_t ref) { return t>0 ? Json(ref-t) : Json(nullptr); }
struct CanSample {
    int64_t at=0, diMs=0, diUtc=0, roMs=0, roUtc=0, edge=0, edgeUs=0, connected=0;
    uint64_t arrival=0, ack=0, generation=0, timeouts=0, reads=0;
    int raw=-1, stable=0, command=-1, echo=-1, feedback=-1;
    bool online=false, confirmed=false;
    std::string session, error;
};
struct LightSample {
    int64_t at=0, ms=0, utc=0;
    uint64_t crc=0, errors=0, reads=0, interruptions=0;
    std::optional<double> lux;
    std::optional<uint32_t> rawValue;
    std::string session,error;
    std::vector<uint16_t> words;
};
struct Gate {
    bool linked=false, ro=false, fresh=false, within=false, current=false;
    bool camera=false, ngAlarm=false;
    bool reportsResult() const { return current || ngAlarm; }
};
struct Supervision {
    State state=State::Boot;
    bool camera=false, eligible=false, muted=false, ngAlarm=false;
    int64_t published=0;
    std::string session;
    uint64_t arrival=0, lightEpoch=0;
};
struct Commits {
    enum class Indicator { Off, Pending, Active };
    Indicator y1=Indicator::Off;
    int64_t y1Deadline=0;
    Decision decision=Decision::None;
    std::string id;
    std::optional<float> score;
    std::array<uint32_t,4> counts{};
    uint32_t seq=0;
};
// 设备响应新鲜度与线程响应能力独立计时。重连等待不占用下一次 I/O 时间。
struct LoopProgress {
    int64_t last=0, deadline=monoMs()+5000;
    uint64_t count=0;
    const char* stage="starting";
    void mark(const char* step,int ms) {
        last=monoMs();
        stage=step;
        deadline=last+ms;
        ++count;
    }
    Json sample(int64_t now) const {
        return {{"stage",stage},{"last_progress_ms",optionalTime(last)},{"count",count},
                {"deadline_ms",deadline},{"overdue",now>=deadline}};
    }
};
struct Backoff {
    unsigned seconds=1;
    int next() {
        int delay=static_cast<int>(seconds*1000);
        seconds=std::min(10u,seconds*2);
        return delay;
    }
};
} // namespace device

struct Devices::Impl {
    bool benchMode=false;
    bool benchPulse=false;
    bool industrial=false, green=false, tcp=false, monitor=false;
    std::string configError;
    device::CanConfig canConfig;
    device::TcpConfig tcpConfig;
    device::LightConfig lightConfig;
    std::optional<device::LightLimits> limits;
    int64_t start=monoMs(), physicalVerified=0, lastSummary=start;
    device::Protocol protocol;
    device::Traffic traffic;
    Json greenPermit=Json::object();
    std::atomic<bool> stop{false};
    std::thread canThread, lightThread, tcpThread;
    mutable std::mutex mu;
    std::condition_variable wake;
    uint64_t retries=0;
    bool rearming=false, reopenCan=false;
    int stopFd=-1;
    device::CanSample can;
    device::LightSample light;
    std::deque<device::CanSample> canLog;
    std::deque<device::LightSample> lightLog;
    std::vector<Json> events;
    bool overflow=false;
    device::Supervision supervisor;
    device::Commits commit;
    uint32_t process=0, serial=0;
    std::shared_ptr<std::atomic<uint32_t>> snapshotCounter;
    bool listening=false;
    std::string tcpError, lastStatus;
    int64_t lastQuery=0;
    uint64_t queries=0,rejected=0,deniedClients=0;
    device::Words latest{};

    explicit Impl(const Json&);
    ~Impl();
    void launch();
    void shutdown();
    device::LoopProgress canProgress,lightProgress;
    bool wait(int ms,bool allowRetry=false,device::LoopProgress* loop=nullptr);
    void runCan();
    void runLight();
    void runTcp();

    // 以下方法由持有 mu 的线程调用。总线通信和网络应答均在锁外进行。
    void event(std::string device,std::string code,Json extra=Json::object());
    void saveCan();
    void saveLight();
    device::Gate gate(int64_t now,const device::CanSample&,const device::LightSample&) const;
    const char* lightState(int64_t now,const device::Gate&,const device::LightSample&) const;
    int desired(int64_t now) const;
    void refresh(int64_t now);
    void pack(const device::Gate&);
    DeviceSnapshot snapshot(int64_t) const;
};
} // namespace iv
