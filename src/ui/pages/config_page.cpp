#include "ui/window_impl.hpp"
#include "ui/pages/preview.hpp"
#include "ui/dialogs/lighting_dialog.hpp"
#include "ui/dialogs/roi_dialog.hpp"
#include "ui/dialogs/sample_library.hpp"
#include "ui/format.hpp"
#include "ui/panels/background_panel.hpp"
#include "ui/widgets/picture.hpp"
#include "ui/widgets/theme.hpp"
#include "ui/widgets/widgets.hpp"
#include "camera/preview/preview.hpp"
#include "common/files.hpp"
#include <QComboBox>
#include <QFileDialog>
#include <QMessageBox>
#include <QRunnable>
#include <QTabWidget>
#include <QThreadPool>
#include <array>

namespace iv {
class Window::ConfigPage final:public Page {
    Picture* test=new Picture("等待相机信号");
    QPushButton *lighting=nullptr, *trial=nullptr, *validate=nullptr, *save=nullptr;
    QTabWidget* groups=nullptr;
    QPushButton *roi=nullptr, *library=nullptr;
    std::unique_ptr<BackgroundPanel> backgrounds;
    QThreadPool imaging;
    bool preparing=false;
    QLineEdit *draft=nullptr;
    QLabel *applyInfo=nullptr, *constraint=nullptr;

public:
    explicit ConfigPage(Window& window):Page(window) {
        if(host.hasBackgrounds) {
            backgrounds=std::make_unique<BackgroundPanel>(col,test,config);
            connect(backgrounds->learn,&QPushButton::clicked,this,[this]{
                changeBackground(backgrounds->target->currentData().toString(),true);
            });
            connect(backgrounds->activate,&QPushButton::clicked,this,[this]{
                changeBackground(backgrounds->target->currentData().toString(),false);
            });
            connect(backgrounds->restore,&QPushButton::clicked,this,[this]{changeBackground("factory",false);});
            return;
        }
        lighting=button("打光采集");
        trial=button("保存试拍");
        connect(trial,&QPushButton::clicked,&host,&Window::saveTrial);
        validate=button("校验配方");
        save=button("保存并应用","primary");
        groups=new QTabWidget;
        roi=button("框选检测区");
        library=button("样本清单与导出");
        draft=edit("新版本");
        applyInfo=label();
        constraint=label({},"sub");
        auto panes=row(col);
        col->setStretch(0,1);
        auto left=panel("配方草稿");
        auto first=row(left);
        first->addWidget(label("版本"));
        first->addWidget(draft,1);
        auto reset=button("重新载入生效值");
        first->addWidget(reset);
        auto bind=button("读取当前相机");
        first->addWidget(bind);
        connect(bind,&QPushButton::clicked,this,[this]{bindCamera();});
        auto protocol=button("选择照度协议");
        first->addWidget(protocol);
        connect(protocol,&QPushButton::clicked,this,[this]{
            auto path=QFileDialog::getOpenFileName(&host,"选择已登记的协议档案","config","JSON (*.json)");
            if(path.isEmpty()) return;
            try {
                auto section=Json::parse(editor(4)->toPlainText().toStdString());
                const fs::path file=path.toStdString();
                if(!fs::is_regular_file(file) || fs::file_size(file)>1024*1024)
                    throw std::invalid_argument("请选择小于 1 MiB 的协议文件");
                auto& light=section.at("light");
                light["protocol_file"]=file.string();
                light["protocol_sha256"]=fileHash(file);
                editor(4)->setPlainText(jsonText(section));
                groups->setCurrentIndex(4);
                applied("已写入草稿。请核对串口和照度窗，应用前可先校验协议与采样档案。",false);
            } catch(const std::exception& e) {applied(str(e.what()),true);}
        });
        for(auto title:{"相机与曝光","检测区","质量门禁","算法与工位","通信与存储"})
            groups->addTab(new QPlainTextEdit,title);
        groups->setTabToolTip(0,"camera.transfer 可填 direct（默认）、copy_async 或 YUYV 的 rga。camera.fps 可指定整数帧率。");
        groups->setTabToolTip(4,"切换通信参数需暂停并排空在途任务。保存时重新连接并自检，存储目录与工位身份需停机修改。");
        left->addWidget(groups,1);
        left->addWidget(label("检测区按校正后图像的左、上、宽、高填写像素值。","sub"));
        panes->addWidget(left->parentWidget(),5);
        auto right=panel("相机预览   /   当前生效参数");
        right->addWidget(test,1);
        right->addWidget(label("试拍保存原图，不计入产量。","sub"));
        auto imageActions=row(right);
        imageActions->addWidget(lighting);
        lighting->setToolTip("在采集模式下锁定单帧，记录灯位、入射方向、曝光和端面过曝率。");
        connect(lighting,&QPushButton::clicked,this,[this]{openLightingDialog(station,&host);});
        imageActions->addWidget(trial);
        imageActions->addWidget(roi);
        imageActions->addWidget(library);
        connect(roi,&QPushButton::clicked,this,[this]{pickRoi();});
        connect(library,&QPushButton::clicked,this,[this]{openSampleLibrary(config,&host);});
        panes->addWidget(right->parentWidget(),4);
        applyInfo->setWordWrap(true);
        applyInfo->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        applyInfo->setMaximumHeight(60);
        col->addWidget(applyInfo);
        auto actions=row(col);
        actions->addWidget(constraint,1);
        actions->addWidget(validate);
        actions->addWidget(save);
        connect(reset,&QPushButton::clicked,this,[this]{loadConfig();});
        connect(validate,&QPushButton::clicked,this,[this]{apply(false);});
        connect(save,&QPushButton::clicked,this,[this]{apply(true);});
        connect(draft,&QLineEdit::textChanged,applyInfo,&QLabel::clear);
        for(int i=0;i<groups->count();++i)
            connect(editor(i),&QPlainTextEdit::textChanged,applyInfo,&QLabel::clear);
        loadConfig();
    }

