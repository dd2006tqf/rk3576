#include "common/files.hpp"
#include "common/signals.hpp"
#include "devices/internal.hpp"
#include "devices/can/can_transport.hpp"

namespace iv {
using namespace device;
namespace {
void require(bool ok,const char* error) {
    if (!ok) throw std::runtime_error(error);
}
struct Debounce {
    int candidate=-1, count=0, stable=-1;
    void input(int value,bool gap) {
        if (gap || candidate!=value) { candidate=value; count=0; }
        if (count<3 && ++count==3) stable=value;
    }
};
} // namespace

void Devices::Impl::runCan() {
    Backoff backoff;
    std::optional<CanOwner> owner;
    // 台架首连只读取全关状态。只有本进程确实发送过的掩码才能在断线重连时收尾。
    unsigned pendingMasks=0;
    auto checkOwned=[&](int mask) {
        require(!benchMode || !mask || (pendingMasks&(1u<<mask)), "CAN_OUTPUT_ALREADY_ACTIVE");
    };
    while (!stop) {
        {Lock guard(mu);canProgress.mark("connect",5000);}
        std::optional<CanTransport> bus;
        std::string verifiedId;
        bool contacted=false;
        // 只关联发起查询时和收到回读时均有效的同一件。相同掩码也必须有新的回读。
        auto recordFeedback=[&](const std::string& id,int64_t receivedUs) {
            if(id.empty() || commit.id!=id || !gate(can.roMs,can,light).reportsResult() ||
               desired(can.roMs)!=can.feedback) return;
            verifiedId=id;
            event("can","RESULT_READBACK",{{"id",id},{"mask",can.feedback},{"mono_us",receivedUs},
                  {"generation",can.generation},{"tx",bus->lastTx},{"rx",bus->lastRx}});
        };
        auto output=[&](int target,bool clear=false) {
            uint64_t generation;
            std::string session,id;
            {
                Lock guard(mu);
                if (!clear && (stop || desired(monoMs())!=target)) return;
                generation=++can.generation;
                session=can.session;
                if (!clear && gate(monoMs(),can,light).reportsResult()) id=commit.id;
                can.command=target;
                can.echo=-1;
                event("can","RO_COMMAND",{{"mask",target},{"generation",generation},{"id",id}});
                saveCan();
                // 非阻塞 send 与目标再检查在同一临界区，响应等待在锁外。
                bus->beginWrite(target);
                if(benchMode && target) pendingMasks|=1u<<target;
            }
            int echo=bus->finishWrite();
            {
                Lock guard(mu);
                can.echo=echo;
                event("can","RO_ECHO",{{"mask",echo},{"generation",generation},{"id",id},
                      {"tx",bus->lastTx},{"rx",bus->lastRx}});
                saveCan();
            }
            require(echo==target,"CAN_WRITE_MISMATCH");
            int actual=bus->readRelays();
            auto receivedUs=monoUs();
            {
                Lock guard(mu);
                if (session!=can.session || generation!=can.generation) {
                    event("can","STALE_RESPONSE",{{"generation",generation}});
                    return;
                }
                can.feedback=actual;
                can.roMs=monoMs();
                can.roUtc=utcMs();
                can.confirmed=actual==target;
                event("can",can.confirmed?"RO_VERIFIED":"RO_MISMATCH",
                      {{"mask",actual},{"echo",echo},{"generation",generation},{"id",id},
                       {"tx",bus->lastTx},{"rx",bus->lastRx}});
                if(can.confirmed) recordFeedback(id,receivedUs);
                saveCan();
            }
            require(actual==target,"CAN_READBACK_MISMATCH");
            if(benchMode) pendingMasks=target?(1u<<target):0;
        };
        try {
            if(!owner) owner.emplace(canConfig.interface);
            bus.emplace(*owner,canConfig.node,canConfig.bitrate,canConfig.timeoutMs,CanTransport::Access::Station,&traffic);
            auto newSession=uid();
            {
                Lock guard(mu);
                can.session=newSession;
                can.online=false;
                can.confirmed=false;
                can.edge=0;
                can.edgeUs=0;
                can.stable=0;
                can.connected=monoMs();
                can.command=can.echo=-1;
                supervisor.eligible=false;
                supervisor.ngAlarm=false;
                saveCan();
            }
            // 从站先响应只读查询才允许清零，禁止离线时反复盲写。
            int initial=bus->readRelays();
            checkOwned(initial);
            contacted=true;
            if(benchMode && !initial) {
                Lock guard(mu);
                pendingMasks=0;
                can.command=can.feedback=signal::off;
                can.roMs=monoMs();
                can.roUtc=utcMs();
                can.confirmed=true;
                event("can","INITIAL_OFF",{{"rx",bus->lastRx}});
            } else output(signal::off,true);
            {
                Lock guard(mu);
                // 只采用清零回读之后取得的新照度。新会话从空的 DI 去抖器起步。
                can.connected=monoMs()+1;
                saveCan();
            }
            Debounce bits[4];
            int64_t next=monoMs(), last=0, verifyAt=next+1000;
            while (!stop) {
                {
                    Lock guard(mu);
                    canProgress.mark("poll",3000);
                    if(reopenCan) {
                        reopenCan=false;
                        can.online=false;
                        event("can","RECOVERY_REOPEN");
                        saveCan();
                        break;
                    }
                }
                int64_t now=monoMs();
                if (last && now-last>=canConfig.staleMs) throw CanTimeout();
                if (now>=next) {
                    next+=((now-next)/canConfig.pollMs+1)*canConfig.pollMs;
                    int raw=bus->readInputs();
                    require(!benchMode || !(raw & signal::unusedBenchInputs),"CAN_UNEXPECTED_INPUT");
                    now=monoMs();
                    if (last && now-last>=canConfig.staleMs) throw CanTimeout();
                    const int previousPresence=bits[0].stable,previousButton=bits[1].stable;
                    int stable=0;
                    for (unsigned i=0;i<4;++i) {
                        bits[i].input(((raw^canConfig.invert)>>i)&1,last && now-last>60);
                        if (bits[i].stable>0) stable|=1<<i;
                    }
                    last=now;
                    Lock guard(mu);
                    ++can.reads;
                    can.raw=raw;
                    can.stable=stable;
                    can.diMs=now;
                    can.diUtc=utcMs();
                    if (!can.online && bits[0].stable>=0 && bits[1].stable>=0) {
                        can.online=true;
                        can.error.clear();
                        backoff.seconds=1;
                        event("can","ONLINE",{{"raw",raw},{"stable",stable}});
                    }
                    if (previousPresence==0 && bits[0].stable==1) {
                        ++can.arrival;
                        can.edge=now;
                        can.edgeUs=monoUs();
                        event("can","ARRIVAL",{{"arrival",can.arrival},{"raw",raw}});
                    } else if (previousPresence==1 && bits[0].stable==0) {
                        supervisor.eligible=false;
                        event("can","REMOVED",{{"arrival",can.arrival},{"raw",raw}});
                    }
                    if (previousButton==0 && bits[1].stable==1) {
                        ++can.ack;
                        event("can","ACK",{{"ack",can.ack},{"raw",raw}});
                    }
                    saveCan();
                    refresh(now);
                }
                int target,observed;
                std::string readFor;
                {
                    Lock guard(mu);
                    target=desired(monoMs());
                    observed=can.feedback;
                    if(commit.id!=verifiedId && gate(monoMs(),can,light).reportsResult()) readFor=commit.id;
                }
                if (target!=observed) {
                    output(target);
                    verifyAt=monoMs()+1000;
                    continue;
                }
                if (!readFor.empty() || monoMs()>=verifyAt) {
                    int value=bus->readRelays();
                    auto receivedUs=monoUs();
                    Lock guard(mu);
                    can.roMs=monoMs();
                    can.roUtc=utcMs();
                    can.feedback=value;
                    can.confirmed=value==observed;
                    if(can.confirmed) recordFeedback(readFor,receivedUs);
                    saveCan();
                    require(can.confirmed,"CAN_READBACK_MISMATCH");
                    verifyAt=can.roMs+1000;
                    continue;
                }
                auto delay=std::min<int64_t>(next-monoMs(),5);
                if (delay>0) wait(static_cast<int>(delay),false,&canProgress);
            }
            if(!benchMode || pendingMasks) output(signal::off,true);
        } catch (const std::exception& fail) {
            {
                Lock guard(mu);
                if (dynamic_cast<const CanTimeout*>(&fail)) ++can.timeouts;
                can.online=false;
                can.confirmed=false;
                can.error=fail.what();
                supervisor.eligible=false;
                Json details={{"reason",can.error},{"last_di_ms",optionalTime(can.diUtc)}};
                if (bus) { details["tx"]=bus->lastTx; details["rx"]=bus->lastRx; }
                event("can","OFFLINE",std::move(details));
                saveCan();
                refresh(monoMs());
            }
            if (contacted && (!benchMode || pendingMasks)) {
                try {
                    if(benchMode) {
                        bus.emplace(*owner,canConfig.node,canConfig.bitrate,canConfig.timeoutMs,CanTransport::Access::Station,&traffic);
                        checkOwned(bus->readRelays());
                    }
                    output(signal::off,true);
                }
                catch (const std::exception& e) {
                    Lock guard(mu);
                    can.confirmed=false;
                    saveCan();
                    event("can","CLEAR_UNCONFIRMED",{{"reason",e.what()}});
                }
            }
            bus.reset();
            if (!stop) wait(backoff.next(),true,&canProgress);
        }
    }
}
} // namespace iv
