#pragma once
#include "camera/exposure/face_exposure.hpp"
#include "camera/source.hpp"
#include "common/worker.hpp"
#include "devices/devices.hpp"
#include "inspection/cycle/cycle.hpp"
#include "inspection/runtime/capture/camera_feed.hpp"
#include "inspection/runtime/capture/capture_session.hpp"
#include "inspection/runtime/control/alarm_ack.hpp"
#include "inspection/runtime/diagnostics/health.hpp"
#include "inspection/runtime/diagnostics/telemetry.hpp"
#include "inspection/runtime/diagnostics/timeline.hpp"
#include "inspection/runtime/recovery/backend.hpp"
#include "inspection/station.hpp"
#include "storage/store.hpp"
#include "vision/background/desk_profiles.hpp"
#include <QLockFile>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <thread>
#include <utility>

namespace iv {
struct Station::Impl {
    using Guard=std::lock_guard<std::mutex>;
    using FramePtr=std::shared_ptr<const Frame>;
    struct Change { Json cfg; bool save; Reply reply; };
    struct Outcome {
        Ticket ticket;
        Result result;
        int64_t committed=0,started=0;
    };
    const int64_t originUs=monoUs();
    fs::path configPath;
    Json cfg;
    const Json release;
    const bool replaying;
    bool playbackDraining=false,playbackStaged=false;
    const unsigned playbackCount;
    unsigned playbackPass=1;
    std::mutex mu;
    std::condition_variable wake;
    std::unique_ptr<QLockFile> instance;
    std::unique_ptr<Store> store;
    std::shared_ptr<Devices> devices;
    std::unique_ptr<Engine> engine;
    Json activeRecipe;
    Health health;
    std::string runId;
    Json launch;
    bool restartPending=false,firstAfterLoad=true;
    uint64_t lateCommits=0,committedCount=0;
    RequestActivity reviews{"REVIEW_FAILED"},exports{"EXPORT_FAILED"};
    int64_t invalidatedAt=0;
    StationTimeline timeline;
    Worker writer,reader,inference;
    std::future<void> writerProbe,inferenceProbe;
    int64_t nextProbe=0,nextReconnect=0,recoveryMs=0;
    int reconnectSeconds=1;
    Interruption interruption=Interruption::None;
    std::string unresolved;
    Decision awaiting=Decision::None;
    std::thread controller,camera,supervisor;
    std::atomic<bool> stopping{false},closeCamera{false},exporting{false};
    View v;
    CameraFeed feed{v};
    CaptureSession capture{v,mu,health,writer};
    std::optional<Change> change;
    struct DeskTask {
        std::string slot;
        bool learn;
        Reply reply;
        int64_t start;
        DeviceSnapshot io;
        std::string camera;
        int64_t last;
        std::vector<cv::Mat> frames;
    };
    DeskProfiles desks;
    std::optional<DeskTask> deskTask;
    std::deque<Json> events;
    DeviceSnapshot locked;
    PartSignature lockedPart;
    std::future<Outcome> pending;
    Cycle cycle;
    FaceExposure exposure;
    uint64_t meterArrival=0;
    std::string meterCan;
    int64_t firstLock=0,notBefore=0;
    uint64_t generation=0;
    AlarmAck alarmAck{v};
    int64_t lastClearOkFrame=0;
    bool acknowledge=false, retry=false,manual=false,revoked=false,refresh=true,switching=false;
    std::string fault;
    bool openCycle=false;
    int64_t startup=monoMs();

    // 生命周期与控制循环
    explicit Impl(fs::path path,Json build,const Playback& playback);
    ~Impl();
    void shutdown() noexcept;
    void run();
    void step();
    void probe(int64_t now);

    // 事件与诊断记录
    void event(const std::string& code,const std::string& reason={},bool attach=false,Json extra=Json::object());
    void cancelCycle(const std::string& why);
    void flushEvents(bool drain=false);
    void recordTimeline(int64_t now);
    void recordFault(const std::string& why);
    void finishClips(int64_t now,bool drain);

    // 输出、报警锁存与故障处理
    void supervise();
    void showPendingResult(const DeviceSnapshot& sampled);
    bool holdingNg() const;
    void holdNg(const Frame& frame,const Observation& ob,const DeviceSnapshot& sampled);
    void ackButton(bool physical=false);
    void revoke(const std::string& reason);
    void interruptPiece(Interruption why);
    void fail(const std::string& why);
    void faultFromWorker(const std::string& why);

    // 采集、回放与测光
    void startCamera(const Json& recipe);
    void stopCamera();
    void waitForCamera();
    void reconnect(int64_t now,bool force);
    void playRecording(std::unique_ptr<Source> source);
    void endPlayback();
    void previewPaused(const FramePtr& preview);
    bool meterFace(const Frame& frame,Json& quality,const DeviceSnapshot& sampled);
    void checkDeskTask() const;
    void backgroundStep(const FramePtr& frame);

    // 工件在位检查与接件周期
    void resetCycle();
    void consume(const FramePtr& frame);
    // 同一次采样的图像、检测结果与设备状态。仅在 consume 调用期间借用。
    struct PresenceCheck {
        const Frame& frame;
        const Observation& observation;
        const DeviceSnapshot& sampled;
        int maxGap;
        bool continuous;
    };
    bool checkPresence(const PresenceCheck& check, std::unique_lock<std::mutex>& lock);
    void checkGreenPulse(const PresenceCheck& check);
    void advanceCycle(const FramePtr& frame, Observation&& ob, const DeviceSnapshot& sampled);
    void updateGuidance(const Observation& ob, const DeviceSnapshot& sampled);

    // 检测与提交
    void begin(const FramePtr& f,Observation ob,const DeviceSnapshot& d,Cycle::Action action);
    Outcome inspect(Ticket ticket,Observation ob,int64_t start,std::vector<AlignedPart> previous);
    void disposition(const Ticket& t,Result& r,int64_t start);
    void complete(bool drain=false);

    // 配方切换与故障恢复
    void applyRecipe(Change c);
    void waitForDevices(Devices& candidate,bool requireTcp,const std::string& previousSession={});
    void adoptDevices(std::shared_ptr<Devices> next,DeviceSnapshot snapshot);
    RuntimeBackend prepareBackend(const Json& config,const std::string& reason={});
    void activate(RuntimeBackend& next);
    void requestCpu(const std::string& why,const std::string& id={});
    void recover();

    // 界面请求与状态
    Reply track(RequestActivity& activity,std::string key,Reply reply);
    Json runtimeStatus();
    void request(bool write,Reply reply,std::function<Json(Store&)> fn);
    void exportOne(Reply reply,std::function<Json(Store&)> fn);
};
} // namespace iv
