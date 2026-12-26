#include "ui/panels/background_panel.hpp"
#include "common/signals.hpp"
#include "inspection/station.hpp"
#include "ui/format.hpp"
#include "ui/widgets/picture.hpp"
#include "ui/widgets/theme.hpp"
#include "ui/widgets/widgets.hpp"
#include <QComboBox>
#include <QProgressBar>
#include <algorithm>

namespace iv {
BackgroundPanel::BackgroundPanel(QVBoxLayout* col,Picture* preview,const Json& config):
    target(new QComboBox), learn(button("一键学习背景","primary")), activate(button("切换底板")),
    restore(button("恢复原木桌")), current(label({},"title")), state(label()), help(label({},"sub")),
    feedback(label()), progress(new QProgressBar) {
    auto panes=row(col);
    auto picture=panel("空台预览");
    for(const auto& spec:config.at("bench_specs"))
        preview->guidePadding=std::max(preview->guidePadding,spec.value("padding_px",0));
    picture->addWidget(preview,1);
    picture->addWidget(label("青框为放件区。学习前请清空外侧虚线内的全部区域。","sub"));
    panes->addWidget(picture->parentWidget(),5);

    auto controls=panel("背景管理");
    panes->addWidget(controls->parentWidget(),4);
    auto heading=row(controls);
    heading->addWidget(current,1);
    tint(current,mint);
    heading->addWidget(restore);
    controls->addWidget(state);
    auto options=row(controls);
    options->addWidget(label("目标底板"));
    for(const QString& id:QStringList{"wood","black","gray"}) target->addItem(backgroundTitle(id),id);
    options->addWidget(target,1);
    options->addWidget(activate);
    controls->addWidget(help);
    controls->addWidget(learn);
    controls->addWidget(progress);
    progress->setStyleSheet("QProgressBar {background:#0c1623;border:none;border-radius:4px;}"
                            "QProgressBar::chunk {background:#4ddbc1;border-radius:4px;}");
    progress->setTextVisible(false);
    progress->setFixedHeight(8);
    controls->addWidget(feedback,1);
    for(auto l:{state,help,feedback}) {
        l->setWordWrap(true);
        l->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    }
    feedback->setAlignment(Qt::AlignTop|Qt::AlignLeft);
    QObject::connect(target,qOverload<int>(&QComboBox::currentIndexChanged),feedback,&QLabel::clear);
}

QString BackgroundPanel::blocker(const View& v) {
    if(!v.error.empty()) return str(v.error);
    if(v.ngNeedsAck) return "请先确认 NG 并清台";
    if(!v.paused) return "请先清台，再点右上角「暂停接件」";
    if(v.busy || v.sampling) return "等待当前任务完成";
    if(!v.cameraOk || !v.preview) return "等待相机预览";
    if(field(v.devices,"linked")!=true || field(v.devices,"lux_ok")!=true) return "等待设备连接";
    if(field(v.devices,"ro_valid")!=true || field(v.devices,"ro_mask")!=signal::off) return "等待所有输出关闭";
    if(field(v.devices,"in_place")==true || field(v.devices,"pressed")==true) return "请抽出 X1 纸片，松开 X2";
    if(!v.background.contains("active")) return "等待背景加载";
    return {};
}

void BackgroundPanel::update(const View& v,bool pending) {
    const auto& bg=v.background;
    const bool busy=pending || field(bg,"busy")==true;
    const auto active=val(bg,"active"),loadError=val(bg,"error","");
    current->setText(loadError.isEmpty()?"当前背景   "+backgroundTitle(active):QString("背景加载失败"));
    tint(current,loadError.isEmpty()?mint:red);
    if(!initialized && bg.contains("active")) {
        target->setCurrentIndex(std::max(0,target->findData(active)));
        initialized=true;
    }
    const auto& saved=field(bg,"slots");
    const auto selected=target->currentData().toString();
    auto learned=[&](const QString& id) {
        return std::find(saved.begin(),saved.end(),id.toStdString())!=saved.end();
    };
    for(int i=0;i<target->count();++i) {
        const auto id=target->itemData(i).toString();
        const auto text=backgroundTitle(id)+(id==active?"   ·   使用中":learned(id)?"   ·   已学习":"   ·   未学习");
        if(target->itemText(i)!=text) target->setItemText(i,text);
    }
    const auto wait=blocker(v);
    const bool ready=!busy && wait.isEmpty();
    target->setEnabled(!busy);
    learn->setEnabled(ready);
    activate->setEnabled(ready && selected!=active && learned(selected));
    restore->setEnabled(ready && (active!="factory" || !loadError.isEmpty()));
    help->setText(learned(selected)?"重新学习会替换所选底板的记录，成功后立即使用。"
                                  :"首次使用请学习空台，成功后自动切换到所选底板。");
    progress->setVisible(busy && learning);
    if(busy) {
        const int total=bg.value("total",0),done=bg.value("progress",0);
        progress->setRange(0,total);
        progress->setValue(done);
        state->setText(learning && total>0?QString("学习中    %1 / %2 帧，请保持空台静止").arg(done).arg(total):
                       QString("正在更新背景，请保持空台静止"));
    } else {
        state->setText(ready?"已暂停，输出全关。请移开手和螺母，保持底板静止。":wait);
        if(feedback->text().isEmpty() && !loadError.isEmpty()) result(loadError,true);
    }
    tint(state,busy?ice:ready?mint:amber);
}

void BackgroundPanel::result(const QString& message,bool failed) {
    feedback->setText(message);
    feedback->setToolTip(message);
    tint(feedback,failed?red:mint);
}
} // namespace iv
