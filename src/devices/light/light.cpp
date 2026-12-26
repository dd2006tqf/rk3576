#include "common/files.hpp"
#include "devices/internal.hpp"
#include "devices/light/light_protocol.hpp"
#include <modbus/modbus.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>

namespace iv {
using namespace device;
namespace {
class Modbus {
    const Protocol& settings;
    modbus_t* ctx=nullptr;
    int lease=-1;
    bool connected=false;
public:
    Modbus(const std::string& port,const Protocol& p):settings(p),
        ctx(modbus_new_rtu(port.c_str(),p.baud,p.parity,8,p.stop)) {
        if(!ctx) throw std::runtime_error(modbus_strerror(errno));
    }
    Modbus(const Modbus&)=delete;
    ~Modbus() {
        if(connected) modbus_close(ctx);
        modbus_free(ctx);
        if(lease>=0) ::close(lease);
    }
    void open(const std::string& port,int timeout) {
        // 在 libmodbus 配置波特率之前取得串口互斥，避免台架读取改写运行中工位的串口设置。
        lease=::open(port.c_str(),O_RDWR|O_NOCTTY|O_NONBLOCK|O_CLOEXEC);
        if(lease<0) throw std::runtime_error(modbus_strerror(errno));
        struct stat locked{},actual{};
        if(::fstat(lease,&locked)<0 || !S_ISCHR(locked.st_mode))
            throw std::runtime_error("RTU_NOT_SERIAL_DEVICE");
        if(::flock(lease,LOCK_EX|LOCK_NB)<0) throw std::runtime_error("RTU_PORT_BUSY");
        if(modbus_set_slave(ctx,settings.slave)<0 ||
           modbus_set_response_timeout(ctx,timeout/1000,(timeout%1000)*1000)<0 ||
           modbus_set_byte_timeout(ctx,0,0)<0 || modbus_connect(ctx)<0)
            throw std::runtime_error(modbus_strerror(errno));
        connected=true;
        if(::fstat(modbus_get_socket(ctx),&actual)<0 || locked.st_rdev!=actual.st_rdev)
            throw std::runtime_error("RTU_PORT_CHANGED");
        if(modbus_flush(ctx)<0) throw std::runtime_error(modbus_strerror(errno));
    }
    void read(std::vector<uint16_t>& raw,int& cause) {
        auto readFn=settings.fc==3?modbus_read_registers:modbus_read_input_registers;
        raw.assign(settings.count,0);
        int count=readFn(ctx,settings.address,settings.count,raw.data());
        if(count!=settings.count) {
            cause=count<0?errno:0;
            raw.clear();
            throw std::runtime_error(cause?modbus_strerror(cause):"RTU_SHORT_REPLY");
        }
    }
};
} // namespace

std::vector<uint16_t> device::readRegistersOnce(const std::string& port,const Protocol& p,int timeoutMs) {
    if(port.empty() || port.find('\0')!=std::string::npos || !supportedRtuBaud(p.baud) ||
       (p.parity!='N' && p.parity!='E' && p.parity!='O') || p.stop<1 || p.stop>2 ||
       p.slave<1 || p.slave>247 || (p.fc!=3 && p.fc!=4) || p.count<1 || p.count>125 ||
       p.address<0 || p.address>65536-p.count || timeoutMs<=0 || timeoutMs>60000)
        throw std::invalid_argument("RTU 读取参数无效");
    Modbus bus(port,p);
    bus.open(port,timeoutMs);
    int cause=0;
    std::vector<uint16_t> raw;
    bus.read(raw,cause);
    return raw;
}

void Devices::Impl::runLight() {
    Backoff backoff;
    while (!stop) {
        {Lock guard(mu);lightProgress.mark("connect",5000);}
        int cause=0;
        std::vector<uint16_t> raw;
        try {
            if(!benchMode) protocol.requireUnchanged();
            Modbus bus(lightConfig.port,protocol);
            bus.open(lightConfig.port,lightConfig.timeoutMs);
            std::string session=uid();
            auto next=monoMs();
            while (!stop) {
                auto now=monoMs();
                if (now<next) {
                    wait(static_cast<int>(next-now),false,&lightProgress);
                    continue;
                }
                {Lock guard(mu);lightProgress.mark("read",lightConfig.timeoutMs+3000);}
                next+=((now-next)/lightConfig.pollMs+1)*lightConfig.pollMs;
                bus.read(raw,cause);
                std::optional<double> lx;
                std::optional<uint32_t> value;
                if(benchMode) {
                    value=(uint32_t(raw.at(0))<<16)|raw.at(1);
                    if(!*value || *value==UINT32_MAX)
                        throw std::runtime_error("LIGHT_RAW_INVALID");
                } else lx=protocol.decode(raw);
                now=monoMs();
                Json reading={{"session",session},{"sample_mono_ms",now},{"utc_ms",utcMs()},
                              {"words",raw},{"valid",true}};
                if(value) reading["raw_value"]=*value;
                else reading["lux"]=lx.value();
                traffic.reading(std::move(reading));
                Lock guard(mu);
                if (light.session!=session) {
                    light.session=session;
                    event("light","ONLINE",{{"protocol_sha256",protocol.digest},
                        {"sample_log_sha256",protocol.samplesDigest},{"sample_counts",protocol.sampleCounts}});
                }
                if (light.ms && (now-light.ms>=lightConfig.staleMs ||
                     (limits && lx && (*lx<limits->low || *lx>limits->high)))) ++light.interruptions;
                ++light.reads;
                light.error.clear();
                light.ms=now;
                light.utc=utcMs();
                light.lux=lx;
                light.rawValue=value;
                light.words=raw;
                backoff.seconds=1;
                saveLight();
                refresh(now);
            }
        } catch (const std::exception& error) {
            traffic.reading({{"utc_ms",utcMs()},{"valid",false},{"words",raw},{"lux",nullptr},
                             {"reason",error.what()},{"error_code",cause}});
            {
                Lock guard(mu);
                ++light.errors;
                if (cause==EMBBADCRC) ++light.crc;
                if(benchMode) {
                    if(light.rawValue) ++light.interruptions;
                    light.rawValue.reset();
                    light.words.clear();
                }
                light.error=error.what();
                saveLight();
                event("light",cause==EMBBADCRC?"RTU_CRC":"LIGHT_READ_FAILED",
                      {{"reason",light.error},{"error_code",cause},{"raw",raw}});
                refresh(monoMs());
            }
            if (!stop) wait(backoff.next(),true,&lightProgress);
        }
    }
}
} // namespace iv
