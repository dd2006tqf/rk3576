#include "ui/widgets/runtime_charts.hpp"
#include "ui/format.hpp"
#include "ui/widgets/plot.hpp"
#include "ui/widgets/widgets.hpp"
#include <QComboBox>
#include <QHeaderView>
#include <QSignalBlocker>
#include <QTableWidget>
#include <utility>

namespace iv {
ResourceTrends::ResourceTrends():metric(new QComboBox),plot(new Plot("KiB")),summary(label()) {
    auto col=new QVBoxLayout(this);
    metric->addItem("常驻内存 (KiB)","rss_kib");
    metric->addItem("峰值常驻内存 (KiB)","peak_rss_kib");
    metric->addItem("进程 CPU (%)","cpu_percent");
    metric->addItem("文件描述符","fd_count");
    metric->addItem("线程数","threads");
    metric->addItem("已提交件数","committed");
    metric->addItem("写队列峰值","writer");
    metric->addItem("读队列峰值","reader");
    metric->addItem("推理队列峰值","inference");
    col->addWidget(metric);
    col->addWidget(plot,1);
    col->addWidget(summary);
    auto note=label("每分钟采样，显示本次运行最近 1440 条。CPU 按单核 100% 计算，第一条无区间用量。曲线横轴为采样时间。","sub");
    note->setWordWrap(true);
    col->addWidget(note);
    connect(metric,qOverload<int>(&QComboBox::currentIndexChanged),this,[this]{redraw();});
}

void ResourceTrends::load(const Json& timeline) {
    rows=field(timeline,"samples");
    auto& w=field(timeline,"rss_windows");
    summary->setText(QString("已采样 %1 条    ").arg(int(rows.size()))+(w.is_object()?
        QString("首尾各 30 分钟 RSS 中位数    %1 KiB (%2 条)    →    %3 KiB (%4 条)")
        .arg(val(w,"first_kib"),val(w,"first_n"),val(w,"last_kib"),val(w,"last_n")):
        QString("采样跨度达到一小时后显示首尾内存对比")));
    redraw();
}

void ResourceTrends::redraw() {
    const auto key=metric->currentData().toString().toStdString();
    plot->unit=metric->currentText();
    plot->points.clear();
    for(const auto& item:rows) {
        auto& t=field(item,"utc_ms");
        if(!t.is_number()) continue;
        auto& value=field(item,key.c_str());
        const auto& y=value.is_object()?field(value,"high_watermark"):value;
        plot->points.append(QPointF(t.get<double>(),y.is_number()?y.get<double>():-1.));
    }
    plot->update();
}

FaultHistory::FaultHistory():select(new QComboBox),table(new QTableWidget(0,10)),description(label()) {
    auto col=new QVBoxLayout(this);
    col->addWidget(select);
    col->addWidget(description);
    table->setHorizontalHeaderLabels({"相对 ms","帧号","帧龄 ms","DI","DI 龄 ms","RO","照度 lx","照度龄 ms","在途编号","上次提交"});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    col->addWidget(table,1);
    col->addWidget(label("显示最近 32 条故障及后续事件中的前后各 5 秒采样。缺测留空，诊断导出保留完整字段。","sub"));
    connect(select,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int i){showClip(i);});
}

void FaultHistory::load(const Json& timeline) {
    QSignalBlocker block(select);
    select->clear();
    clips=Json::array();
    const auto& events=field(timeline,"faults");
    for(auto& e:events) {
        if(field(e,"code")!="FAULT") continue;
        auto item=e;
        for(auto& f:events) if(field(f,"code")=="FAULT_FOLLOWUP" &&
                field(f,"run_id")==field(e,"run_id") && field(f,"clip_id")==field(e,"clip_id")) {
            item["after"]=field(f,"after");
            item["stopped_early"]=field(f,"stopped_early");
            break;
        }
        select->addItem(stamp(e,"utc_ms")+"    "+val(e,"reason"));
        clips.push_back(std::move(item));
    }
    if(clips.empty()) select->addItem("暂无故障采样");
    showClip(0);
}

void FaultHistory::showClip(int index) {
    table->clearContents();
    table->setRowCount(0);
    description->clear();
    if(index<0 || size_t(index)>=clips.size()) return;
    auto& fault=clips.at(index);
    const auto& after=field(fault,"after");
    description->setText("运行 "+val(fault,"run_id")+"    "+(after.is_null()?"后续记录尚未收到":
        field(fault,"stopped_early")==true?"后续记录提前结束":"已有后续记录"));
    auto at=field(fault,"mono_ms");
    for(auto phase:{"before","after"}) for(auto& sample:field(fault,phase)) {
        int i=table->rowCount();
        table->insertRow(i);
        int col=0;
        auto cell=[&](QString text){
            auto item=new QTableWidgetItem(text);
            item->setToolTip(text);
            table->setItem(i,col++,item);
        };
        auto& t=field(sample,"mono_ms");
        cell(t.is_number() && at.is_number()?QString::number(t.get<qint64>()-at.get<qint64>()):"—");
        for(auto key:{"frame_id","frame_age_ms","di_mask","di_age_ms","ro_mask","lux","lux_age_ms",
                      "pending_id","last_commit"}) cell(val(sample,key));
    }
    table->scrollToTop();
}
} // namespace iv
