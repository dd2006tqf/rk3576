#include "ui/window_impl.hpp"
#include "ui/format.hpp"
#include "ui/widgets/plot.hpp"
#include "ui/widgets/range.hpp"
#include "ui/widgets/theme.hpp"
#include "ui/widgets/widgets.hpp"
#include <QDialog>
#include <QHeaderView>
#include <QTableWidget>
#include <array>

namespace iv {
namespace {
void showLatency(QWidget* parent,const Json& cycles,const Json& latency) {
    QDialog dialog(parent);
    dialog.setWindowTitle("接件周期与分段耗时");
    dialog.resize(970,465);
    auto box=new QVBoxLayout(&dialog);
    box->addWidget(label(QString("共 %1 个周期    ·    未建单取消 %2    ·    进行中 %3    ·    错误 %4    ·    待复核 %5")
        .arg(val(cycles,"total"),val(cycles,"cancelled"),val(cycles,"pending"),val(cycles,"failed"),val(cycles,"review"))));
    box->addWidget(label("原判 OK / NG 共 "+val(cycles,"decided")+" 件，其中 "+val(cycles,"suppressed")+" 件未取得现场输出资格"));
    auto& commits=field(cycles,"commits");
    auto& rework=field(cycles,"rework");
    box->addWidget(label(QString("提交跟踪 %1 件    ·    其中超时 %2 件    ·    迟到 %3 件    ·    后端加载后首件 %4 件")
        .arg(val(commits,"tracked"),val(commits,"timed_out"),val(commits,"late"),val(commits,"first_after_load"))));
    box->addWidget(label(QString("区间内重复实物号 %1 个    ·    复检 %2 次    ·    不计空实物号")
        .arg(val(rework,"parts"),val(rework,"repeats"))));
    auto table=new QTableWidget(4,7);
    table->setHorizontalHeaderLabels({"阶段","有记录","缺测","P50 (ms)","P95 (ms)","P99 (ms)","最长 (ms)"});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    table->verticalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::ResizeToContents);
    const char* stages[]={"到位 → 锁帧","锁帧 → 提交","提交 → 继电器回读","提交 → 界面首次绘制"};
    for(int i=0;i<4;++i) {
        table->setItem(i,0,new QTableWidgetItem(stages[i]));
        for(int j=1;j<7;++j) table->setItem(i,j,new QTableWidgetItem(j<3?"0":"—"));
    }
    for(const auto& stage:latency) {
        auto i=stage.at("stage").get<int>();
        table->item(i,1)->setText(val(stage,"measured"));
        table->item(i,2)->setText(val(stage,"missing"));
        int col=3;
        for(auto k:{"p50_us","p95_us","p99_us","max_us"}) {
            if(field(stage,k).is_number())
                table->item(i,col)->setText(QString::number(stage.at(k).get<double>()/1000.,'f',3));
            ++col;
        }
    }
    box->addWidget(table,1);
    auto note=label("按接件时间统计新记录。耗时仅包含原判 OK 或 NG 的工件。未启用的设备和未在实时页绘制的结果会计入对应阶段的缺测，缺测不参与百分位计算。","sub");
    note->setWordWrap(true);
    box->addWidget(note);
    auto close=button("关闭");
    box->addWidget(close,0,Qt::AlignRight);
    QObject::connect(close,&QPushButton::clicked,&dialog,&QDialog::accept);
    dialog.exec();
}
} // namespace

