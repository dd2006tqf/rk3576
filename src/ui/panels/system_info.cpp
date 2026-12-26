#include "ui/panels/system_info.hpp"
#include "inspection/station.hpp"
#include "ui/format.hpp"
#include "ui/widgets/runtime_charts.hpp"
#include "ui/widgets/widgets.hpp"
#include <QApplication>
#include <QDialog>
#include <QPointer>
#include <QTabWidget>

namespace iv {
namespace {
QString yesNo(const Json& x) { return x.is_boolean()?(x==true?"是":"否"):"未知"; }
QString boardSummary(const Json& b) {
    const auto& serial=field(b,"serial");
    const auto& can=field(b,"can");
    const auto& link=field(can,"controller");
    QStringList text={val(b,"model")+"    "+val(b,"arch"),val(b,"os")+"    内核 "+val(b,"kernel"),""};
    for(auto& [name,device]:field(b,"network").items()) {
        QStringList ips;
        for(const auto& ip:field(device,"addresses")) ips.append(str(ip.get<std::string>()));
        text<<str(name)+"    "+val(device,"state")+"    载波 "+yesNo(field(device,"carrier"))+"    "+ips.join("   ");
    }
    text<<""<<val(can,"interface")+"    设定速率 "+val(can,"expected_bitrate")+"    实际速率 "+val(link,"bitrate")
             +"    控制器 "+val(link,"state",val(can,"controller_error"));
    text<<val(serial,"port")+"    可读 "+yesNo(field(serial,"readable"))+"    可写 "+yesNo(field(serial,"writable"))
             +"    本进程已打开 "+yesNo(field(serial,"self_open"));
    text<<"可见占用进程 "+val(serial,"visible_pids")+"    扫描不完整 "+yesNo(field(serial,"scan_incomplete"));
    text<<"权限或采样时限可能导致漏报。即使列表为空，也不能据此判断串口空闲。";
    return text.join("\n");
}
QString processSummary(const Json& p,const Json& resources) {
    auto& launch=field(p,"launch");
    QStringList text={"本次运行  "+val(launch,"run_id"),"上次运行  "+val(launch,"previous_run_id"),
                      "启动记录  "+val(launch,"restart_reason")+"    待确认 "+yesNo(field(p,"restart_pending")),
                      "最近恢复 "+val(p,"recovery_ms")+" ms    迟到提交 "+val(p,"late_commits")+
                      "    被拒触发 "+val(p,"busy_rejected")+"    跳帧 "+val(p,"skipped"),""};
    for(auto name:{"writer","reader","inference"}) {
        const auto& q=field(p,name);
        text<<QString("%1    等待 %2    峰值 %3    正在处理 %4    已完成 %5    被拒 %6")
                .arg(name,val(q,"queue_depth"),val(q,"high_watermark"),yesNo(field(q,"running")),
                     val(q,"completed"),val(q,"rejected"));
    }
    for(auto name:{"review_requests","export_requests"}) {
        const auto& a=field(p,name);
        const QString title=QLatin1String(name)=="review_requests"?"复核":"导出";
        text<<QString("%1    在途 %2    峰值 %3    完成 %4    失败 %5    取消 %6    重试 %7")
            .arg(title,val(a,"pending"),val(a,"high_watermark"),val(a,"completed"),
                 val(a,"failed"),val(a,"cancelled"),val(a,"retries"));
    }
    text<<"取消按放弃草稿或退出导出选择计，重试按最近失败的同一检测号或同类报表再次提交计。";
    const auto& journal=field(p,"journal");
    text<<"事件待对账 "+val(journal,"deferred_events")+"    已对账 "+val(journal,"reconciled_events")+
          "    仅留进程日志 "+val(journal,"stderr_only");
    text<<""<<"内存 "+val(resources,"rss_kib")+" KiB    峰值 "+val(resources,"peak_rss_kib")
             +" KiB    文件描述符 "+val(resources,"fd_count")+"    线程 "+val(resources,"threads");
    auto& health=field(p,"health");
    text<<"看门狗心跳 "+val(health,"watchdog_sent")+" 次    通知失败 "+val(health,"notify_failures")
             +" 次    日志丢行 "+val(field(p,"journal"),"dropped_lines");
    return text.join("\n");
}
}
void openSystemInfo(QWidget* parent,Station& station) {
    auto dialog=new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("主板与进程");
    dialog->resize(930,610);
    auto layout=new QVBoxLayout(dialog);
    auto top=row(layout);
    auto status=label("按需读取系统信息，不改变设备配置","sub");
    top->addWidget(status,1);
    auto refresh=button("刷新");
    top->addWidget(refresh);
    auto tabs=new QTabWidget;
    layout->addWidget(tabs,1);
    auto page=[&](const QString& title) {
        auto view=new QPlainTextEdit;
        view->setReadOnly(true);
        tabs->addTab(view,title);
        return view;
    };
    auto board=page("板卡与接口"),process=page("运行状态");
    auto trends=new ResourceTrends;
    auto faults=new FaultHistory;
    tabs->addTab(trends,"资源趋势");
    tabs->addTab(faults,"故障时间线");
    auto raw=page("详细快照");
    QObject::connect(refresh,&QPushButton::clicked,dialog,[=,&station]{
        refresh->setEnabled(false);
        status->setText("正在读取…");
        station.systemInfo([=,guard=QPointer<QDialog>(dialog)](Json data,std::string error){
            auto timeline=field(data,"timeline");
            if(data.is_object()) data.erase("timeline");
            QMetaObject::invokeMethod(qApp,[=,timeline=std::move(timeline),data=std::move(data)]{
                if(!guard) return;
                refresh->setEnabled(true);
                trends->load(timeline);
                faults->load(timeline);
                if(!error.empty()) {
                    status->setText(str(error));
                    board->clear();process->clear();raw->clear();
                    return;
                }
                auto& b=field(data,"board");
                board->setPlainText(boardSummary(b));
                process->setPlainText(processSummary(field(data,"process"),field(data,"resources")));
                raw->setPlainText(jsonText(data));
                status->setText("采样时间    "+stamp(b,"utc_ms")+"    仅显示本次快照");
            },Qt::QueuedConnection);
        });
    });
    dialog->show();
    refresh->click();
}
}
