#include "ui/history/release_history.hpp"
#include "ui/export_path.hpp"
#include "ui/widgets/theme.hpp"
#include "ui/widgets/widgets.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateEdit>
#include <QDialog>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QPointer>
#include <QRunnable>
#include <QScreen>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableWidget>
#include <QThreadPool>
#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>
#include <vector>

namespace iv {
namespace {
constexpr int pageSize=40, maxRows=4096, maxFile=512*1024, maxBytes=24*1024*1024;

QString historyPath() {
    // current 可以是符号链接，先还原到实际的 releases/<版本>。
    auto binary=QFileInfo(QCoreApplication::applicationFilePath()).absoluteDir();
    if(binary.dirName()=="bin") binary.cdUp();
    for(auto path:{QDir::current().canonicalPath(),binary.canonicalPath()}) {
        QFileInfo version(path);
        auto releases=version.absoluteDir();
        if(releases.dirName()=="releases"&&QFileInfo(QDir(path).filePath("package.json")).isFile())
            return QDir::cleanPath(releases.filePath("../history"));
    }
    return QDir::home().filePath("IndustrialVision/history");
}

QString timeText(qint64 ms) {
    return ms>0?QDateTime::fromMSecsSinceEpoch(ms).toString("yyyy-MM-dd HH:mm:ss"):"—";
}
QString fieldText(const QJsonObject& obj,const char* key) {
    auto text=obj.value(key).toString();
    return text.isEmpty()?QString("—"):text;
}
struct FilterSettings {
    QString action,state,keyword;
    QDate begin,end;
    bool match(const QJsonObject& o,qint64 timestamp) const {
        if(!action.isEmpty()&&o.value("action").toString()!=action) return false;
        if(!state.isEmpty()&&o.value("state").toString()!=state) return false;
        if(begin.isValid()) {
            auto date=QDateTime::fromMSecsSinceEpoch(timestamp).date();
            if(date<begin||date>end) return false;
        }
        if(keyword.isEmpty()) return true;
        for(auto key:{"id","from","to","operator","reason","error","backup","manifest_sha256"})
            if(o.value(key).toString().contains(keyword,Qt::CaseInsensitive)) return true;
        return false;
    }
};
struct Event {
    qint64 time;
    QString path,action,state,versions,user;
    QByteArray json;
    QJsonObject object() const { return QJsonDocument::fromJson(json).object(); }
};
struct Records {
    QString path,warning;
    int failed=0,omitted=0;
    std::vector<Event> rows;
    void skip(const QString& file,const QString& reason) {
        if(!failed) warning=file+"    "+reason;
        ++failed;
    }
    void read(const FilterSettings& filter,const std::atomic_bool& cancelled) {
        path=historyPath();
        QFileInfo directory(path);
        if(!directory.isDir()||!directory.isReadable()) {
            warning="历史目录不存在或无法读取   "+path;
            return;
        }
        auto newer=[](const Event& a,const Event& b){
            return a.time!=b.time?a.time>b.time:a.path>b.path;
        };
        qint64 used=0;
        QDirIterator files(path,{"*.json"},QDir::Files|QDir::NoSymLinks);
        while(!cancelled&&files.hasNext()) {
            auto name=files.next();
            QFile f(name);
            if(!f.open(QIODevice::ReadOnly)) {skip(name,f.errorString());continue;}
            QByteArray bytes=f.read(maxFile+1);
            if(f.error()!=QFile::NoError) {skip(name,f.errorString());continue;}
            if(bytes.size()>maxFile) {skip(name,"单条记录超过 512 KiB");continue;}
            if(bytes.startsWith("\xef\xbb\xbf")) bytes.remove(0,3);
            QJsonParseError error;
            auto doc=QJsonDocument::fromJson(bytes,&error);
            if(!doc.isObject()) {
                skip(name,error.error==QJsonParseError::NoError?"记录应为 JSON 对象":error.errorString());
                continue;
            }
            auto obj=doc.object();
            qint64 time=obj.value("started_ms").toVariant().toLongLong();
            if(time<=0) time=obj.value("finished_ms").toVariant().toLongLong();
            if(time<=0) time=files.fileInfo().lastModified().toMSecsSinceEpoch();
            if(!filter.match(obj,time)) continue;
            // 目录遍历顺序不固定。每次超限都移除最早的匹配记录。
            bytes.squeeze();
            used+=bytes.size();
            auto brief=[&](const char* key){return fieldText(obj,key).left(120);};
            rows.push_back({time,name,brief("action"),brief("state"),brief("from")+"  →  "+brief("to"),
                            brief("operator"),std::move(bytes)});
            std::push_heap(rows.begin(),rows.end(),newer);
            while(rows.size()>maxRows||used>maxBytes) {
                std::pop_heap(rows.begin(),rows.end(),newer);
                used-=rows.back().json.size();
                rows.pop_back();
                ++omitted;
            }
        }
        std::sort_heap(rows.begin(),rows.end(),newer);
    }

