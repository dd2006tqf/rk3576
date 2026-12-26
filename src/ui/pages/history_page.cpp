#include "ui/window_impl.hpp"
#include "ui/format.hpp"
#include "ui/history/evidence.hpp"
#include "ui/widgets/picture.hpp"
#include "ui/widgets/range.hpp"
#include "ui/widgets/theme.hpp"
#include "ui/widgets/widgets.hpp"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QFile>
#include <QHeaderView>
#include <QInputDialog>
#include <QRunnable>
#include <QSplitter>
#include <QStandardItemModel>
#include <QTableView>
#include <QThreadPool>

namespace iv {
class Window::HistoryPage final:public Page {
    Range historyTime;
    QComboBox *byResult=new QComboBox, *conclusion=new QComboBox;
    QLineEdit *byPart=edit("实物号"), *byId=edit("完整或部分检测编号"), *reviewer=edit("复核人"), *comment=edit("填写复核理由");
    QTableView* table=new QTableView;
    QStandardItemModel* records=new QStandardItemModel(this);
    QPushButton *previous=button("上一页"), *next=button("下一页"), *csv=button("导出 CSV"),
                *submit=button("提交复核","primary"), *copy=button("复制编号"), *video=button("关联录像");
    QLabel *counter=label(), *original=label(), *conditions=label({}, "sub"), *reviewStatus=label();
    QTabBar* detailTabs=tabs({"原图","叠图","对齐图","热图","判定依据","锁帧条件","事件","历次复核","差分图","定位图","规则热图"});
    Picture* archive=new Picture("请选择一条检测记录");
    QPlainTextEdit* info=viewer();
    Json record;
    QString draftId;
    Filter searched;
    int historySeq=0, detailSeq=0, imageSeq=0;
    bool reviewing=false;
    QThreadPool loader;

public:
    explicit HistoryPage(Window& window):Page(window) {
        loader.setMaxThreadCount(1);
        historyTime.addTo(col);
        auto filters=row(col);
        byResult->addItems({"全部原判","OK","NG","REVIEW","ERROR"});
        filters->addWidget(byResult);
        filters->addWidget(byPart);
        filters->addWidget(byId,1);
        auto find=button("查询","primary");
        filters->addWidget(find);
        filters->addWidget(csv);
        auto split=new QSplitter;
        col->addWidget(split,1);
        auto list=panel("检测记录");
        list->addWidget(table,1);
        table->setModel(records);
        records->setHorizontalHeaderLabels({"采集时间","编号","实物号","原判","复核","配方","原因"});
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->verticalHeader()->hide();
        table->verticalHeader()->setDefaultSectionSize(36);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        table->horizontalHeader()->setMaximumSectionSize(240);
        table->setShowGrid(false);
        table->setAlternatingRowColors(true);
        auto pagination=row(list);
        pagination->addWidget(counter,1);
        pagination->addWidget(previous);
        pagination->addWidget(next);
        split->addWidget(list->parentWidget());

        auto details=panel();
        auto heading=row(details);
        original->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        heading->addWidget(original,1);
        heading->addWidget(video);
        heading->addWidget(copy);
        connect(video,&QPushButton::clicked,this,[this]{
            const auto id=draftId;
            bool ok=false;
            auto ref=QInputDialog::getText(&host,"关联录像","记录外部录像编号或相对路径。只保存引用，不复制文件。",
                QLineEdit::Normal,val(field(record,"timing"),"video_ref",""),&ok).trimmed();
            if(!ok || ref.isEmpty()) return;
            video->setEnabled(false);
            station.linkVideo(id.toStdString(),ref.toStdString(),queued([this,id](Json,std::string failure){
                reviewControls();
                if(!failure.empty()) {report(str(failure),true);return;}
                report("已关联录像    …"+id.right(8));
                if(draftId==id && !record.empty()) detail(id);
            }));
        });
        details->addWidget(detailTabs);
        details->addWidget(archive,1);
        details->addWidget(info,1);
        info->hide();
        conditions->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        details->addWidget(conditions);
        auto form=row(details);
        conclusion->addItems({"选择结论","OK","NG","REVIEW"});
        form->addWidget(reviewer);
        form->addWidget(conclusion);
        form->addWidget(comment,2);
        form->addWidget(submit);
        reviewStatus->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        details->addWidget(reviewStatus);
        split->addWidget(details->parentWidget());
        split->setSizes({450,730});
        connect(find,&QPushButton::clicked,this,[this]{search(0);});
        connect(byId,&QLineEdit::returnPressed,find,&QPushButton::click);
        connect(previous,&QPushButton::clicked,this,[this]{search(searched.page-1);});
        connect(next,&QPushButton::clicked,this,[this]{search(searched.page+1);});
        auto clear=[this]{++historySeq;clearHistory();};
        for(auto e:{byId,byPart,historyTime.version}) connect(e,&QLineEdit::textChanged,this,clear);
        connect(byResult,&QComboBox::currentTextChanged,this,clear);
        for(auto d:{historyTime.begin,historyTime.end}) connect(d,&QDateTimeEdit::dateTimeChanged,this,clear);
        connect(table->selectionModel(),&QItemSelectionModel::currentRowChanged,this,[this](QModelIndex index){
            if(index.isValid()) detail(index.sibling(index.row(),1).data(Qt::UserRole).toString());
        });
        connect(copy,&QPushButton::clicked,this,[this]{
            QApplication::clipboard()->setText(val(record,"inspection_id"));
            report("已复制完整检测编号");
        });
        connect(detailTabs,&QTabBar::currentChanged,this,[this]{renderDetail();});
        for(auto e:{reviewer,comment}) connect(e,&QLineEdit::textChanged,this,[this]{reviewControls();});
        connect(conclusion,&QComboBox::currentTextChanged,this,[this]{reviewControls();});
        connect(submit,&QPushButton::clicked,this,[this]{review();});
        bindReport(csv,Report::Inspections,"inspections.csv",[this]{return historyFilter();});
    }

