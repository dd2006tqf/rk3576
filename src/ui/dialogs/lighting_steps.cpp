#include "ui/dialogs/lighting_steps.hpp"
#include "camera/exposure/lighting.hpp"
#include "inspection/station.hpp"

#include <QtWidgets>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <future>
#include <thread>

namespace iv {
namespace {
class LightingSteps final : public QDialog {
    Station& station;
    std::shared_ptr<const Frame> reference;
    Json metadata,recipe;
    QSpinBox* levels=new QSpinBox;
    QLineEdit *saturation=new QLineEdit, *focus=new QLineEdit,
              *contrast=new QLineEdit, *margin=new QLineEdit;
    QTableWidget* table=new QTableWidget(0,7);
    QLabel *status=new QLabel, *pathLabel=new QLabel, *live=new QLabel;
    QProgressBar* progress=new QProgressBar;
    QPushButton *start=new QPushButton, *closeButton=new QPushButton("关闭");
    QWidget* inputs=new QWidget;
    std::atomic<bool> cancelled{false};
    std::atomic<int> elapsed{0};
    std::unique_ptr<LightingSweep> sweep;
    std::future<Json> job;

    void prompt() {
        int i=table->rowCount(),n=levels->value();
        start->setText(QString("记录%1第 %2 档").arg(i<n?"调亮":"调暗").arg(i<n?i+1:2*n-i));
    }
    Json limits() const {
        auto number=[](QLineEdit* field) {
            bool valid=false;
            double value=field->text().trimmed().toDouble(&valid);
            if(!valid || !std::isfinite(value)) throw std::invalid_argument("请填写全部四项标定值，使用十进制数。");
            return value;
        };
        double s=number(saturation),f=number(focus),c=number(contrast),m=number(margin);
        if(s<0 || s>=100 || f<=0 || c<=0 || m<=0)
            throw std::invalid_argument("过曝率上限须在 0% 至 100% 之间且小于 100%，其余三项须大于零。");
        return {{"levels",levels->value()},{"saturation_ratio_max",s/100},
                {"laplacian_variance_min",f},{"contrast_min",c},{"margin_lx",m}};
    }
    Json collect(const Json& criteria) {
        if(!sweep) sweep=std::make_unique<LightingSweep>(*reference,metadata,recipe,criteria);
        Json snapshot;
        try {
            sweep->begin();
            for(;;) {
                if(cancelled) throw std::runtime_error("操作员中止了复测");
                auto view=station.view();
                if(!view.cameraOk || !view.preview || view.busy || view.sampling || view.state==State::Fault)
                    throw std::runtime_error("采集状态已改变，请重新锁帧");
                snapshot=station.frameDevices(view.preview);
                elapsed=sweep->observe(*view.preview,snapshot,station.config());
                if(elapsed>=LightingSweep::durationMs && !cancelled) return sweep->finish();
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        } catch(const std::exception& e) {
            sweep->abort(e.what(),snapshot);
            throw;
        }
    }
    void record() {
        try {
            auto criteria=limits();
            elapsed=0;
            progress->reset();
            job=std::async(std::launch::async,[this,criteria]{return collect(criteria);});
            inputs->setEnabled(false);
            start->setEnabled(false);
            closeButton->setText("中止复测");
            status->setText("正在记录本档，请保持灯具、工件与相机不动。");
        } catch(const std::exception& e) {
            status->setText(QString::fromUtf8(e.what()));
        }
    }
    void display(const Json& result) {
        auto& row=result.at("row");
        int i=table->rowCount();
        table->insertRow(i);
        auto value=[&](const char* key,double scale=1.) {
            return QString::number(row.at(key).get<double>()*scale,'g',6);
        };
        QStringList text{
            (row.at("direction")=="up"?QString("调亮 "):QString("调暗 "))+value("level"),
            value("samples")+" / "+value("coverage_ms",.001)+" s",
            value("low_lx")+" – "+value("high_lx"),value("saturation_ratio_max",100)+"%",
            value("laplacian_variance_min"),value("contrast_min"),row.at("pass")==true?"合格":"不合格"};
        for(int j=0;j<text.size();++j) table->setItem(i,j,new QTableWidgetItem(text.at(j)));
        table->scrollToBottom();
        if(!result.contains("report")) {
            status->setText("本档已保存。请手动调整至下一档，读数稳定后再开始。转为调暗时先重复最高档。");
            start->setEnabled(true);
            prompt();
            return;
        }
        auto& report=result.at("report");
        if(report.at("candidate_lx").is_null()) {
            status->setText("无候选窗。"+QString::fromStdString(report.at("reason").get<std::string>()));
            return;
        }
        status->setText(QString("候选照度窗 %1 lx，取自档位 %2。仅供复测，未修改配方。")
            .arg(QString::fromStdString(report.at("candidate_lx").dump()))
            .arg(QString::fromStdString(report.at("levels").dump())));
    }
    void tick() {
        const auto& devices=station.view().devices;
        live->setText(devices.value("lux_fresh",false) && devices.contains("lux")?
            QString("实时 %1 lx").arg(QString::fromStdString(devices.at("lux").dump())):"照度无有效读数");
        if(!job.valid()) return;
        progress->setValue(std::min(elapsed.load(),LightingSweep::durationMs));
        if(job.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready) return;
        closeButton->setEnabled(true);
        closeButton->setText("关闭");
        try {
            display(job.get());
        } catch(const std::exception& e) {
            status->setText("复测终止，无候选窗。"+QString::fromUtf8(e.what()));
        }
        if(sweep) pathLabel->setText("记录目录    "+QString::fromStdString(sweep->path().string()));
    }
    void reject() override {
        if(!job.valid()) return QDialog::reject();
        cancelled=true;
        closeButton->setEnabled(false);
        status->setText("正在停止复测…");
    }
    void stop() {
        cancelled=true;
        if(job.valid()) job.wait();
    }
public:
    LightingSteps(Station& s,std::shared_ptr<const Frame> ref,Json m,Json cfg,QWidget* parent)
        :QDialog(parent),station(s),reference(std::move(ref)),metadata(std::move(m)),recipe(std::move(cfg)) {
        setWindowTitle("逐档照度复测  /  pilot");
        resize(QSize(1160,660).boundedTo(screen()->availableGeometry().size()*.93));
        auto layout=new QVBoxLayout(this);
        auto guide=new QLabel("预热后固定练习件、选区、灯位及相机参数。第 1 档最暗，手动逐档调亮，再按原档位调暗。"
                              "每档双向各记录至少 30 秒，新读数逐条配图。各档照度范围须严格递增且互不重叠。"
                              "仅取双向均合格的连续档，低档峰值和高档谷值各内收指定余量，显示最宽候选窗。");
        guide->setWordWrap(true);
        layout->addWidget(guide);
        if(metadata.at("target")=="simulated")
            layout->addWidget(new QLabel("模拟细线仅供成像参考，不能证明实物划痕可检。"));
        auto fields=new QGridLayout(inputs);
        fields->setContentsMargins(0,0,0,0);
        levels->setRange(2,99);
        levels->setValue(3);
        QStringList captions{"每方向档数","过曝上限 (%)","拉普拉斯方差下限","局部对比度下限","单侧余量 (lx)"};
        QWidget* controls[]={levels,saturation,focus,contrast,margin};
        for(int i=0;i<5;++i) {
            fields->addWidget(new QLabel(captions.at(i)),0,i);
            fields->addWidget(controls[i],1,i);
        }
        for(auto edit:{saturation,focus,contrast,margin}) edit->setPlaceholderText("实测标定值");
        layout->addWidget(inputs);
        table->setHorizontalHeaderLabels({"档位","样本 / 覆盖","照度 (lx)","最高过曝","最低方差","最低对比度","结果"});
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        table->verticalHeader()->hide();
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        layout->addWidget(table,1);
        progress->setRange(0,LightingSweep::durationMs);
        progress->setFormat("本档覆盖  %p%");
        layout->addWidget(progress);
        for(auto text:{status,pathLabel}) {
            text->setTextFormat(Qt::PlainText);
            text->setWordWrap(true);
            text->setTextInteractionFlags(Qt::TextSelectableByMouse);
            layout->addWidget(text);
        }
        status->setText("请填写已标定的质量门槛和波动余量，确认灯光稳定后开始。原图按档位保存，请预留空间。");
        auto buttons=new QHBoxLayout;
        buttons->addWidget(live,1);
        buttons->addWidget(closeButton);
        buttons->addWidget(start);
        start->setObjectName("primary");
        for(auto b:{start,closeButton}) b->setAutoDefault(false);
        layout->addLayout(buttons);
        connect(start,&QPushButton::clicked,this,[this]{record();});
        connect(closeButton,&QPushButton::clicked,this,[this]{reject();});
        connect(levels,qOverload<int>(&QSpinBox::valueChanged),this,[this]{prompt();});
        prompt();
        auto timer=new QTimer(this);
        connect(timer,&QTimer::timeout,this,[this]{tick();});
        // 主程序退出事件循环后先销毁 Station，再释放窗口。
        connect(qApp,&QCoreApplication::aboutToQuit,this,[this,timer]{
            timer->stop();
            stop();
        },Qt::DirectConnection);
        timer->start(150);
    }
    ~LightingSteps() override {stop();}
};
} // namespace

void openLightingSteps(Station& station,std::shared_ptr<const Frame> reference,
                       Json metadata,Json recipe,QWidget* parent) {
    auto dialog=new LightingSteps(station,std::move(reference),std::move(metadata),std::move(recipe),parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->open();
}
} // namespace iv