    void refresh(const View& v) {
        if(trial) trial->setEnabled(canSaveTrial(v));
        if(!isCurrent()) return;
        showPreview(*test,v,config,station);
        if(backgrounds) {
            backgrounds->update(v,host.applying);
        } else {
            constraint->setText(v.busy?"等待在途任务完成":v.paused?"已暂停，可应用新版本":"应用前请先暂停接件");
            roi->setEnabled(!host.applying&&!preparing&&v.cameraOk&&!v.busy&&!v.sampling);
            lighting->setVisible(captureOnly(config));
            lighting->setEnabled(!host.applying&&!preparing&&v.cameraOk&&!v.busy&&!v.sampling&&v.error.empty());
            library->setEnabled(!host.applying&&!preparing&&!v.sampling&&!v.busy&&(captureOnly(config)||v.paused));
            save->setEnabled(!host.applying&&!preparing&&v.paused&&!v.busy&&!v.sampling);
            validate->setEnabled(!host.applying&&!preparing);
        }
    }

private:
    void changeBackground(QString id,bool learn) {
        if(host.applying || !backgrounds) return;
        host.applying=true;
        host.pause->setEnabled(false);
        backgrounds->learning=learn;
        backgrounds->result({},false);
        backgrounds->update(station.view(),true);
        station.background(id.toStdString(),learn,queued([this,id,learn](Json,std::string failure) {
            host.applying=false;
            const auto action=learn?QString("已学习并启用"):QString("已切换到");
            const auto message=failure.empty()?action+backgroundTitle(id)+"。保持暂停，清台后可开始接件。":str(failure);
            backgrounds->result(message,!failure.empty());
            report(message);
        }));
    }

    QPlainTextEdit* editor(int index) const {return static_cast<QPlainTextEdit*>(groups->widget(index));}
    void loadConfig() {
        host.config=station.config();
        draft->setText(val(config,"version"));
        std::array<Json,5> sections;
        for(auto& section:sections) section=Json::object();
        for(auto& item:config.items()) {
            auto k=item.key();
            if(k=="version") continue;
            int section=k=="camera"?0:k=="roi_xywh"||k=="calibration_file"||k=="calibration_sha256"||k=="alignment"?1:
                k=="gate"?2:k=="io"||k=="light"||k=="tcp"||k=="storage"?4:3;
            sections[section][k]=item.value();
        }
        for(int i=0;i<5;++i) editor(i)->setPlainText(jsonText(sections[i]));
    }
    void applied(QString text,bool failed) {
        applyInfo->setText(text);
        applyInfo->setToolTip(text);
        tint(applyInfo,failed?red:mint);
        if(failed) report(text,true);
    }
    void bindCamera() {
        auto view=station.view();
        if(!view.cameraOk || !view.preview) {applied("相机尚未就绪",true);return;}
        try {
            auto section=Json::parse(editor(0)->toPlainText().toStdString());
            auto& camera=section.at("camera");
            auto& meta=view.preview->metadata;
            for(auto key:{"identity","device","width","height","format"}) camera[key]=meta.at(key);
            if(meta.contains("controls")) {
                camera["controls"]=meta.at("controls");
                auto& values=camera.at("controls");
                if(values.contains("exposure_auto")) values["exposure_auto"]=1;
                for(auto key:{"autogain","white_balance_auto","focus_auto"})
                    if(values.contains(key)) values[key]=0;
            }
            editor(0)->setPlainText(jsonText(section));
            groups->setCurrentIndex(0);
            applied("已将相机实测值写入草稿，并将支持的自动控制设为手动。请核对曝光、增益和焦距再应用。",false);
        } catch(const std::exception& e) {applied(str(e.what()),true);}
    }