    void setFilters(QDateTime begin,QDateTime end,QString version,int result,QString id) {
        historyTime.setTimes(begin,end);
        historyTime.version->setText(version);
        byId->setText(id);
        byPart->clear();
        byResult->setCurrentIndex(result);
    }

    void search(int index) {
        int seq=++historySeq;
        clearHistory();
        searched=historyFilter();
        if(searched.begin>=searched.end) {report("截止时间应晚于起始时间",true);return;}
        searched.page=index;
        counter->setText("正在查询…");
        station.history(searched,queued([this,seq](Json rows,std::string e){
            if(seq!=historySeq) return;
            if(!e.empty()) {counter->setText("查询失败");report(str(e),true);return;}
            for(auto& item:rows) {
                auto id=val(item,"inspection_id");
                auto why=specReason(val(item,"reason"));
                QList<QStandardItem*> cells;
                for(auto s:{stamp(item,"captured_ms").left(14),"…"+id.right(8),val(item,"part_id"),
                       val(item,"result"),val(item,"review_decision"),val(item,"recipe_version"),why.isEmpty()?val(item,"reason"):why})
                    cells.append(new QStandardItem(s));
                cells[1]->setData(id,Qt::UserRole);
                cells[1]->setToolTip(id);
                auto d=cells[3]->text();
                cells[3]->setForeground(QBrush(QColor(d=="OK"?mint:d=="REVIEW"?amber:red)));
                records->appendRow(cells);
            }
            counter->setText(QString("第 %1 页   ·   %2 件").arg(searched.page+1).arg(records->rowCount()));
            previous->setEnabled(searched.page>0);
            next->setEnabled(rows.size()==30);
            if(!rows.empty()) table->setCurrentIndex(records->index(0,0));
        }));
    }

private:
    Filter historyFilter() const {
        auto f=historyTime.filter();
        if(byResult->currentIndex()>0) f.result=byResult->currentText().toStdString();
        f.part=byPart->text().trimmed().toStdString();
        f.id=byId->text().trimmed().toStdString();
        return f;
    }
    void clearHistory() {
        records->removeRows(0,records->rowCount());
        counter->setText("请选择条件并查询");
        previous->setEnabled(false);
        next->setEnabled(false);
        detail({});
    }
    void detail(QString id) {
        int seq=++detailSeq;
        record=Json::object();
        original->setText(id.isEmpty()?"请选择记录":"正在加载   …"+id.right(8));
        conditions->clear();
        reviewStatus->clear();
        reviewControls();
        renderDetail();
        if(id.isEmpty()) return;
        station.detail(id.toStdString(),queued([this,id,seq](Json data,std::string failure){
            if(seq!=detailSeq) return;
            if(!failure.empty()) {original->setText("记录读取失败"); report(str(failure),true);return;}
            record=std::move(data);
            if(draftId!=id) {
                if(!reviewing && (!comment->text().isEmpty() || conclusion->currentIndex()>0)) station.discardReviewDraft();
                draftId=id;
                comment->clear();
                conclusion->setCurrentIndex(0);
            }
            auto& d=field(record,"device");
            auto why=specReason(val(record,"reason"));
            if(why.isEmpty()) why=val(record,"reason");
            original->setText("原判  "+val(record,"result")+"   ·   …"+id.right(8)+"    "+why);
            original->setToolTip(id+"\n"+why);
            copy->setToolTip(id);
            conditions->setText(d.empty()?"锁帧条件未采集":QString("照度 %1 lx   ·   年龄 %2 ms   ·   DI %3   ·   %4   ·   图片 %5")
                .arg(val(d,"lux"),val(d,"lux_age_ms"),hexMask(d,"di_mask"),val(d,"trigger_kind"),val(record,"image_state")));
            auto& reviews=field(record,"reviews");
            reviewStatus->setText(reviews.empty()?"暂无复核":QString("共 %1 次复核   ·   最近 %2    %3    %4")
                .arg(int(reviews.size())).arg(val(reviews.front(),"reviewer"),val(reviews.front(),"decision"),val(reviews.front(),"reason")));
            reviewControls();
            renderDetail();
        }));
    }
    void renderDetail() {
        int seq=++imageSeq;
        loader.clear();
        bool fusion=field(record,"algorithm")=="fusion";
        detailTabs->setTabText(3,fusion?"模型热图":"热图");
        detailTabs->setTabVisible(10,fusion);
        int tab=detailTabs->currentIndex();
        const bool textView=tab>=4 && tab<=7;
        archive->setVisible(!textView);
        info->setVisible(textView);
        info->clear();
        archive->display(QImage(),record.empty()?"请选择记录":"读取图像…");
        if(record.empty()) return;
        auto value=[this](const char* key) {
            auto j=Json::parse(val(record,key).toStdString(),nullptr,false);
            return j.is_discarded()?Json(val(record,key).toStdString()):j;
        };
        if(textView) {
            if(tab==4) {
                auto evidence=value("evidence_json");
                info->setPlainText(decisionText(evidence)+"\n\n检测明细\n"+jsonText(evidence)+"\n原始配方\n"+jsonText(value("recipe_json")));
            }
            if(tab==5) info->setPlainText(field(record,"device").empty()?"未采集":jsonText(field(record,"device")));
            if(tab==6) info->setPlainText(cycleText(field(record,"timing"))+"\n\n事件记录\n"+jsonText(field(record,"events")));
            if(tab==7) {
                for(auto& r:field(record,"reviews"))
                    info->appendPlainText(stamp(r,"reviewed_ms")+"    "+val(r,"reviewer")+"    "+val(r,"decision")+"\n"+val(r,"reason")+"\n");
                if(info->toPlainText().isEmpty()) info->setPlainText("暂无复核记录");
            }
            return;
        }
        if(field(record,"image_state")=="PURGED") {archive->display(QImage(),"图片已按留存策略清理");return;}
        archive->setViewKey(val(record,"inspection_id")+(tab==2||tab==3||tab==8||tab==10?"/aligned":"/raw"));
        auto path=val(record,"image_dir")+"/";
        Json shape=field(value("evidence_json"),"map_shape");
        loader.start(QRunnable::create([this,seq,path,shape,tab]{
            QImage image;
            if(tab==8) image.load(path+"difference.png");
            else if(tab==9) image.load(path+"pose.png");
            else if(tab<3) {
                const char* files[]={"raw.png","overlay.png","aligned.png"};
                image.load(path+files[tab]);
            } else if(shape.is_array()&&shape.size()==2&&shape[0].is_number_integer()&&shape[1].is_number_integer()) {
                int h=shape[0],w=shape[1];
                QFile file(path+(tab==10?"rules_map.f32":"map.f32"));
                if(h>0&&h<=8192&&w>0&&w<=8192&&file.open(QIODevice::ReadOnly)&&file.size()==h*w*4) {
                    cv::Mat values(h,w,CV_32FC1);
                    if(file.read(reinterpret_cast<char*>(values.data),h*w*4)==h*w*4) image=heat(values);
                }
            }
            QMetaObject::invokeMethod(this,[this,seq,image]{
                if(seq==imageSeq) archive->display(image,"此图未保存或无法读取");
            },Qt::QueuedConnection);
        }));
    }
    void reviewControls() {
        bool enabled=!reviewing&&!record.empty()&&field(record,"result")!="PENDING";
        table->setEnabled(!reviewing);
        comment->setEnabled(enabled);
        conclusion->setEnabled(enabled);
        reviewer->setEnabled(enabled);
        copy->setEnabled(!record.empty());
        video->setEnabled(enabled&&!field(record,"timing").empty());
        submit->setEnabled(enabled&&!reviewer->text().trimmed().isEmpty()&&conclusion->currentIndex()>0&&!comment->text().trimmed().isEmpty());
    }
    void review() {
        reviewing=true;
        reviewControls();
        auto id=draftId;
        auto decision=conclusion->currentText();
        int seq=detailSeq;
        station.review(id.toStdString(),record.at("last_review_id").get<int64_t>(),reviewer->text().trimmed().toStdString(),
            decision.toStdString(),comment->text().trimmed().toStdString(),queued([this,seq,id,decision](Json,std::string e){
                reviewing=false;
                reviewControls();
                if(!e.empty()) {report("复核未确认，请重查   …"+id.right(8)+"   "+str(e),true);return;}
                report("复核已追加   …"+id.right(8));
                if(seq==detailSeq) {
                    records->setData(records->index(table->currentIndex().row(),4),decision);
                    comment->clear();
                    conclusion->setCurrentIndex(0);
                    detail(id);
                }
                host.statistics();
            }));
    }
};

void Window::addHistoryPage() {
    historyPage=new HistoryPage(*this);
    pages->addWidget(historyPage);
}

void Window::openHistory(QDateTime begin,QDateTime end,QString version,int result,QString id) {
    historyPage->setFilters(begin,end,version,result,id);
    navigate(History);
}

void Window::searchHistory() {historyPage->search(0);}
}
