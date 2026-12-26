#include "common/files.hpp"
#include "ui/export_path.hpp"
#include "ui/dialogs/sample_library.hpp"
#include "camera/samples/samples.hpp"
#include <QtWidgets>

namespace iv {
namespace {
class Library final : public QDialog {
    const Json cfg;
    QTableWidget* table=new QTableWidget(3,7);
    QLabel *status=new QLabel, *digest=new QLabel;
    QPushButton *refresh=new QPushButton("刷新"), *save=new QPushButton("导出开发样本…");
    bool busy=false;
    QThreadPool worker;

    void showCounts(const Json& data) {
        const auto& groups=data.at("groups");
        int row=0,total=0;
        for(auto group:{"pilot","fit","val"}) {
            const auto& info=groups.at(group);
            int column=0;
            table->setItem(row,column++,new QTableWidgetItem(group));
            for(auto key:{"parts","images","primary","masks","ng_parts","incomplete"}) {
                int value=info.at(key).get<int>();
                auto item=new QTableWidgetItem(QString::number(value));
                item->setTextAlignment(Qt::AlignCenter);
                if(value && std::string(key)=="incomplete") item->setForeground(QColor("#ffbe69"));
                table->setItem(row,column++,item);
            }
            total+=info.at("images").get<int>();
            ++row;
        }
        auto hash=QString::fromStdString(data.at("manifest_sha256").get<std::string>());
        digest->setText(hash.isEmpty()?"暂无清单":"清单 SHA-256   "+hash);
        save->setEnabled(total>0);
        if(data.contains("path"))
            status->setText("已导出到 "+QString::fromStdString(data.at("path").get<std::string>()));
        else status->setText(total?QString("已收录 %1 张原图").arg(total):"请在实时页选择「实物采样与标注」录入首件。");
    }
    void request(fs::path dest={}) {
        if(busy) return;
        busy=true;
        refresh->setEnabled(false);
        save->setEnabled(false);
        status->setText(dest.empty()?"读取样本清单…":"正在复制原图、标注和采集记录，请保持存储设备连接。");
        worker.start(QRunnable::create([this,dest]{
            Json data;
            std::string error;
            try {data=dest.empty()?sampleSummary(cfg):exportSamples(cfg,dest);}
            catch(const std::exception& e) {error=e.what();}
            QMetaObject::invokeMethod(this,[this,data=std::move(data),error]{
                busy=false;
                refresh->setEnabled(true);
                if(error.empty()) showCounts(data);
                else status->setText(QString::fromStdString(error));
            },Qt::QueuedConnection);
        }));
    }
    void reject() override {if(!busy) QDialog::reject();}
    void closeEvent(QCloseEvent* e) override {
        if(busy) e->ignore();
        else QDialog::closeEvent(e);
    }
public:
    Library(const Json& config,QWidget* parent):QDialog(parent),cfg(config) {
        setWindowTitle("开发样本清单");
        resize(830,430);
        auto box=new QVBoxLayout(this);
        box->addWidget(new QLabel("采集进度    /    "+QString::fromStdString(cfg.at("recipe_id").get<std::string>())));
        table->setHorizontalHeaderLabels({"分组","实物","原图","主图","掩膜","缺陷件","待复拍"});
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        table->verticalHeader()->hide();
        table->verticalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSelectionMode(QAbstractItemView::NoSelection);
        box->addWidget(table,1);
        auto note=new QLabel("待复拍表示该实物尚未拍满一张主图和两张复拍图。导出包含当前开发清单的全部图像及标注。"
                             "在电脑上可用 data/station/manifest.csv 建库。有练习件时，pilot-input.json 仅列出练习件主图，供离线推理使用。");
        note->setWordWrap(true);
        box->addWidget(note);
        for(auto text:{digest,status}) {
            text->setTextFormat(Qt::PlainText);
            text->setTextInteractionFlags(Qt::TextSelectableByMouse);
            text->setWordWrap(true);
            box->addWidget(text);
        }
        auto row=new QHBoxLayout;
        row->addStretch();
        row->addWidget(refresh);
        row->addWidget(save);
        box->addLayout(row);
        connect(refresh,&QPushButton::clicked,this,[this]{request();});
        connect(save,&QPushButton::clicked,this,[this]{
            auto folder=QFileDialog::getExistingDirectory(this,"选择样本包的存放位置",exportPath());
            if(canExport(this,folder,true)) request(fs::path(folder.toStdString())/("samples-"+uid()));
        });
        request();
    }
};
}
void openSampleLibrary(const Json& config,QWidget* parent) {
    Library dialog(config,parent);
    dialog.exec();
}
}