class Window::StatsPage final:public Page {
    Range statsTime;
    Filter counted;
    int statsSeq=0;
    std::array<QPushButton*,5> totals{};
    QLabel *rate=label({},"title"), *changes=label(), *trendInfo=label({}, "sub");
    Plot* trend=new Plot("ms");
    QPushButton* latency=button("分段耗时");
    Json cycleCounts,cycleLatency;
    QWidget* distribution=new QWidget;

public:
    explicit StatsPage(Window& window):Page(window) {
        statsTime.addTo(col);
        auto summary=row(col);
        auto calc=button("更新统计","primary");
        summary->addWidget(rate);
        summary->addSpacing(20);
        summary->addWidget(changes);
        summary->addStretch();
        summary->addWidget(latency);
        connect(latency,&QPushButton::clicked,this,[this]{showLatency(&host,cycleCounts,cycleLatency);});
        auto filter=[this]{return statsTime.filter();};
        auto repeats=button("导出复检");
        repeats->setToolTip("区间内同一实物号检测两次以上，复检次数按总次数减一计算。不能据此认定零件已返修。");
        summary->addWidget(repeats);
        bindReport(repeats,Report::Rework,"rework.csv",filter);
        auto cycles=button("导出接件周期");
        cycles->setToolTip("按接件时间和配方版本导出，包括未建单的接件周期。各时刻为本次运行起点后的微秒数。");
        summary->addWidget(cycles);
        bindReport(cycles,Report::Cycles,"cycle.csv",filter);
        auto performance=button("导出单件耗时");
        performance->setToolTip("按接件时间和配方版本导出。定位耗时在锁帧前，判定含叠图，提交含存图与数据库写入。空白表示无记录。");
        summary->addWidget(performance);
        bindReport(performance,Report::Performance,"performance.csv",filter);
        summary->addWidget(calc);
        connect(calc,&QPushButton::clicked,this,[this]{statistics();});
        auto counters=row(col);
        for(int i=0;i<5;++i) {
            auto b=totals[i]=button({});
            b->setMinimumHeight(90);
            counters->addWidget(b,1);
            connect(b,&QPushButton::clicked,this,[this,i]{
                host.openHistory(statsTime.begin->dateTime(),statsTime.end->dateTime(),str(counted.version),i);
            });
        }
        distribution->setFixedHeight(10);
        auto bar=new QHBoxLayout(distribution);
        bar->setContentsMargins(0,0,0,0);
        bar->setSpacing(0);
        for(auto color:{mint,red,amber,ice}) {
            auto section=new QFrame;
            section->setStyleSheet(QString("background:%1").arg(color));
            bar->addWidget(section);
        }
        col->addWidget(distribution);
        auto chart=panel("锁帧至提交耗时   /   最近 100 条耗时记录");
        chart->addWidget(trend,1);
        chart->addWidget(trendInfo);
        col->addWidget(chart->parentWidget(),1);
        auto invalidate=[this]{++statsSeq;clearStats();};
        connect(statsTime.version,&QLineEdit::textChanged,this,invalidate);
        for(auto time:{statsTime.begin,statsTime.end}) connect(time,&QDateTimeEdit::dateTimeChanged,this,invalidate);
    }

    void statistics() {
        int seq=++statsSeq;
        clearStats();
        counted=statsTime.filter();
        if(counted.begin>=counted.end) {report("截止时间应晚于起始时间",true);return;}
        station.statistics(counted,queued([this,seq](Json stats,std::string e){
            if(seq!=statsSeq) return;
            if(!e.empty()) {report(str(e),true);return;}
            cycleCounts=stats.at("cycles");
            cycleCounts["commits"]=stats.value("commits",Json::object());
            cycleCounts["rework"]=stats.at("rework");
            cycleLatency=stats.at("latency");
            latency->setEnabled(true);
            QString names[]={"已提交","合格  OK","拒收  NG","待复核  REVIEW","错误  ERROR"};
            const char* keys[]={"total","OK","NG","REVIEW","ERROR"};
            const char* colors[]={"#ebf6ff",mint,red,amber,ice};
            auto total=stats.at("total").get<qint64>();
            auto ok=stats.at("OK").get<qint64>(), ng=stats.at("NG").get<qint64>();
            rate->setText(ok+ng?"合格率   "+QString::number(ok*100./(ok+ng),'f',2)+"%":"暂无有效判定");
            changes->setText("人工改判   "+val(stats,"changed")+" 件");
            distribution->setVisible(total>0);
            auto bar=static_cast<QHBoxLayout*>(distribution->layout());
            for(int i=0;i<5;++i) {
                auto b=totals[i];
                b->setEnabled(true);
                b->setText(names[i]+"\n"+val(stats,keys[i]));
                b->setStyleSheet(QString("color:%1;font-size:17px;").arg(colors[i]));
                if(i) {
                    int n=stats.at(keys[i]).get<int>();
                    bar->itemAt(i-1)->widget()->setVisible(n>0);
                    bar->setStretch(i-1,n);
                }
            }
            auto& rows=stats.at("trend");
            for(auto it=rows.rbegin();it!=rows.rend();++it)
                trend->points.append(QPointF(it->at("captured_ms").get<double>(),it->at("elapsed_ms").get<double>()));
            trend->update();
            auto missing=stats.at("missing").get<qint64>();
            trendInfo->setText(QString("锁帧至提交 (ms)    P50  %1     P95  %2     P99  %3     ·     有效 %4 件     ·     缺测 %5 件     ·     图示 %6 件")
                .arg(val(stats,"p50_ms"),val(stats,"p95_ms"),val(stats,"p99_ms"))
                .arg(total-missing).arg(missing).arg(int(rows.size())));
        }));
    }

private:
    void clearStats() {
        latency->setEnabled(false);
        rate->setText("请更新统计");
        changes->clear();
        trendInfo->clear();
        trend->points.clear();
        trend->update();
        distribution->hide();
        for(auto b:totals) {b->setEnabled(false);b->setText("—");}
    }
};

void Window::addStatsPage() {
    statsPage=new StatsPage(*this);
    pages->addWidget(statsPage);
}

void Window::statistics() {statsPage->statistics();}
}
