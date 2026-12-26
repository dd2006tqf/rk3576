#include "ui/window_impl.hpp"
#include "ui/pages/preview.hpp"
#include "ui/dialogs/sample_dialog.hpp"
#include "ui/format.hpp"
#include "ui/widgets/picture.hpp"
#include "ui/widgets/theme.hpp"
#include "ui/widgets/widgets.hpp"
#include "camera/preview/preview.hpp"
#include "common/signals.hpp"
#include "inspection/cycle/guidance.hpp"
#include <QDateTime>
#include <algorithm>
#include <cmath>

namespace iv {
namespace {
const cv::Mat* selectLayer(QTabBar* tabs,QLabel* hint,Picture* picture,const View& v) {
    const cv::Mat* source[]={nullptr,&v.locked,&v.overlay,&v.aligned,&v.heatmap,&v.pose,&v.rulesHeatmap};
    tabs->setTabText(4,v.rulesHeatmap.empty()?"热图":"模型热图");
    tabs->setTabVisible(6,!v.rulesHeatmap.empty());
    const QString unavailable=v.busy?"正在处理":v.locked.empty()?"等待锁帧":"本次未生成此图  "+str(v.reason);
    for(int i=1;i<tabs->count();++i) {
        tabs->setTabEnabled(i,!source[i]->empty());
        tabs->setTabToolTip(i,source[i]->empty()?unavailable:QString());
    }
    const int i=tabs->currentIndex();
    picture->setViewKey(i<=0||v.id.empty()?QString():str(v.id)+(i==3||i==4||i==6?"/aligned":"/raw"));
    QString text;
    if(i==5) text="青色轮廓  ·  金色拟合边";
    else if(i==4 || i==6) text="相对强度";
    else if(i==2) text="S 划痕  D 磕碰  C 缺口  B 检索热点";
    else if(i==1 && v.overlay.empty()) text="缺陷叠图  ·  "+unavailable;
    hint->setText(text);
    return source[std::max(i,0)];
}

QString imagingSummary(const Json& q,double maxSaturation) {
    if(!field(q,"laplacian_variance").is_number() || !field(q,"saturation_ratio").is_number() ||
       !field(q,"laplacian_variance_min").is_number()) return {};
    const auto ratio=q.at("saturation_ratio").get<double>();
    const auto focus=q.at("laplacian_variance").get<double>();
    const auto minFocus=q.at("laplacian_variance_min").get<double>();
    // Do not round a failing measurement onto the acceptable boundary.
    return QString("端面过曝 %1%（上限 %2%）  清晰度 %3（%4 %5）")
        .arg(ratio>maxSaturation?std::ceil(1000*ratio)/10:100*ratio,0,'f',1)
        .arg(100*maxSaturation)
        .arg(focus<minFocus?std::floor(10*focus)/10:focus,0,'f',1)
        .arg(q.contains("focus_block")?"常规":"最低").arg(minFocus)
        +((field(q,"quality_tolerance")=="ring_edges" || field(q,"quality_tolerance")=="smooth_ring")
          ?" · 边缘已核对":"");
}
} // namespace

class Window::LivePage final:public Page {
    // 只在结果标签实际完成绘制时记一次。切换到其他页面期间不产生 UI 时间。
    class Verdict final : public QLabel {
        Station& station;
        std::string current,painted;
    public:
        explicit Verdict(Station& s):station(s) {
            setObjectName("result");
            setTextFormat(Qt::PlainText);
        }
        void display(const std::string& id,const QString& title) {
            if(id!=current) {
                current=id;
                update();
            }
            setText(title);
        }
        void paintEvent(QPaintEvent* event) override {
            QLabel::paintEvent(event);
            if(!current.empty() && painted!=current && isVisible() && !window()->isMinimized()) {
                painted=current;
                station.resultPainted(current,monoUs());
            }
        }
    };