    QString write(const QString& target) const {
        auto parent=QFileInfo(target).absoluteDir().canonicalPath();
        auto source=QDir(path).canonicalPath();
        if(!source.isEmpty()&&(parent==source||parent.startsWith(source+"/")))
            return "历史目录只读，请另选导出位置。";
        QFile out(target);
        if(!out.open(QIODevice::WriteOnly|QIODevice::NewOnly))
            return "请使用可写目录下的新文件名。"+out.errorString();
        bool ok=out.write("[\n",2)==2;
        for(size_t i=0;ok&&i<rows.size();++i) {
            const auto& bytes=rows[i].json;
            ok=(!i||out.write(",\n",2)==2)&&out.write(bytes)==bytes.size();
        }
        if(!ok||out.write("\n]\n",3)!=3||!out.flush()) {
            auto error=out.errorString();
            out.remove();
            return "导出失败   "+error;
        }
        return {};
    }
};

class ReleaseHistory final : public QDialog {
    QComboBox *kind=new QComboBox, *state=new QComboBox;
    QLineEdit* keyword=edit("版本、操作人、事件号、原因或摘要");
    QCheckBox* limited=new QCheckBox("按日期");
    QDateEdit *begin=new QDateEdit(QDate::currentDate().addDays(-6)), *end=new QDateEdit(QDate::currentDate());
    QPushButton *search=button("查询 / 刷新","primary"), *reset=button("重置"), *save=button("导出筛选结果"),
                *prev=button("上一页"), *next=button("下一页"), *copy=button("复制记录路径");
    QLabel *folder=label({},"sub"), *count=label(), *status=label(), *file=label({},"sub");
    QTableWidget* table=new QTableWidget(0,5);
    QTabBar* tabsBar=tabs({"事件详情","预检信息","原始记录"});
    QPlainTextEdit* details=viewer();
    QWidget* filters=nullptr;
    std::shared_ptr<const Records> records;
    std::shared_ptr<std::atomic_bool> cancelled=std::make_shared<std::atomic_bool>(false);
    int page=0;

    void say(QString message,bool warning=false) {
        status->setText(message);
        status->setToolTip(message);
        tint(status,warning?amber:dim);
    }
    QString displayName(QComboBox* list,const QString& code) const {
        int index=list->findData(code);
        return index>0?list->itemText(index):code;
    }
    void showDetail() {
        int selected=table->currentRow();
        copy->setEnabled(selected>=0);
        if(selected<0) {
            file->clear();
            details->clear();
            return;
        }
        const auto& event=records->rows.at(page*pageSize+selected);
        file->setText(event.path);
        file->setToolTip(event.path);
        auto o=event.object();
        QString text;
        if(tabsBar->currentIndex()==2) text=QString::fromUtf8(event.json);
        else if(tabsBar->currentIndex()==1) {
            auto p=o.value("preflight");
            auto format=event.json.size()>8192?QJsonDocument::Compact:QJsonDocument::Indented;
            text=p.isObject()?QString::fromUtf8(QJsonDocument(p.toObject()).toJson(format)):"未记录预检信息";
        } else {
            QStringList lines;
            auto value=[&](const char* k){return fieldText(o,k);};
            auto time=[&](const char* k){return timeText(o.value(k).toVariant().toLongLong());};
            lines<<displayName(kind,value("action"))+"    /    "+displayName(state,value("state"))
                 <<""<<"原版本    "+value("from")<<"目标版本  "+value("to")<<"操作人    "+value("operator")
                 <<"开始时间  "+time("started_ms")<<"结束时间  "+time("finished_ms")
                 <<""<<"操作原因" <<value("reason")<<""<<"异常信息"<<value("error")
                 <<""<<"备份位置"<<value("backup")<<""<<"清单 SHA-256"<<value("manifest_sha256")
                 <<""<<"事件编号"<<value("id");
            text=lines.join("\n");
        }
        details->setLineWrapMode(tabsBar->currentIndex()==0&&text.size()<8192?QPlainTextEdit::WidgetWidth:QPlainTextEdit::NoWrap);
        details->setPlainText(text);
    }
    void showPage(int index) {
        int size=records?int(records->rows.size()):0;
        int pages=(size+pageSize-1)/pageSize;
        page=index;
        prev->setEnabled(page>0);
        next->setEnabled(page+1<pages);
        save->setEnabled(size>0);
        count->setText(size?QString("%1 条   ·   第 %2 / %3 页").arg(size).arg(index+1).arg(pages):"暂无记录");
        {
            QSignalBlocker block(table);
            table->setCurrentCell(-1,-1);
            table->setRowCount(std::min(pageSize,size-page*pageSize));
            for(int row=0;row<table->rowCount();++row) {
                const auto& event=records->rows[page*pageSize+row];
                const auto& code=event.state;
                QStringList values={timeText(event.time),displayName(kind,event.action),
                    displayName(state,code),event.versions,event.user};
                for(int col=0;col<values.size();++col) {
                    auto item=new QTableWidgetItem(values[col].left(150));
                    item->setToolTip(values[col].left(512));
                    if(col==2) item->setForeground(QColor(code=="failed"?red:code=="success"?mint:code=="pending"?amber:dim));
                    table->setItem(row,col,item);
                }
            }
            if(size) table->setCurrentCell(0,0);
        }
        table->scrollToTop();
        showDetail();
    }