    void pickRoi() {
        auto v=station.view();
        if(preparing || host.applying || !v.cameraOk || !v.preview) return;
        groups->setCurrentIndex(1);
        const auto source=editor(1)->toPlainText();
        const auto cameraDraft=editor(0)->toPlainText();
        preparing=true;
        roi->setEnabled(false);
        applied("已锁定一帧，正在准备检测区…",false);
        imaging.start(QRunnable::create([this,frame=v.preview,source,cameraDraft]{
            cv::Mat preview;
            std::string error;
            Json area;
            try {
                auto cam=Json::parse(cameraDraft.toStdString()).at("camera");
                if(cam.at("width")!=frame->bgr.cols || cam.at("height")!=frame->bgr.rows)
                    throw std::invalid_argument("请先让相机按草稿分辨率出图");
                area=Json::parse(source.toStdString());
                preview=correctedPreview(frame->bgr,area);
            } catch(const std::exception& e) {error=e.what();}
            QMetaObject::invokeMethod(this,[this,preview,area,source,cameraDraft,error]() mutable {
                preparing=false;
                if(!error.empty()) {applied(str(error),true);return;}
                if(!isCurrent() || host.applying || source!=editor(1)->toPlainText() ||
                   cameraDraft!=editor(0)->toPlainText()) {applied("草稿或页面已变更，请重新框选",true);return;}
                auto box=chooseRoi(&host,preview,area.value("roi_xywh",Json::array()),!area.at("calibration_file").is_null());
                if(!box) {applied("已取消框选，草稿未改动",false);return;}
                area["roi_xywh"]={box->x,box->y,box->width,box->height};
                editor(1)->setPlainText(jsonText(area));
                applied(area.at("calibration_file").is_null()?
                    "已按未标定原图回填草稿。完成标定后请重新框选。":
                    "已按校正图回填草稿。检测区变化后需重新生成门限和算法包。",false);
            },Qt::QueuedConnection);
        }));
    }
    void apply(bool write) {
        Json candidate={{"version",draft->text().trimmed().toStdString()}};
        for(int i=0;i<groups->count();++i) {
            try {
                Json partJson=Json::parse(editor(i)->toPlainText().toStdString());
                if(!partJson.is_object()) throw std::runtime_error("请填写 JSON 对象");
                for(auto& entry:partJson.items()) {
                    if(candidate.contains(entry.key())) throw std::runtime_error("字段重复 "+entry.key());
                    candidate[entry.key()]=entry.value();
                }
            } catch(const std::exception& e) {
                groups->setCurrentIndex(i);
                applied(groups->tabText(i)+"  "+e.what(),true);
                return;
            }
        }
        const bool reconnect=field(candidate,"profile")!=field(config,"profile") ||
            field(candidate,"io")!=field(config,"io") || field(candidate,"light")!=field(config,"light") ||
            field(candidate,"tcp")!=field(config,"tcp");
        if(write && reconnect && QMessageBox::question(&host,"切换通信参数",
            "请确认接线和目标设备。应用时将停止旧会话，工业模式会下发继电器清零指令并读取反馈。完成后保持暂停。",
            QMessageBox::Ok|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Ok) return;
        host.applying=true;
        groups->parentWidget()->setEnabled(false);
        save->setEnabled(false);
        validate->setEnabled(false);
        applied(write?(reconnect?"正在排空任务并重新连接设备…":"正在切换配方…"):"正在校验…",false);
        station.apply(std::move(candidate),write,queued([this,write,reconnect](Json,std::string failure){
            host.applying=false;
            groups->parentWidget()->setEnabled(true);
            if(write && reconnect) host.resetDeviceTrend();
            if(!failure.empty()) {applied(str(failure),true);return;}
            if(write) loadConfig();
            applied(write?"已应用，保持暂停。排除故障后开始接件并清台。":"配方静态校验通过，未切换设备",false);
        }));
    }
};

void Window::addConfigPage() {
    configPage=new ConfigPage(*this);
    pages->addWidget(configPage);
}

void Window::refreshConfig(const View& v) {configPage->refresh(v);}
}
