#include "common/signals.hpp"
#include "devices/internal.hpp"
#include "devices/light/light_gate.hpp"
#include "common/config.hpp"
#include "common/green_permit.hpp"
#include <sys/eventfd.h>
#include <unistd.h>
#include <cerrno>
#include <cmath>
#include <limits>
#include <random>
#include <utility>

namespace iv {
using namespace device;
namespace {
template<typename T> T previous(const std::deque<T>& history,int64_t t) {
    auto pos=std::upper_bound(history.begin(),history.end(),t,
                             [](int64_t time,const T& s){return time<s.at;});
    return pos==history.begin()? T{} : *std::prev(pos);
}
template<typename T> void remember(std::deque<T>& history,T& sample) {
    sample.at=monoMs();
    history.push_back(sample);
    while (history.size()>4096 || history.front().at<sample.at-65000) history.pop_front();
}
Json mask(int n) { return n<0?Json(nullptr):Json(n); }
} // namespace

Devices::Impl::Impl(const Json& cfg) {
    auto profile=str(cfg,"profile");
    if (profile!="industrial" && profile!="vision") throw std::invalid_argument("profile");
    industrial=profile=="industrial";
    benchMode=bench(cfg);
    if(benchMode && !industrial) throw std::invalid_argument("台架联动需要工业输入");
    if(benchMode) checkConfig(cfg);
    if (industrial) {
        canConfig=parseCan(cfg.at("io"));
        auto permit=readGreenPermit(cfg);
        green=permit.allowed;
        benchPulse=benchMode && permit.benchPulse;
        physicalVerified=permit.verifiedMs;
        greenPermit=permit.summary();
        event("can",green?"GREEN_PERMITTED":benchPulse?"BENCH_Y1_PULSE":"GREEN_INHIBITED",greenPermit);
    }
    try {
        auto c=cfg.value("light",Json::object());
        if(auto settings=parseLight(c,industrial)) {
            lightConfig=*settings;
            if(benchMode) {
                // 实机记录为 01 03 00 02 00 02 65 cb，仅以原始寄存器判别探头可用性。
                if(lightConfig.port!="/dev/ttyS5" || (c.contains("limits_lx") && !c.at("limits_lx").is_null()))
                    throw std::invalid_argument("台架使用 ttyS5 原始光照读数，不接受 lx 阈值");
                protocol.baud=9600;
                protocol.stop=1;
                protocol.slave=1;
                protocol.fc=3;
                protocol.address=2;
                protocol.count=2;
            } else {
                protocol.load(str(c,"protocol_file"));
                if(c.contains("protocol_sha256") && !c.at("protocol_sha256").is_null() &&
                   c.at("protocol_sha256")!=protocol.digest)
                    throw std::invalid_argument("照度计协议哈希与配方不符");
                limits=parseLightLimits(c,industrial,protocol.rangeMin,protocol.rangeMax);
            }
            monitor=true;
        }
    } catch (const std::exception& ex) {
        configError=ex.what();
        event("light","UNCONFIGURED",{{"reason",configError}});
    }
    auto net=cfg.value("tcp",Json::object());
    tcp=net.value("enabled",false);
    if(tcp) tcpConfig=parseTcp(net);
    saveCan();
    saveLight();
    refresh(monoMs());
}
void Devices::Impl::launch() {
    if(stop || canThread.joinable() || lightThread.joinable() || tcpThread.joinable())
        throw std::logic_error("设备会话不可重复启动");
    if(!snapshotCounter) {
        process=std::random_device{}();
        snapshotCounter=std::make_shared<std::atomic<uint32_t>>(0);
    }
    serial=snapshotCounter->load(std::memory_order_relaxed);
    start=monoMs();
    lastSummary=start;
    refresh(start);
    try {
        if (tcp) {
            stopFd=eventfd(0,EFD_CLOEXEC|EFD_NONBLOCK);
            if (stopFd<0) throw std::runtime_error("eventfd");
            tcpThread=std::thread(&Impl::runTcp,this);
        }
        if (monitor) lightThread=std::thread(&Impl::runLight,this);
        if (industrial) canThread=std::thread(&Impl::runCan,this);
    } catch (...) { shutdown(); throw; }
}
Devices::Impl::~Impl() { shutdown(); }
void Devices::Impl::shutdown() {
    { Lock guard(mu); stop=true; }
    if(stopFd>=0) {
        const uint64_t v=1;
        while(::write(stopFd,&v,sizeof v)<0 && errno==EINTR) {}
    }
    wake.notify_all();
    if (canThread.joinable()) canThread.join();
    if (lightThread.joinable()) lightThread.join();
    if (tcpThread.joinable()) tcpThread.join();
    if (stopFd>=0) { ::close(stopFd); stopFd=-1; }
}
bool Devices::Impl::wait(int ms,bool allowRetry,LoopProgress* loop) {
    std::unique_lock<std::mutex> lock(mu);
    if(loop) loop->mark(allowRetry?"reconnect_wait":"poll_wait",ms+3000);
    auto before=retries;
    wake.wait_for(lock,std::chrono::milliseconds(ms),
                  [&]{return stop.load() || (allowRetry && before!=retries);});
    if(loop) loop->mark("awake",3000);
    return !stop;
}
void Devices::Impl::event(std::string device,std::string code,Json extra) {
    if (events.size()>=512) {
        if (overflow) return;
        overflow=true;
        extra=Json::object();
        device="devices";
        code="EVENT_OVERFLOW";
    }
    extra["device"]=device;
    extra["code"]=code;
    extra["utc_ms"]=utcMs();
    extra["mono_ms"]=monoMs();
    extra["session_id"]=device=="light"?light.session:can.session;
    events.push_back(std::move(extra));
}
void Devices::Impl::saveCan() { remember(canLog,can); }
void Devices::Impl::saveLight() { remember(lightLog,light); }
Gate Devices::Impl::gate(int64_t now,const CanSample& c,const LightSample& l) const {
    Gate g;
    g.linked=c.online && c.diMs && now-c.diMs<canConfig.staleMs && !overflow;
    g.ro=g.linked && c.confirmed;
    if(benchMode) {
        g.fresh=l.rawValue && l.ms>0 && now>=l.ms && now-l.ms<lightConfig.staleMs;
        g.within=g.fresh;
    } else {
        const auto lx=lightGate(now,l.ms,l.lux,lightConfig.staleMs,limits);
        g.fresh=lx.fresh;
        g.within=lx.within;
    }
    auto& s=supervisor;
    g.camera=s.camera && now-s.published<canConfig.staleMs;
    g.current=s.eligible && g.camera && !overflow && !commit.id.empty() &&
              commit.decision!=Decision::Error && s.state!=State::Fault &&
              s.state!=State::Paused && s.state!=State::Boot && s.state!=State::WaitPart &&
              s.state!=State::Stabilizing;
    if (industrial) {
        const bool healthy=g.ro && g.within && c.session==s.session &&
                           l.interruptions==s.lightEpoch && l.ms>=c.connected;
        g.current=g.current && healthy && (c.stable & signal::inPlace) && c.arrival==s.arrival && c.edge>0;
        // NG 报警属于已提交的记录。X1 松开后工件有效位立即清零，报警仍等人工确认。
        g.ngAlarm=benchMode && s.ngAlarm && healthy && g.camera && !stop && !rearming &&
                  s.state==State::WaitClear && commit.decision==Decision::NG;
    }
    return g;
}
const char* Devices::Impl::lightState(int64_t now,const Gate& g,const LightSample& l) const {
    if(benchMode && g.fresh) return "RAW_OK";
    return lightStatus(monitor,g.fresh,g.within,limits.has_value(),now,start,lightConfig.staleMs,l.ms);
}
int Devices::Impl::desired(int64_t now) const {
    auto g=gate(now,can,light);
    if (stop || rearming || (industrial && !monitor) || !g.ro || supervisor.state==State::Boot || supervisor.state==State::Paused ||
        now-supervisor.published>=canConfig.staleMs) return signal::off;
    if (benchMode && (!g.within || light.ms<can.connected || supervisor.state==State::Fault || !g.camera))
        return signal::off;
    if (supervisor.state==State::Fault || !g.camera)
        return supervisor.muted ? signal::yellow : signal::yellowBuzzer;
    if (g.current && commit.decision==Decision::OK) {
        if(!benchMode) return green ? signal::green : signal::off;
        if(commit.y1!=Commits::Indicator::Active || supervisor.state!=State::WaitClear) return signal::off;
        const bool permitted = green || (benchPulse && now<commit.y1Deadline && (can.raw & signal::inPlace));
        return permitted ? signal::green : signal::off;
    }
    if (g.ngAlarm || (g.current && commit.decision==Decision::NG))
        return supervisor.muted ? signal::red : signal::redBuzzer;
    return signal::yellow;
}
void Devices::Impl::refresh(int64_t now) {
    auto g=gate(now,can,light);
    // 只允许新提交且经新帧确认的本件点亮一次。恢复通信或继续接件不能重放旧 OK。
    if(benchMode && commit.y1!=Commits::Indicator::Off) {
        // 结果可能在监督线程下一次发布 Inspecting 前已提交。
        const bool pulseValid=benchPulse && now<commit.y1Deadline && (can.raw & signal::inPlace);
        if((!green && !pulseValid) || stop || rearming || !g.ro || !g.within || !g.camera || !(can.stable & signal::inPlace) ||
           supervisor.state==State::Fault || supervisor.state==State::Paused ||
           supervisor.state==State::Boot)
            commit.y1=Commits::Indicator::Off;
        else if(g.current && supervisor.state==State::WaitClear)
            commit.y1=Commits::Indicator::Active;
        else if(commit.y1==Commits::Indicator::Active)
            commit.y1=Commits::Indicator::Off;
    }
    if (!g.current) supervisor.eligible=false;
    if (!g.ngAlarm) supervisor.ngAlarm=false;
    auto status=lightState(now,g,light);
    if (lastStatus!=status) {
        lastStatus=status;
        if(benchMode)
            event("light",lastStatus,{{"raw_value",light.rawValue?Json(*light.rawValue):Json(nullptr)}});
        else event("light",lastStatus,{{"lux",light.lux?Json(*light.lux):Json(nullptr)}});
    }
    if (now-lastSummary>=60000) {
        lastSummary=now;
        event("devices","POLL_TOTALS",{{"di",can.reads},{"timeouts",can.timeouts},
          {benchMode?"raw_reads":"lux",light.reads},{"crc",light.crc},{"queries",queries},{"rejected",rejected}});
    }
    if (tcp && snapshotCounter && !stop) pack(g);
}
DeviceSnapshot Devices::Impl::snapshot(int64_t t) const {
    auto c=previous(canLog,t);
    auto l=previous(lightLog,t);
    auto g=gate(t,c,l);
    DeviceSnapshot d;
    d.mono=t;
    d.industrial=industrial;
    d.greenVerified=green;
    d.linked=g.linked;
    d.roValid=g.ro && c.command==c.feedback;
    d.inPlace=g.linked && (c.stable & signal::inPlace);
    d.pressed=g.linked && (c.stable & signal::acknowledge);
    d.ack=c.ack;
    d.arrival=c.arrival;
    d.arrivalMs=c.edge;
    d.arrivalUs=c.edgeUs;
    d.session=c.session;
    d.lux=l.lux;
    d.luxFresh=g.fresh;
    d.luxOk=g.within && (!industrial || (g.linked && l.ms>=c.connected));
    d.luxStatus=lightState(t,g,l);
    d.details={
        {"di_sample_ms",optionalTime(c.diUtc)},{"di_age_ms",age(c.diMs,t)},
        {"di_mask",g.linked?mask(c.raw):Json(nullptr)},
        {"ro_mask",d.roValid?mask(c.feedback):Json(nullptr)},
        {"lux_sample_ms",optionalTime(l.utc)},{"lux_age_ms",age(l.ms,t)},
        {"can",{{"enabled",industrial},{"interface",canConfig.interface},{"bitrate",canConfig.bitrate},
          {"node",canConfig.node},{"error",c.error},{"raw",mask(c.raw)},{"stable",c.stable},
          {"di_mono_ms",optionalTime(c.diMs)},{"ro_sample_ms",optionalTime(c.roUtc)},
          {"ro_age_ms",age(c.roMs,t)},{"target",mask(c.command)},{"echo",mask(c.echo)},
          {"feedback",mask(c.feedback)},{"generation",c.generation},{"timeouts",c.timeouts},
          {"physical_verified_ms",optionalTime(physicalVerified)},{"green_permit",greenPermit}}},
        {"light",{{"port",lightConfig.port},{"slave_id",protocol.slave},{"session",l.session},
          {"error",configError.empty()?l.error:configError},{"crc_errors",l.crc},{"errors",l.errors},
          {"words",l.words},{"mono_ms",optionalTime(l.ms)},{"epoch",l.interruptions},{"reads",l.reads},
          {"limits_lx",limits?Json::array({limits->low,limits->high}):Json(nullptr)},
          {"sample_log_sha256",protocol.samplesDigest},{"sample_counts",protocol.sampleCounts},
          {"protocol_sha256",protocol.digest},{"source_revision",protocol.source}}},
        {"tcp",{{"enabled",tcp},{"bind",tcpConfig.bindIp},{"port",tcpConfig.port},{"unit",tcpConfig.unit},
          {"allowed_client_ipv4",tcpConfig.allowedClient.empty()?Json(nullptr):Json(tcpConfig.allowedClient)},
          {"denied_clients",deniedClients},
          {"listening",listening},{"error",tcpError},{"session",process},{"serial",serial},
          {"last_query_ms",optionalTime(lastQuery)},{"queries",queries},{"rejected",rejected}}},
        {"event_overflow",overflow}
    };
    if(benchMode) {
        d.details["bench_y1_pulse"]=benchPulse;
        d.details["light"]["raw_only"]=true;
        d.details["light"]["raw_value"]=l.rawValue?Json(*l.rawValue):Json(nullptr);
    }
    return d;
}
Devices::Devices(const Json& cfg,Startup how):impl_(std::make_unique<Impl>(cfg)) {
    if(how==Startup::Immediate) impl_->launch();
    else if(how==Startup::Prepare) {
        if(!impl_->configError.empty()) throw std::invalid_argument(impl_->configError);
        if(impl_->monitor && !impl_->benchMode && cfg.at("light").at("protocol_sha256")!=impl_->protocol.digest)
            throw std::invalid_argument("请绑定照度协议文件的 SHA-256 摘要");
        if(impl_->industrial && ((cfg.at("io").at("green_verified")==true && !impl_->green) ||
           (cfg.at("io").contains("bench_y1") && !impl_->benchPulse)))
            throw std::invalid_argument(impl_->greenPermit.at("reason").get<std::string>());
    }
}
void Devices::startAfter(const Devices& previous) {
    if(!previous.stopped()) throw std::logic_error("旧设备仍在工作");
    // 保留累计计数及历史编号。新会话从 Boot 开始，不能继承放行状态或按键边沿。
    {
        Lock guard(previous.impl_->mu);
        impl_->commit=previous.impl_->commit;
        impl_->commit.y1=Commits::Indicator::Off;
        // 回滚也从 previous 启动。共享计数器保留候选已发布的序号，避免重用。
        impl_->process=previous.impl_->process;
        impl_->snapshotCounter=previous.impl_->snapshotCounter;
    }
    impl_->launch();
}
bool Devices::outputsCleared() const {
    const auto& d=*impl_;
    Lock guard(d.mu);
    if(d.benchMode) return d.can.confirmed && !d.can.command && !d.can.feedback;
    return !d.industrial || !d.can.generation ||
        (d.can.confirmed && !d.can.command && !d.can.echo && !d.can.feedback);
}
bool Devices::stopped() const {return impl_->stop.load();}
Devices::~Devices()=default;
std::string Devices::stalled(int64_t now) const {
    auto& d=*impl_;
    Lock guard(d.mu);
    if(!d.industrial) return {};
    if(now>=d.canProgress.deadline) return "CAN 工作线程无进展";
    if(d.monitor && now>=d.lightProgress.deadline) return "照度工作线程无进展";
    return {};
}
Json Devices::progress() const {
    auto& d=*impl_;
    Lock guard(d.mu);
    auto now=monoMs();
    return {{"can",d.industrial?d.canProgress.sample(now):Json(nullptr)},
            {"light",d.monitor?d.lightProgress.sample(now):Json(nullptr)}};
}
Json Devices::traffic() const {
    auto& d=*impl_;
    auto report=d.traffic.snapshot();
    report["interface"]=d.canConfig.interface;
    report["can_node"]=d.canConfig.node;
    report["light_protocol"]={{"port",d.lightConfig.port},{"slave_id",d.protocol.slave},{"read_fc",d.protocol.fc},
        {"address_zero_based",d.protocol.address},{"count",d.protocol.count},
        {"protocol_sha256",d.protocol.digest},{"sample_log_sha256",d.protocol.samplesDigest}};
    return report;
}
void Devices::shutdown() { impl_->shutdown(); }
DeviceSnapshot Devices::snapshot(int64_t mono) const {
    Lock guard(impl_->mu);
    return impl_->snapshot(std::min(mono,monoMs()));
}
void Devices::publish(State state,bool cameraOk,bool eligible,bool muted,const DeviceSnapshot& source,
                      const std::string& alarmId) {
    auto& p=*impl_;
    Lock guard(p.mu);
    auto& s=p.supervisor;
    const auto now=monoMs();
    if(p.benchMode && now-s.published>=p.canConfig.staleMs)
        p.commit.y1=Commits::Indicator::Off;
    s.state=state;
    s.camera=cameraOk;
    s.muted=muted;
    s.published=now;
    s.session=source.session;
    s.arrival=source.arrival;
    s.eligible=eligible;
    s.ngAlarm=p.benchMode && !alarmId.empty() && p.commit.id==alarmId &&
              p.commit.decision==Decision::NG;
    if (p.industrial) {
        const bool valid=source.linked && source.roValid && source.luxOk &&
                         source.inPlace && source.details.contains("light");
        s.eligible=s.eligible && valid;
        s.ngAlarm=s.ngAlarm && valid;
        if (s.eligible || s.ngAlarm) s.lightEpoch=source.details.at("light").at("epoch").get<uint64_t>();
    }
    p.refresh(s.published);
}
void Devices::committed(const std::string& id,Decision d,std::optional<double> score) {
    auto& p=*impl_;
    Lock guard(p.mu);
    auto& c=p.commit;
    if (d==Decision::None || id==c.id) return;
    c.id=id;
    c.decision=d;
    // 固定在本次提交的单调时钟上。等待新画面、刷新和重连都不延长试用亮灯时间。
    c.y1Deadline=p.benchPulse && d==Decision::OK ? monoMs()+GreenPermit::pulseMs:0;
    c.y1=p.benchMode && (p.green || p.benchPulse) && d==Decision::OK ?
        Commits::Indicator::Pending : Commits::Indicator::Off;
    ++c.seq;
    ++c.counts.at(static_cast<unsigned>(d)-1);
    c.score.reset();
    if (score && std::isfinite(*score) && std::abs(*score)<=std::numeric_limits<float>::max())
        c.score=static_cast<float>(*score);
    p.supervisor.eligible=false;
    p.supervisor.ngAlarm=false;
    p.refresh(monoMs());
}
std::vector<Json> Devices::takeEvents() {
    Lock guard(impl_->mu);
    std::vector<Json> out;
    out.swap(impl_->events);
    impl_->overflow=false;
    return out;
}
void Devices::retry() {
    { Lock guard(impl_->mu); ++impl_->retries; }
    impl_->wake.notify_all();
}
std::string Devices::beginRecovery() {
    auto& p=*impl_;
    Lock guard(p.mu);
    if(!p.industrial || p.stop || p.can.session.empty()) throw std::runtime_error("CAN 会话未就绪");
    auto previous=p.can.session;
    p.commit.y1=Commits::Indicator::Off;
    p.supervisor.eligible=false;
    p.supervisor.ngAlarm=false;
    p.rearming=p.reopenCan=true;
    return previous;
}
void Devices::endRecovery() {
    Lock guard(impl_->mu);
    impl_->rearming=false;
}
} // namespace iv