    void clear() {
        records.reset();
        showPage(0);
        say("筛选条件已更改，请重新查询。");
    }
    void query() {
        FilterSettings filter{kind->currentData().toString(),state->currentData().toString(),keyword->text().trimmed(),{},{}};
        if(limited->isChecked()) {
            filter.begin=begin->date();
            filter.end=end->date();
            if(filter.begin>filter.end) {say("起始日期应早于或等于截止日期。",true);return;}
        }
        clear();
        filters->setEnabled(false);
        say("正在读取发布记录…");
        QThreadPool::globalInstance()->start(QRunnable::create([guard=QPointer<ReleaseHistory>(this),token=cancelled,filter]{
            auto data=std::make_shared<Records>();
            data->read(filter,*token);
            if(*token) return;
            QMetaObject::invokeMethod(qApp,[guard,data]{
                if(!guard) return;
                guard->records=data;
                guard->folder->setText(data->path);
                guard->folder->setToolTip(data->path);
                guard->filters->setEnabled(true);
                guard->showPage(0);
                QStringList warnings;
                if(data->omitted) warnings<<QString("已达 4096 条或 24 MiB 上限，未载入较早的 %1 条。请缩小日期范围。").arg(data->omitted);
                if(data->failed) warnings<<QString("跳过 %1 个文件，首个为").arg(data->failed);
                if(!data->warning.isEmpty()) warnings<<data->warning;
                guard->say(warnings.isEmpty()?"按开始时间倒序，缺失时使用结束时间或文件修改时间。":warnings.join("   "),!warnings.isEmpty());
            },Qt::QueuedConnection);
        }));
    }
    void exportJson() {
        if(records->omitted&&QMessageBox::question(this,"部分导出",
            QString("已达读取上限，当前仅载入 %1 条。只导出已载入的记录？").arg(int(records->rows.size())),
            QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        auto suggested=exportPath("release-history-"+QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss")+".json");
        auto path=QFileDialog::getSaveFileName(this,"导出到新文件",suggested,"JSON (*.json)",nullptr,QFileDialog::DontConfirmOverwrite);
        if(!canExport(this,path)) return;
        filters->setEnabled(false);
        save->setEnabled(false);
        prev->setEnabled(false);
        next->setEnabled(false);
        say("正在导出全部已载入的筛选记录…");
        QThreadPool::globalInstance()->start(QRunnable::create([guard=QPointer<ReleaseHistory>(this),data=records,path]{
            QString error=data->write(path);
            QMetaObject::invokeMethod(qApp,[guard,path,error]{
                if(!guard) return;
                guard->filters->setEnabled(true);
                guard->save->setEnabled(true);
                guard->prev->setEnabled(guard->page>0);
                guard->next->setEnabled((guard->page+1)*pageSize<int(guard->records->rows.size()));
                guard->say(error.isEmpty()?"已导出到   "+path:error,!error.isEmpty());
            },Qt::QueuedConnection);
        }));
    }

public:
    explicit ReleaseHistory(QWidget* parent):QDialog(parent) {
        setWindowTitle("发布与恢复记录");
        resize(QSize(1290,755).boundedTo(screen()->availableGeometry().size()*.93));
        auto layout=new QVBoxLayout(this);
        layout->setContentsMargins(14,14,14,14);
        layout->setSpacing(10);
        auto heading=row(layout);
        auto icon=label();
        icon->setPixmap(symbol(2,mint).pixmap(24,24));
        heading->addWidget(icon);
        heading->addWidget(label("发布与恢复记录   /   只读","title"));
        folder->setTextInteractionFlags(Qt::TextSelectableByMouse);
        folder->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        heading->addWidget(folder,1);
        heading->addWidget(save);

        auto filterBox=panel();
        filters=filterBox->parentWidget();
        layout->addWidget(filters);
        kind->addItem("全部操作");
        kind->addItem("预置版本","stage");
        kind->addItem("切换版本","activate");
        kind->addItem("版本回滚","rollback");
        kind->addItem("启动","start");
        kind->addItem("停止","stop");
        kind->addItem("恢复备份","restore");
        state->addItem("全部状态");
        state->addItem("待完成","pending");
        state->addItem("成功","success");
        state->addItem("失败","failed");
        auto top=row(filterBox);
        top->addWidget(kind);
        top->addWidget(state);
        top->addWidget(keyword,1);
        auto dates=row(filterBox);
        dates->addWidget(limited);
        for(auto d:{begin,end}) {
            d->setCalendarPopup(true);
            d->setDisplayFormat("yyyy-MM-dd");
            d->setEnabled(false);
            if(d==end) dates->addWidget(label("至","sub"));
            dates->addWidget(d);
            connect(limited,&QCheckBox::toggled,d,&QDateEdit::setEnabled);
            connect(d,&QDateEdit::dateChanged,this,[this]{clear();});
        }
        dates->addStretch();
        dates->addWidget(reset);
        dates->addWidget(search);

        auto body=new QSplitter;
        body->setChildrenCollapsible(false);
        layout->addWidget(body,1);
        auto list=panel();
        table->setHorizontalHeaderLabels({"时间","操作","状态","版本变化","操作人"});
        table->setShowGrid(false);
        table->verticalHeader()->hide();
        table->verticalHeader()->setDefaultSectionSize(36);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        table->horizontalHeader()->setSectionResizeMode(3,QHeaderView::Stretch);
        table->horizontalHeader()->setMaximumSectionSize(230);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setAlternatingRowColors(true);
        list->addWidget(table,1);
        auto paging=row(list);
        paging->addWidget(count,1);
        paging->addWidget(prev);
        paging->addWidget(next);
        body->addWidget(list->parentWidget());
        auto info=panel();
        info->addWidget(tabsBar);
        info->addWidget(details,1);
        auto path=row(info);
        file->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        path->addWidget(file,1);
        path->addWidget(copy);
        body->addWidget(info->parentWidget());
        body->setSizes({735,500});

        auto footer=row(layout);
        status->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        status->setTextInteractionFlags(Qt::TextSelectableByMouse);
        footer->addWidget(status,1);
        auto close=button("关闭");
        footer->addWidget(close);
        for(auto b:{search,reset,copy,prev,next,save,close}) b->setAutoDefault(false);
        connect(close,&QPushButton::clicked,this,&QDialog::reject);
        connect(prev,&QPushButton::clicked,this,[this]{showPage(page-1);});
        connect(next,&QPushButton::clicked,this,[this]{showPage(page+1);});
        connect(copy,&QPushButton::clicked,this,[this]{
            QApplication::clipboard()->setText(file->text());
            say("已复制记录路径   "+file->text());
        });
        connect(table,&QTableWidget::currentCellChanged,this,[this]{showDetail();});
        connect(tabsBar,&QTabBar::currentChanged,this,[this]{showDetail();});
        for(auto c:{kind,state}) connect(c,&QComboBox::currentTextChanged,this,[this]{clear();});
        connect(keyword,&QLineEdit::textChanged,this,[this]{clear();});
        connect(limited,&QCheckBox::toggled,this,[this]{clear();});
        connect(reset,&QPushButton::clicked,this,[this]{
            kind->setCurrentIndex(0);
            state->setCurrentIndex(0);
            limited->setChecked(false);
            keyword->clear();
            query();
        });
        connect(keyword,&QLineEdit::returnPressed,search,&QPushButton::click);
        connect(search,&QPushButton::clicked,this,[this]{query();});
        connect(save,&QPushButton::clicked,this,[this]{exportJson();});
        query();
    }
    ~ReleaseHistory() override { *cancelled=true; }
};
}

void openReleaseHistory(QWidget* parent) {
    auto dialog=new ReleaseHistory(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->open();
}
}
