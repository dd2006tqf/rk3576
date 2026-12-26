#pragma once
#include "common/config.hpp"
#include "inspection/cycle/guidance.hpp"
#include "storage/report.hpp"
#include <functional>
#include <utility>

namespace iv {
struct View {
    State state=State::Boot;
    Decision current=Decision::None, last=Decision::None;
    Interruption interruption=Interruption::None;
    bool cameraOk=false, busy=false, paused=false, muted=false, sampling=false;
    bool ngNeedsAck=false;
    bool okAwaitingClear=false;
    bool playbackEnded=false;
    std::string hint, error, id, part, lastId, reason;
    enum class Notice { General, X1Released, PartLost };
    void setMessage(std::string text, Notice kind=Notice::General) {
        message_=std::move(text);
        notice_=kind;
    }
    const std::string& message() const { return message_; }
    Notice notice() const { return notice_; }
    int64_t elapsedMs=0;
    uint64_t lockedSeq=0, skipped=0, rejected=0;
    double fps=0;
    std::shared_ptr<const Frame> preview;
    cv::Mat locked, overlay, aligned, heatmap, pose, rulesHeatmap;
    void clearImages() {
        locked.release(); overlay.release(); aligned.release();
        heatmap.release(); pose.release(); rulesHeatmap.release();
    }
    Json backend=Json::object();
    Json devices=Json::object(), quality=Json::object(), evidence=Json::object();
    Json background=Json::object();
    Json pausedQuality=Json::object();
private:
    std::string message_;
    Notice notice_=Notice::General;
};
using Reply=std::function<void(Json,std::string)>; // 后台完成，第二项为空表示成功，UI 用 queued connection。
struct Playback {
    fs::path input,root;
    unsigned count=1;
    Json settings(const fs::path& config) const;
};
class Station {
public:
    explicit Station(fs::path config,Json release=Json::object(),Playback playback={});
    ~Station();
    void uiPulse();
    void resultPainted(const std::string& id,int64_t whenUs);
    void previewed(const Frame& frame);
    View view() const;
    Json config() const;
    void pause(bool pause);
    void background(std::string slot,bool learn,Reply reply);
    void trigger();
    void trial(std::string pilot={}); // 不计产量，保存当前帧
    void sample(std::shared_ptr<const Frame> frame,Json annotation,Reply reply);
    Json frameDevices(const std::shared_ptr<const Frame>& frame) const;
    void lighting(std::shared_ptr<const Frame> frame,Json metadata,Reply reply);
    void burst(bool emptyTable,std::string part);
    void partId(std::string part);
    void acknowledge();
    void retry();
    void apply(Json candidate,bool save,Reply reply); // save=false 仅校验，切换时必须已暂停
    void history(Filter filter,Reply reply);
    void detail(std::string id,Reply reply);
    void linkVideo(std::string id,std::string reference,Reply reply);
    void review(std::string id,int64_t lastReview,std::string reviewer,std::string decision,std::string reason,Reply reply);
    void statistics(Filter filter,Reply reply);
    void events(Reply reply);
    void discardReviewDraft();
    void cancelExportDialog();
    void exportCsv(Filter filter,fs::path path,Reply reply,Report type=Report::Inspections);
    void systemInfo(Reply reply);
    void diagnostics(fs::path path,Reply reply);
private:
    void saveCapture(std::shared_ptr<const Frame> frame,Reply reply,
                     std::function<Json(const Frame&,const Json&)> write);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