    Verdict* result=new Verdict(station);
    QLabel *previewInfo=label({}, "sub"), *lockedInfo=label({}, "sub"),
           *reason=label(), *duration=label({}, "sub"), *output=label(), *mark=label(),
           *throughput=label({}, "sub"), *recent=label(), *layerHint=label({}, "sub");
    QWidget* liveBox=nullptr;
    QPushButton* sample=button("实物采样与标注","primary");
    Picture *live=new Picture("等待相机信号"), *locked=new Picture("等待锁定单件");
    QTabBar* layers=tabs({"现场预览","锁定原图","缺陷叠图","对齐图","热图","定位图","规则热图"});
    QLineEdit* part=edit("实物号（可选）");
    QLineEdit* pilotId=edit("练习件号，空台留空");
    QPushButton *emptySeries=button("空台连拍"), *partSeries=button("良品连拍");
    QPushButton *trigger=button("手动抓拍","primary"), *ack=button("消音"), *last=button("查看记录"),
                *trialLive=button("保存试拍");
    std::string lastId;

public:
    explicit LivePage(Window& window):Page(window) {
        if(host.replaying) layers->setTabText(0,"回放画面");
        auto images=row(col);
        col->setStretch(0,1);
        auto streaming=panel(host.replaying?"回放画面":"现场预览");
        liveBox=streaming->parentWidget();
        streaming->addWidget(live,1);
        streaming->addWidget(previewInfo);
        images->addWidget(liveBox,1);
        auto selected=panel();
        selected->addWidget(layers);
        selected->addWidget(locked,1);
        auto caption=row(selected);
        lockedInfo->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        caption->addWidget(lockedInfo,1);
        caption->addWidget(layerHint);
        images->addWidget(selected->parentWidget(),1);
        auto verdict=panel(bench(config)?"本件判定 · 试运行":"本件判定");
        verdict->parentWidget()->setFixedWidth(264);
        auto line=row(verdict);
        line->addWidget(mark);
        line->addWidget(result,1);
        reason->setWordWrap(true);
        reason->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
        reason->setMinimumHeight(40);
        verdict->addWidget(reason,1);
        verdict->addWidget(duration);
        verdict->addWidget(output);
        verdict->addWidget(ack);
        verdict->addSpacing(10);
        verdict->addWidget(label("最近提交","sub"));
        verdict->addWidget(recent);
        verdict->addWidget(last);
        images->addWidget(verdict->parentWidget());
        auto controls=row(col);
        if(bench(config)) throughput->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        controls->addWidget(throughput,1);
        controls->addWidget(part);
        controls->addWidget(sample);
        sample->setToolTip("锁定一张原图，按实物号录入开发样本。采集不计入产量。");
        connect(sample,&QPushButton::clicked,this,[this]{openSampleDialog(station,&host);});
        controls->addWidget(trialLive);
        controls->addWidget(emptySeries);
        controls->addWidget(pilotId);
        controls->addWidget(partSeries);
        controls->addWidget(trigger);
        connect(emptySeries,&QPushButton::clicked,this,[this]{station.burst(true,{});});
        connect(partSeries,&QPushButton::clicked,this,[this]{
            station.burst(false,pilotId->text().trimmed().toStdString());
        });
        emptySeries->setToolTip("移走所有工件。每次连续保存 5 张空台原图。");
        partSeries->setToolTip("摆正一颗良品并松手，按实物号连续保存 5 张原图。");
        connect(part,&QLineEdit::textEdited,this,[this](const QString& id){station.partId(id.trimmed().toStdString());});
        connect(trigger,&QPushButton::clicked,this,[this]{station.trigger();});
        connect(trialLive,&QPushButton::clicked,this,&LivePage::saveTrial);
        connect(ack,&QPushButton::clicked,this,[this]{station.acknowledge();});
        connect(last,&QPushButton::clicked,this,[this]{
            host.openHistory(QDate(1970,1,1).startOfDay(),QDate::currentDate().addDays(1).startOfDay(),{},0,str(lastId));
        });
    }

    void saveTrial() {
        station.trial(captureOnly(config)?pilotId->text().trimmed().toStdString():std::string{});
    }

