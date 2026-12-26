#pragma once
#include "common/device_snapshot.hpp"

namespace iv {
class Devices {
public:
    enum class Startup { Immediate, Prepare, Restore };
    explicit Devices(const Json& cfg,Startup how=Startup::Immediate);
    ~Devices();
    Devices(const Devices&)=delete;
    Devices& operator=(const Devices&)=delete;
    DeviceSnapshot snapshot(int64_t mono=monoMs()) const;
    std::string stalled(int64_t now) const;
    Json progress() const;
    Json traffic() const;
    void publish(State state, bool cameraOk, bool eligible, bool muted,
                 const DeviceSnapshot& source,const std::string& alarmId={});
    void committed(const std::string& id, Decision d, std::optional<double> score);
    std::vector<Json> takeEvents();
    void retry();
    std::string beginRecovery();
    void endRecovery();
    // Prepare 只读取配置与协议档案。旧会话退出并释放接口后才可启动。
    void startAfter(const Devices& previous);
    bool outputsCleared() const;
    bool stopped() const;
    void shutdown();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace iv
