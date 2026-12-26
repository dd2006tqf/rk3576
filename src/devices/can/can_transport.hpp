#pragma once
#include "common/types.hpp"

namespace iv::device {
class Traffic;
struct CanTimeout : std::runtime_error {
    CanTimeout():std::runtime_error("CAN_TIMEOUT") {}
};

struct CanSocket {
    const int fd;
    CanSocket(int family,int protocol);
    CanSocket(const CanSocket&)=delete;
    ~CanSocket();
};

// 工位持有到设备线程退出，包含断线重连间隔。只约束使用相同锁的本机程序。
class CanOwner {
    CanSocket lease;
public:
    const std::string interface;
    explicit CanOwner(const std::string& name);
};

class CanTransport {
public:
    enum class Access { ReadOnly, Station, UnloadedBench };
    CanTransport(const CanOwner& owner,int address,int bitrate,int timeoutMs,
                 Access access=Access::ReadOnly,Traffic* capture=nullptr);
    bool virtualBus() const { return virt; }
    int readInputs();
    int readRelays();
    // 工位在持有目标状态锁时仅发送，在锁外等应答。
    void beginWrite(int mask);
    int finishWrite();
    Json lastTx,lastRx;
private:
    CanSocket sock;
    const int node,timeout;
    const Access access;
    Traffic* traceLog;
    bool virt=false;
    int64_t deadline=0;
    void send(int function,int value=0);
    int receive(unsigned expected);
    int reply(int function);
};
} // namespace iv::device