    void refresh(const View& v) {
        trialLive->setEnabled(canSaveTrial(v));
        if(!isCurrent()) return;
        displayImages(v);
        const bool valid=!v.busy && v.current!=Decision::None;
        const char* color=ice;
        int icon=0;
        if(valid) {
            color=v.current==Decision::OK?mint:v.current==Decision::Review?amber:red;
            icon=v.current==Decision::OK?5:v.current==Decision::NG?6:7;
        } else if(v.state==State::Fault) { color=red;icon=7; }
        const bool clearingOk=bench(config) && v.okAwaitingClear && !valid && !v.busy && !v.paused &&
            v.state==State::WaitClear && v.error.empty() && v.last==Decision::OK && !v.lastId.empty();
        QString state=v.state==State::Fault?"故障":v.busy?"处理中":v.playbackEnded?"已结束":captureOnly(config)?"采样":v.paused?"已暂停":clearingOk?"待清台":"待检测";
        result->display(valid?v.lastId:std::string(),valid?QString(name(v.current)):state);
        mark->setPixmap(symbol(icon,color).pixmap(34,34));
        tint(result,color);
        reason->setText((valid && v.current==Decision::NG?QString("请隔离本件  "):QString())+str(valid?v.reason:v.hint));
        reason->setToolTip(reason->text());
        duration->setText(valid?QString("提交耗时    %1 ms").arg(v.elapsedMs):"提交耗时    —");
        lastId=v.lastId;
        recent->setText(lastId.empty()?"暂无记录":QString("%1    …%2").arg(name(v.last),str(lastId).right(8)));
        recent->setToolTip(str(lastId));
        last->setEnabled(!lastId.empty());
        const auto& q=v.paused?v.pausedQuality:v.quality;
        const bool fresh=bench(config) && v.preview && v.cameraOk && v.error.empty() &&
            !v.busy && !v.ngNeedsAck && field(q,"session")==v.preview->session &&
            std::abs(v.preview->mono-q.value("frame_mono_ms",int64_t{}))<=
                (v.paused ? 400 : config.at("gate").at("max_gap_ms").get<int>());
        output->setText(outputText(v));
        if(bench(config)) {
            if(!v.error.empty()) reason->setText(str(v.error));
            else if(v.paused && v.ngNeedsAck) reason->setText("上件 NG 尚未确认。\n隔离后按 X2 或点「确认 NG」。");
            else if(v.paused && host.hasBackgrounds && (host.applying || field(v.background,"busy")==true))
                reason->setText("正在更新背景，保持空台静止。");
            else if(v.paused && host.hasBackgrounds && !val(v.background,"error","").isEmpty())
                reason->setText("背景加载失败。请在「参数配置」中恢复原木桌或重新学习。");
            else if(v.paused) reason->setText(pausedAdvice(q,fresh));
            else if(valid && v.current==Decision::Review) {
                auto why=specReason(str(v.reason),field(v.evidence,"quality"));
                if(!why.isEmpty()) reason->setText(why);
                else if(v.interruption==Interruption::PresenceLost) reason->setText(str(v.reason));
                else reason->setText(v.reason=="hole_borderline"?"孔径在定位范围外，请人工复核。":"待复核，单独留件。查看记录。");
            }
            else if(clearingOk) reason->setText("上件 OK 已保存\n"+str(v.hint));
            reason->setToolTip(reason->text());
        }
        updateControls(v);
        updateThroughput(v,valid,q,fresh);
    }

private:
    void displayImages(const View& v) {
        bool wide=host.width()>=1380;
        liveBox->setVisible(wide);
        layers->setTabVisible(0,!wide);
        QString frame=v.preview?QString("帧 %1    %2 × %3").arg(v.preview->seq)
                       .arg(v.preview->bgr.cols).arg(v.preview->bgr.rows):"等待图像";
        if(!v.cameraOk && v.preview) frame.prepend("最后一帧  ·  ");
        if(bench(config) && v.cameraOk) {
            frame=QString("孔对准十字  ·  X1 %1    X2 %2    帧 %3")
                .arg(field(v.devices,"linked")!=true?"离线":field(v.devices,"in_place")==true?"遮挡":"空闲",
                     field(v.devices,"linked")!=true?"离线":field(v.devices,"pressed")==true?"按下":"松开")
                .arg(v.preview?v.preview->seq:0);
            if(v.preview) {
                if(auto mean=previewGrayMean(v.preview->bgr,config.at("roi_xywh"))) {
                    frame+=QString("    青框灰度 %1").arg(*mean,0,'f',1);
                    const auto active=val(v.background,"active","factory");
                    if(host.hasBackgrounds && active!="factory") frame+="   ·   "+backgroundTitle(active);
                    else {
                        const auto& limits=config.at("gate").at("quality").at("frame_mean_range");
                        frame+=QString("（%1～%2）").arg(limits[0].get<double>()).arg(limits[1].get<double>());
                    }
                }
            }
        }
        previewInfo->setText(frame);
        if(wide) showPreview(*live,v,config,station);
        const auto layer=selectLayer(layers,layerHint,locked,v);
        if(!layer && !wide) showPreview(*locked,v,config,station);
        else {
            locked->guide=QRectF();
            locked->display(layer?*layer:v.locked);
        }
        QString lockedLabel=v.locked.empty()?"暂无锁定图":QString("锁定帧 %1   ·   …%2").arg(v.lockedSeq).arg(str(v.id).right(8));
        lockedInfo->setText(!layer&&!wide?frame:lockedLabel);
        lockedInfo->setToolTip(str(v.id));
    }

