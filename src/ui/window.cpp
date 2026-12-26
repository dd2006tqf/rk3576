#include "ui/window_impl.hpp"
#include "ui/export_path.hpp"
#include "ui/format.hpp"
#include "ui/widgets/theme.hpp"
#include "ui/widgets/widgets.hpp"
#include "inspection/cycle/guidance.hpp"
#include <QFileDialog>
#include <QTimer>
#include <algorithm>

namespace iv {
Window::Page::Page(Window& window):
    host(window),station(host.station),config(host.config),col(new QVBoxLayout(this)) {
    col->setContentsMargins(0,0,0,0);
    col->setSpacing(10);
}

Reply Window::Page::queued(Reply callback) {
    return [this,cb=std::move(callback)](Json data,std::string failure){
        QMetaObject::invokeMethod(this,[cb,data=std::move(data),failure=std::move(failure)]() mutable {
            cb(std::move(data),std::move(failure));
        },Qt::QueuedConnection);
    };
}

void Window::Page::bindReport(QPushButton* control,Report type,QString name,std::function<Filter()> filter) {
    connect(control,&QPushButton::clicked,this,[this,control,type,name,filter=std::move(filter)]{
        auto f=filter();
        if(f.begin>=f.end) {report("截止时间应晚于起始时间",true);return;}
        auto file=QFileDialog::getSaveFileName(&host,control->text(),exportPath(name),"CSV (*.csv)");
        if(!canExport(&host,file)) {station.cancelExportDialog();return;}
        control->setEnabled(false);
        station.exportCsv(f,file.toStdString(),queued([this,control,file](Json data,std::string error){
            control->setEnabled(true);
            if(!error.empty()) {report(str(error),true);return;}
            QString message="已导出 "+val(data,"rows")+" 条";
            if(data.value("discarded",uint64_t{})>0) message+="，已滚动移除 "+val(data,"discarded")+" 条";
            report(message+"    "+file);
        }),type);
    });
}

void Window::report(QString message,bool failed) {
    if(failed) {
        error->setText("最近异常   "+message);
        error->setToolTip(message);
    }
    notice->setText(message);
    notice->setToolTip(message);
}

void Window::navigate(int index) {
    nav->button(index)->setChecked(true);
    pages->setCurrentIndex(index);
    if(index==History) searchHistory();
    if(index==Stats) statistics();
    if(index==Devices) events();
}

Window::Window(Station& s):station(s),config(s.config()),replaying(config.contains("replay_input")),
    hasBackgrounds(!replaying && bench(config) && config.contains("bench_specs")),
    mode(label()),camera(label()),green(label()),notice(label({},"sub")),error(label()),
    hint(button("初始化")),pause(button("暂停接件")) {
    setWindowTitle(replaying?"隔离回放 · 工业视觉质检工作台":"工业视觉质检工作台");
    setWindowIcon(symbol(0));
    setStyleSheet(theme);
    resize(1360,800);
    auto root=new QWidget;
    setCentralWidget(root);
    auto layout=new QVBoxLayout(root);
    layout->setContentsMargins(16,12,16,10);
    layout->setSpacing(10);
    auto top=row(layout);
    auto logo=label();
    logo->setPixmap(symbol(0,mint).pixmap(32,32));
    top->addWidget(logo);
    top->addWidget(label(replaying?"隔离回放":"视觉质检","brand"));
    top->addSpacing(14);
    for(auto title:{"实时检测","参数配置","历史与复核","质量统计","设备监控"}) {
        int index=nav->buttons().size();
        auto b=button(title,"nav");
        b->setIcon(symbol(index));
        b->setIconSize({20,20});
        b->setCheckable(true);
        nav->addButton(b,index);
        top->addWidget(b);
        connect(b,&QPushButton::clicked,this,[this,index]{navigate(index);});
    }
    nav->button(Live)->setChecked(true);
    if(bench(config)) {
        nav->button(Config)->setEnabled(config.contains("bench_specs"));
        nav->button(Config)->setToolTip(config.contains("bench_specs")?"学习空台或切换底板":"当前配方绑定实拍背景和模板");
        pause->setToolTip("开始接件后启用声光。Y1 状态见顶部，试用绿灯仅提示本件 OK，禁止放行。");
    }
    if(replaying) {
        nav->button(Live)->setText("回放检测");
        nav->button(Config)->setEnabled(false);
        nav->button(Config)->setToolTip("回放只读加载已有配方");
    }
    top->addStretch();
    top->addWidget(pause);
    connect(pause,&QPushButton::clicked,this,[this]{
        auto v=station.view();
        if(v.playbackEnded) station.retry();
        else station.pause(!v.paused);
    });
    auto bar=row(layout);
    bar->addWidget(camera);
    bar->addSpacing(10);
    mode->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    bar->addWidget(mode,1);
    bar->addWidget(green);
    hint->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    bar->addWidget(hint,1);
    connect(hint,&QPushButton::clicked,this,[this]{navigate(Devices);});
    layout->addWidget(pages,1);
    auto foot=row(layout);
    for(auto l:{notice,error}) {
        foot->addWidget(l,1);
        l->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    }
    tint(error,amber);
    error->setAlignment(Qt::AlignRight|Qt::AlignVCenter);
    addLivePage();
    addConfigPage();
    addHistoryPage();
    addStatsPage();
    addDevicePage();
    auto timer=new QTimer(this);
    connect(timer,&QTimer::timeout,this,[this]{tick();});
    timer->start(66);
    tick();
}

void Window::tick() {
    auto v=station.view();
    const auto& message=v.message();
    if(message!=previousMessage&&!message.empty()) report(str(message));
    previousMessage=message;
    if(v.error!=previousError&&!v.error.empty()) report(str(v.error),true);
    if(!previousError.empty() && v.error.empty() && error->toolTip()==str(previousError)) {
        error->clear();
        error->setToolTip({});
    }
    previousError=v.error;
    camera->setText(replaying?(v.playbackEnded?"●  回放结束":v.paused?"●  回放暂停":"●  本地回放"):
                    v.cameraOk?"●  相机在线":"●  相机离线");
    tint(camera,v.cameraOk?mint:amber);
    bool site=industrial(config);
    mode->setText(val(config,"station_id")+"    /    "+val(config,"version")+"    ·    "+
        (site?"工业":"视觉")+"    ·    "+val(config,"mode")+"    /    "+backendText(v.backend));
    if(bench(config)) mode->setText("像素试运行 · 仅供参考，禁止放行");
    mode->setToolTip(backendInfo(v.backend));
    green->setText(replaying?"独立库 · 无现场输出":!site?"现场灯未启用":
                   field(v.devices,"bench_y1_pulse")==true?"绿灯试用 · 2 秒":
                   field(v.devices,"green_verified")==true?"实体绿灯已许可":"实体绿灯未启用");
    if(bench(config)) green->setToolTip(field(v.devices,"green_verified")==true?"仅提示本件 OK，禁止放行":
        val(field(field(v.devices,"can"),"green_permit"),"reason","等待设备状态"));
    tint(green,dim);
    bool ready=!v.paused&&!v.busy&&v.cameraOk&&v.state==State::WaitPart&&!captureOnly(config);
    const bool loading=bench(config) && !v.paused && !v.busy && v.error.empty() &&
        v.state==State::WaitClear && field(v.quality,"waiting_for_light")==true;
    const bool metering=ready && bench(config) && v.error.empty() && field(v.quality,"face_adjusting")==true;
    const bool checkImage=ready && bench(config) && v.error.empty() &&
        (metering || needsImageCheck(v.quality));
    const bool focusing=checkImage && field(v.quality,"checking_focus")==true;
    auto status=(replaying?QString("回放   "):metering || focusing?QString("请稍候   "):checkImage?QString("检查成像   "):ready?QString("可接件   "):
                 loading?QString("放件中   "):QString("暂不接件   "))+str(v.error.empty()?v.hint:v.error);
    const bool updating=hasBackgrounds && (applying || field(v.background,"busy")==true);
    const bool badBackground=hasBackgrounds && !val(v.background,"error","").isEmpty();
    if(v.paused && v.error.empty() && !v.ngNeedsAck) {
        if(updating) status="正在更新背景，请保持空台静止";
        else if(badBackground) status="背景加载失败，请打开「参数配置」";
    }
    hint->setText(hint->fontMetrics().elidedText(status,Qt::ElideRight,std::max(80,hint->width()-32))+"  ›");
    hint->setToolTip(status);
    tint(hint,v.state==State::Fault?red:ready && !checkImage?mint:amber);
    pause->setText(replaying?(v.playbackEnded?"重新播放":v.paused?"继续播放":"暂停播放"):
                   v.paused?"开始接件":"暂停接件");
    pause->setEnabled(!applying && !updating && (!bench(config) || !v.paused ||
        (!badBackground && v.error.empty() && !v.ngNeedsAck && v.cameraOk && !v.busy && field(v.devices,"linked")==true &&
         field(v.devices,"lux_ok")==true && field(v.devices,"ro_valid")==true)));
    refreshLive(v);
    refreshConfig(v);
    refreshDevices(v);
}

std::unique_ptr<QMainWindow> makeWindow(Station& station) {
    return std::make_unique<Window>(station);
}
}
