#include "ui/window_impl.hpp"
#include "ui/export_path.hpp"
#include "ui/format.hpp"
#include "ui/history/release_history.hpp"
#include "ui/panels/device_panel.hpp"
#include "ui/panels/system_info.hpp"
#include "ui/widgets/plot.hpp"
#include "ui/widgets/theme.hpp"
#include "ui/widgets/widgets.hpp"
#include <QFileDialog>
#include <QGridLayout>
#include <QScrollArea>

namespace iv {
namespace {
QVBoxLayout* releasePanel(QLabel* backendStatus,QPlainTextEdit* log,QWidget* parent,Station& station) {
    auto timeline=panel("通信、报警与确认记录");
    backendStatus->setWordWrap(true);
    auto versions=row(timeline);
    versions->addWidget(backendStatus,1);
    auto info=button("主板与进程");
    versions->addWidget(info);
    QObject::connect(info,&QPushButton::clicked,parent,[parent,&station]{openSystemInfo(parent,station);});
    auto history=button("发布记录");
    versions->addWidget(history);
    QObject::connect(history,&QPushButton::clicked,parent,[parent]{openReleaseHistory(parent);});
    timeline->addWidget(log,1);
    return timeline;
}

QString eventMessage(const Json& row) {
    auto code=val(row,"event_code");
    auto body=val(row,"details_json");
    if(code!="FAULT" && code!="FAULT_FOLLOWUP" && code!="RESOURCES") return body;
    auto data=Json::parse(body.toStdString(),nullptr,false);
    if(!data.is_object()) return body;
    if(code=="RESOURCES") return "RSS "+val(field(data,"metrics"),"rss_kib")+" KiB    详见主板与进程";
    auto affected=val(data,"pending_id",val(data,"inspection_id",""));
    return val(data,"reason","")+"    故障时间线 "+val(data,"clip_id")+
           (affected.isEmpty()?QString():"    受影响检测号 "+affected);
}
} // namespace

class Window::DevicePage final:public Page,private DevicePanel {
    int64_t nextDevice=0;
public:
    explicit DevicePage(Window& window):Page(window) {
        auto controls=row(col);
        alarm->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        controls->addWidget(alarm,1);
        auto retry=button(host.replaying?"重开回放":"重试连接");
        controls->addWidget(retry);
        controls->addWidget(confirm);
        controls->addWidget(refresh);
        auto capture=button("导出采集明细");
        if(host.replaying) capture->hide();
        capture->setToolTip("本次运行最近 4096 条相机出队记录。复制量计入主界面预览，预览状态未确定时留空。");
        controls->addWidget(capture);
        bindReport(capture,Report::Capture,"capture.csv",[]{return Filter{};});
        controls->addWidget(diagnose);
        connect(retry,&QPushButton::clicked,this,[this]{station.retry();});
        connect(confirm,&QPushButton::clicked,this,[this]{station.acknowledge();});
        connect(refresh,&QPushButton::clicked,this,[this]{events();});
        connect(diagnose,&QPushButton::clicked,this,[this]{
            auto path=QFileDialog::getSaveFileName(&host,"导出诊断记录",exportPath("diagnostics.json"),"JSON (*.json)");
            if(!canExport(&host,path)) {station.cancelExportDialog();return;}
            diagnose->setEnabled(false);
            station.diagnostics(path.toStdString(),queued([this,path](Json,std::string e){
                diagnose->setEnabled(true);
                report(e.empty()?"诊断记录已保存   "+path:str(e),!e.empty());
            }));
        });
        auto scroll=new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto surface=new QWidget;
        auto grid=new QGridLayout(surface);
        grid->setContentsMargins(0,0,0,0);
        grid->setSpacing(10);
        auto add=[grid](int r,int c,QString name,QLabel* body,int icon){
            auto box=panel();
            auto title=row(box);
            auto glyph=label();
            glyph->setPixmap(symbol(icon).pixmap(20,20));
            title->addWidget(glyph);
            title->addWidget(label(name,"title"),1);
            body->setWordWrap(true);
            body->setTextInteractionFlags(Qt::TextSelectableByMouse);
            body->setAlignment(Qt::AlignLeft|Qt::AlignTop);
            box->addWidget(body,1);
            grid->addWidget(box->parentWidget(),r,c);
        };
        add(0,0,"相机与成像",camInfo,0);
        add(0,1,"CAN 输入",can,4);
        add(0,2,"现场输出   /   HEX",ro,1);
        add(1,0,bench(config)?"RS485 光照原始值":"RS485 照度",light,3);
        auto chart=panel(bench(config)?"光照与过曝率   /   近 60 秒":"照度与过曝率   /   近 60 秒");
        auto legend=row(chart);
        auto lx=label(bench(config)?"原始值 · 未换算":"照度 · 虚线为限值","sub");
        auto glare=label("过曝率","sub");
        tint(lx,mint);
        tint(glare,amber);
        legend->addWidget(lx,1);
        legend->addWidget(glare);
        chart->addWidget(illumination,1);
        grid->addWidget(chart->parentWidget(),1,1);
        add(1,2,"Modbus TCP   /   只读",network,4);
        auto timeline=releasePanel(backendStatus,log,&host,station);
        grid->addWidget(timeline->parentWidget(),2,0,1,3);
        grid->setRowStretch(2,1);
        for(int i=0;i<3;++i) grid->setColumnStretch(i,1);
        scroll->setWidget(surface);
        col->addWidget(scroll,1);
    }

    void resetTrend() {
        illumination->points.clear();
        illumination->secondary.clear();
        nextDevice=0;
    }

    void refreshState(const View& v) {
        backendStatus->setText(backendText(v.backend)+"    "+val(v.backend,"reason",""));
        backendStatus->setToolTip(host.mode->toolTip());
        auto t=monoMs();
        if(t>=nextDevice) {
            updateDevices(v,config,isCurrent(),host.green->text());
            nextDevice=t+195;
        }
    }

    void events() {
        if(!refresh->isEnabled()) return;
        refresh->setEnabled(false);
        station.events(queued([this](Json rows,std::string e){
            refresh->setEnabled(true);
            if(!e.empty()) {report(str(e),true);return;}
            QStringList lines;
            for(auto& item:rows) lines.append(stamp(item,"utc_ms")+"    "+val(item,"device")+"    "+val(item,"event_code")
                +"    "+val(item,"inspection_id","")+"    "+eventMessage(item));
            log->setPlainText(lines.isEmpty()?"暂无事件":lines.join("\n"));
        }));
    }
};

void Window::addDevicePage() {
    devicePage=new DevicePage(*this);
    pages->addWidget(devicePage);
}

void Window::refreshDevices(const View& v) {devicePage->refreshState(v);}
void Window::resetDeviceTrend() {devicePage->resetTrend();}
void Window::events() {devicePage->events();}
}