    QString outputText(const View& v) const {
        if(!bench(config) && !industrial(config)) return "现场输出未启用";
        if(field(v.devices,"ro_valid")!=true) return "输出未知";
        if(!bench(config)) return "回读  "+hexMask(v.devices,"ro_mask")+(v.muted?"    已消音":"");
        const auto& mask=field(v.devices,"ro_mask");
        if(mask==signal::redBuzzer) return "回读  红灯 + 蜂鸣";
        if(mask==signal::red) return "回读  红灯 · 已消音";
        if(mask==signal::green) {
            if(field(v.devices,"green_verified")==true) return "回读  绿灯";
            return field(v.devices,"bench_y1_pulse")==true?"回读  绿灯 · 试用":"异常  Y1 未许可却开启";
        }
        if(mask==signal::yellow) return "回读  黄灯";
        return mask==signal::off?"回读  全关":"输出异常";
    }

    static QString pausedAdvice(const Json& q,bool fresh) {
        auto advice=fresh?specReason(val(q,"reason",""),q):QString();
        if(fresh && field(q,"face_adjusting")==true)
            advice="自动测光中，请保持工件不动";
        else if(fresh && q.contains("face_limit") && q.contains("reason") && q.at("reason")!="empty")
            advice=val(q,"face_limit")+"，请检查端面反光";
        if(advice.isEmpty() && fresh && q.contains("reason") && q.at("reason")!="empty") {
            Observation ob;
            ob.reason=q.at("reason").get<std::string>();
            ob.quality=q;
            advice=str(observationHint(ob));
        }
        if(advice.isEmpty() && fresh && q.contains("laplacian_variance") && !q.contains("reason"))
            advice=q.contains("through_notch") ? "疑似贯通缺口，尚未触发" : "当前成像可用，尚未检测";
        return advice.isEmpty()?"青框只留底板，抽出 X1 纸片。\n点「开始接件」启用声光。":
            advice+"\n清台后再开始接件。";
    }

    void updateControls(const View& v) {
        ack->setVisible(industrial(config));
        ack->setText(v.state==State::Fault?"确认恢复":v.paused && v.ngNeedsAck?"确认 NG":"消音");
        ack->setEnabled(v.state==State::Fault || v.ngNeedsAck || (!v.muted&&v.current==Decision::NG));
        bool sampling=captureOnly(config);
        trialLive->setVisible(sampling);
        pilotId->setVisible(sampling);
        pilotId->setEnabled(!v.sampling);
        for(auto b:{emptySeries,partSeries,sample}) {
            b->setVisible(sampling);
            b->setEnabled(!v.sampling && v.cameraOk && v.error.empty() && !host.applying);
        }
        part->setVisible(!sampling);
        part->setEnabled(!v.busy);
        trigger->setVisible(!sampling && !bench(config));
        trigger->setEnabled(v.cameraOk&&!v.paused&&!v.busy&&v.state==State::Stabilizing);
    }

    void updateThroughput(const View& v,bool valid,const Json& q,bool fresh) {
        auto line=QString("%1 FPS      跳帧 %2      忙碌拒绝 %3      在途 %4 / 1")
            .arg(v.fps,0,'f',1).arg(v.skipped).arg(v.rejected).arg(int(v.busy));
        if(bench(config)) {
            // Keep a committed result tied to its own measurements during removal.
            QString compact;
            if(valid || fresh) {
                const auto& shown=valid?field(v.evidence,"quality"):q;
                auto imaging=imagingSummary(shown,config.at("gate").at("quality").at("saturation_ratio_max"));
                if(field(shown,"face_adjusting")==true) imaging="调节曝光中";
                else if(field(shown,"face_backlight_off")==true)
                    imaging="端面自动测光   "+imaging;
                else if(field(shown,"face_ticks").is_number_integer() && shown.at("face_ticks")>0)
                    imaging=QString("端面测光 %1 ms   ").arg(shown.at("face_ticks").get<int>()/10.)+imaging;
                const auto spec=specSummary(shown);
                if(!imaging.isEmpty()) {
                    const auto info=(valid?"锁定帧  ":v.paused?"暂停预览  ":"现场  ")+imaging;
                    auto metrics=info+(spec.isEmpty()?QString():"    ·    "+spec);
                    compact=metrics+QString("    ·    %1 FPS").arg(v.fps,0,'f',1);
                    line=metrics+"    ·    "+line;
                } else if(!spec.isEmpty()) line+="      ·      "+spec;
            }
            throughput->setToolTip(line);
            if(!compact.isEmpty() && throughput->fontMetrics().horizontalAdvance(line)>throughput->width())
                line=compact;
            line=throughput->fontMetrics().elidedText(line,Qt::ElideRight,throughput->width());
        }
        throughput->setText(line);
    }
};

void Window::addLivePage() {
    livePage=new LivePage(*this);
    pages->addWidget(livePage);
}

void Window::refreshLive(const View& v) {livePage->refresh(v);}
void Window::saveTrial() {livePage->saveTrial();}
}
