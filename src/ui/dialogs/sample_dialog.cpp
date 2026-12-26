#include "sample_dialog.hpp"
#include "inspection/station.hpp"
#include <QtWidgets>
#include <algorithm>
#include <array>
#include <cmath>

namespace iv {
namespace {
struct Defect {
    const char* key;
    const char* title;
    const char* color;
};
constexpr Defect kinds[]={
    {"scratch","划痕","#63deee"},
    {"dent","磕碰","#ffbb5f"},
    {"chip","缺口","#ff849e"}
};
struct Region {
    int kind;
    QPolygon points;
};

class Canvas final : public QWidget {
    QImage image;
    double zoom=1;
    QPointF offset,drag;
    QTransform transform() const {
        double scale=zoom*std::min(double(width())/image.width(),double(height())/image.height());
        return QTransform(scale,0,0,scale,(width()-scale*image.width())/2+offset.x(),
                          (height()-scale*image.height())/2+offset.y());
    }
    void constrain() {
        double scale=transform().m11();
        double dx=std::max(0.,(scale*image.width()-width())/2);
        double dy=std::max(0.,(scale*image.height()-height())/2);
        offset={std::clamp(offset.x(),-dx,dx),std::clamp(offset.y(),-dy,dy)};
    }
    void wheelEvent(QWheelEvent* e) override {
        if(!locked) return;
        auto at=e->position();
        auto anchor=transform().inverted().map(at);
        zoom=std::clamp(zoom*std::pow(1.25,e->angleDelta().y()/120.),1.,32.);
        offset+=at-transform().map(anchor);
        constrain();
        update();
    }
    void resizeEvent(QResizeEvent*) override {
        if(locked) constrain();
    }
    void mousePressEvent(QMouseEvent* e) override {
        if(!locked) return;
        if(e->button()==Qt::RightButton) {
            drag=e->pos();
            return;
        }
        if(e->button()!=Qt::LeftButton||kind<0) return;
        auto p=transform().inverted().map(QPointF(e->pos()));
        QPoint pixel(int(std::floor(p.x())),int(std::floor(p.y())));
        if(!image.rect().contains(pixel)||draft.contains(pixel)) return;
        draft.append(pixel);
        changed();
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if(locked&&(e->buttons()&Qt::RightButton)) {
            offset+=QPointF(e->pos())-drag;
            drag=e->pos();
            constrain();
            update();
        }
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(),QColor("#080f17"));
        if(image.isNull()) {
            p.setPen(QColor("#90a7bf"));
            p.drawText(rect(),Qt::AlignCenter,"等待相机画面");
            return;
        }
        auto map=transform();
        p.setRenderHint(QPainter::SmoothPixmapTransform,map.m11()<1);
        p.drawImage(map.mapRect(QRectF(image.rect())),image);
        p.setRenderHint(QPainter::Antialiasing);
        auto draw=[&](const QPolygon& points,int k,bool closed){
            QPolygonF screen;
            for(auto point:points) screen<<map.map(QPointF(point)+QPointF(.5,.5));
            QColor c(kinds[k].color);
            p.setPen(QPen(c,2,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
            if(closed) {
                c.setAlpha(48);
                p.setBrush(c);
                p.drawPolygon(screen);
            } else {
                p.drawPolyline(screen);
                p.setBrush(c);
                for(auto point:screen) p.drawEllipse(point,3,3);
            }
        };
        for(auto& polygon:regions) draw(polygon.points,polygon.kind,true);
        if(!draft.empty()) draw(draft,kind,false);
    }

public:
    bool locked=false;
    int kind=-1;
    QPolygon draft;
    std::vector<Region> regions;
    std::function<void()> changed;
    Canvas() {
        setMinimumSize(260,170);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    }
    void display(const Frame* frame) {
        if(frame) {
            auto& mat=frame->bgr;
            image=QImage(mat.data,mat.cols,mat.rows,int(mat.step),QImage::Format_BGR888).copy();
        } else image=QImage();
        update();
    }
    void fit() {
        offset={};
        zoom=1;
        update();
    }
    bool canClose() const {
        qint64 area=0;
        for(int i=0;i<draft.size();++i) {
            auto a=draft.at(i),b=draft.at((i+1)%draft.size());
            area+=qint64(a.x())*b.y()-qint64(a.y())*b.x();
        }
        return area!=0;
    }
    bool used(int k) const {
        return (kind==k&&!draft.empty())||std::any_of(regions.begin(),regions.end(),
            [k](const Region& r){return r.kind==k;});
    }
    Json polygons() const {
        auto output=Json::array();
        for(auto& r:regions) {
            auto xy=Json::array();
            for(auto p:r.points) xy.push_back({p.x(),p.y()});
            output.push_back({{"kind",kinds[r.kind].key},{"points",std::move(xy)}});
        }
        return output;
    }
};

class SampleDialog final : public QDialog {
    Station& station;
    std::shared_ptr<const Frame> frame;
    bool saving=false;
    Canvas* canvas=new Canvas;
    QLabel *source=new QLabel, *status=new QLabel, *coverage=new QLabel;
    QPushButton *capture=new QPushButton("锁定当前帧"), *fit=new QPushButton("适应窗口"),
                *finish=new QPushButton("闭合区域"), *undo=new QPushButton("撤销"),
                *save=new QPushButton("保存样本");
    QScrollArea* panel=new QScrollArea;
    QLineEdit *part=new QLineEdit, *batch=new QLineEdit, *lighting=new QLineEdit;
    QComboBox *split=new QComboBox, *label=new QComboBox, *role=new QComboBox, *kind=new QComboBox;
    QDoubleSpinBox* angle=new QDoubleSpinBox;
    std::array<QCheckBox*,3> defects{};

    void form() {
        panel->setWidgetResizable(true);
        panel->setFrameShape(QFrame::NoFrame);
        panel->setMinimumWidth(310);
        panel->setMaximumWidth(380);
        auto formFrame=new QFrame;
        formFrame->setObjectName("panel");
        auto box=new QVBoxLayout(formFrame);
        box->setContentsMargins(15,15,15,15);
        box->setSpacing(12);
        auto heading=new QLabel("实物与拍摄条件");
        heading->setObjectName("title");
        box->addWidget(heading);
        auto fields=new QFormLayout;
        fields->setSpacing(9);
        fields->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        box->addLayout(fields);
        part->setPlaceholderText("同一实物沿用同一编号");
        batch->setPlaceholderText("来料批次");
        lighting->setPlaceholderText("灯位或光照方案");
        angle->setRange(-360,360);
        angle->setSuffix(" °");
        angle->setStyleSheet("QDoubleSpinBox {background:#0c1623;border:1px solid #2a4056;border-radius:6px;padding:6px;}");
        split->addItems({"pilot","fit","val"});
        label->addItems({"选择人工标签","OK","NG"});
        role->addItems({"选择拍摄轮次","主图","复拍"});
        fields->addRow("实物号",part);
        fields->addRow("批次号",batch);
        fields->addRow("分组",split);
        fields->addRow("人工标签",label);
        fields->addRow("轮次",role);
        fields->addRow("照明",lighting);
        fields->addRow("角度",angle);
        auto note=new QLabel("fit 和 val 仅收录良品。开发用缺陷件归入 pilot。每件首次拍摄选主图。");
        note->setObjectName("sub");
        note->setWordWrap(true);
        box->addWidget(note);
        auto categories=new QLabel("缺陷类别   /   可多选");
        categories->setObjectName("title");
        box->addWidget(categories);
        auto choices=new QHBoxLayout;
        for(int i=0;i<3;++i) {
            auto check=defects[i]=new QCheckBox(kinds[i].title);
            check->setStyleSheet(QString("color:%1").arg(kinds[i].color));
            check->setToolTip(kinds[i].key);
            choices->addWidget(check);
            kind->addItem(QString("%1   /   %2").arg(kinds[i].title,kinds[i].key));
            connect(check,&QCheckBox::toggled,this,[this,i](bool on){
                if(on&&canvas->draft.empty()) kind->setCurrentIndex(i);
                controls();
            });
        }
        box->addLayout(choices);
        box->addWidget(new QLabel("当前绘制类别"));
        box->addWidget(kind);
        coverage->setWordWrap(true);
        box->addWidget(coverage);
        box->addStretch();
        panel->setWidget(formFrame);
        for(auto e:{part,batch,lighting}) connect(e,&QLineEdit::textChanged,this,[this]{controls();});
        for(auto c:{split,label,role,kind}) connect(c,&QComboBox::currentTextChanged,this,[this]{controls();});
    }

public:
    SampleDialog(Station& s,QWidget* parent):QDialog(parent),station(s) {
        setWindowTitle("实物采样与原图标注");
        resize(QSize(1250,780).boundedTo(screen()->availableGeometry().size()*0.92));
        auto layout=new QVBoxLayout(this);
        layout->setContentsMargins(16,14,16,14);
        layout->setSpacing(10);
        auto body=new QHBoxLayout;
        layout->addLayout(body,1);
        auto view=new QVBoxLayout;
        body->addLayout(view,1);
        auto header=new QHBoxLayout;
        source->setObjectName("title");
        source->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        header->addWidget(source,1);
        header->addWidget(capture);
        view->addLayout(header);
        view->addWidget(canvas,1);
        auto help=new QLabel("勾选缺陷后左键逐点描边，至少三个点。滚轮缩放，按住右键拖动画面。");
        help->setObjectName("sub");
        help->setWordWrap(true);
        view->addWidget(help);
        auto actions=new QHBoxLayout;
        actions->addWidget(fit);
        actions->addStretch();
        actions->addWidget(undo);
        actions->addWidget(finish);
        view->addLayout(actions);
        form();
        body->addWidget(panel);
        auto footer=new QHBoxLayout;
        status->setTextFormat(Qt::PlainText);
        status->setTextInteractionFlags(Qt::TextSelectableByMouse);
        status->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        status->setText("请先锁定当前帧。采样不计入产量。");
        footer->addWidget(status,1);
        save->setObjectName("primary");
        auto close=new QPushButton("关闭");
        footer->addWidget(close);
        footer->addWidget(save);
        layout->addLayout(footer);
        for(auto b:{capture,fit,undo,finish,save,close}) b->setAutoDefault(false);
        canvas->changed=[this]{controls();};
        connect(close,&QPushButton::clicked,this,&QDialog::reject);
        connect(capture,&QPushButton::clicked,this,[this]{lockOrRelease();});
        connect(fit,&QPushButton::clicked,this,[this]{canvas->fit();});
        connect(undo,&QPushButton::clicked,this,[this]{
            if(!canvas->draft.empty()) canvas->draft.removeLast();
            else canvas->regions.pop_back();
            controls();
        });
        connect(finish,&QPushButton::clicked,this,[this]{
            canvas->regions.push_back({canvas->kind,canvas->draft});
            canvas->draft.clear();
            controls();
        });
        connect(save,&QPushButton::clicked,this,[this]{submit();});
        auto timer=new QTimer(this);
        connect(timer,&QTimer::timeout,this,[this]{if(!frame) preview(false);});
        timer->start(100);
        preview(false);
        controls();
    }

private:
    void preview(bool freeze) {
        auto v=station.view();
        bool ready=v.cameraOk&&v.preview&&!v.busy&&!v.sampling;
        capture->setEnabled(ready);
        if(freeze&&ready) frame=v.preview;
        canvas->display(v.preview.get());
        QString title=frame?"已锁定":!v.cameraOk?"相机离线":!ready?"等待相机就绪":"实时预览";
        if(v.preview) title+=QString("    ·    帧 %1     %2 × %3").arg(v.preview->seq)
                                  .arg(v.preview->bgr.cols).arg(v.preview->bgr.rows);
        source->setText(title);
    }
    void release() {
        frame.reset();
        canvas->draft.clear();
        canvas->regions.clear();
        canvas->fit();
        capture->setText("锁定当前帧");
        preview(false);
        controls();
    }
    void lockOrRelease() {
        if(frame) {
            if((!canvas->draft.empty()||!canvas->regions.empty())&&
               QMessageBox::question(this,"重新取景","放弃当前帧已绘制的区域并返回预览？",
                    QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
            release();
            status->setText("请重新锁定当前帧。");
            return;
        }
        preview(true);
        if(!frame) return;
        capture->setText("返回预览");
        status->setText("已锁定原图。填写实物信息后保存。");
        controls();
    }
    void controls() {
        bool active=frame&&!saving;
        panel->setEnabled(active);
        canvas->locked=bool(frame);
        canvas->setEnabled(!saving);
        if(frame) capture->setEnabled(!saving);
        fit->setEnabled(active);
        bool ng=label->currentIndex()==2;
        bool drawing=!canvas->draft.empty();
        bool marked=!canvas->regions.empty();
        auto labels=static_cast<QStandardItemModel*>(label->model());
        labels->item(2)->setEnabled(split->currentIndex()==0);
        split->setEnabled(!ng);
        label->setEnabled(!drawing&&!marked);
        int first=-1;
        auto choices=static_cast<QStandardItemModel*>(kind->model());
        for(int i=0;i<3;++i) {
            defects[i]->setEnabled(ng&&!canvas->used(i));
            bool enabled=ng&&defects[i]->isChecked();
            choices->item(i)->setEnabled(enabled);
            if(enabled&&first<0) first=i;
        }
        if(first>=0&&(kind->currentIndex()<0||!defects[kind->currentIndex()]->isChecked()))
            kind->setCurrentIndex(first);
        kind->setEnabled(first>=0&&!drawing);
        canvas->kind=first<0?-1:kind->currentIndex();
        canvas->setCursor(canvas->kind<0?Qt::ArrowCursor:Qt::CrossCursor);
        canvas->update();
        undo->setText(drawing?"撤销顶点":"撤销区域");
        undo->setEnabled(active&&(drawing||marked));
        finish->setEnabled(active&&canvas->canClose());
        bool complete=ng?first>=0:label->currentIndex()==1;
        save->setEnabled(active&&!drawing&&complete&&role->currentIndex()>0&&
                         !part->text().trimmed().isEmpty()&&!batch->text().trimmed().isEmpty()&&
                         !lighting->text().trimmed().isEmpty());
        if(drawing) coverage->setText(QString("当前 %1 个顶点，请闭合区域或撤销后保存。").arg(canvas->draft.size()));
        else if(marked) coverage->setText(QString("已标注 %1 个区域，保存各类别的并集掩膜。").arg(int(canvas->regions.size())));
        else if(ng&&first<0) coverage->setText("请勾选至少一类缺陷。可按类别在原图上绘制区域。");
        else coverage->setText("未提供掩膜。仅保存图像级标签，不参与定位评分。");
        coverage->setStyleSheet(marked&&!drawing?"color:#4ddbc1":"color:#ffbe69");
    }
    void submit() {
        QStringList selected;
        if(label->currentIndex()==2)
            for(int i=0;i<3;++i) if(defects[i]->isChecked()) selected<<kinds[i].key;
        Json annotation={{"part_id",part->text().trimmed().toStdString()},
            {"batch_id",batch->text().trimmed().toStdString()},{"split",split->currentText().toStdString()},
            {"label",label->currentText().toStdString()},{"lighting",lighting->text().trimmed().toStdString()},
            {"angle_deg",angle->value()},{"primary",role->currentIndex()==1?1:0},
            {"defects",selected.join("|").toStdString()},{"polygons",canvas->polygons()}};
        saving=true;
        controls();
        status->setText("正在保存原图与标注…");
        station.sample(frame,std::move(annotation),[dialog=QPointer<SampleDialog>(this)](Json data,std::string error){
            QMetaObject::invokeMethod(qApp,[dialog,data=std::move(data),error=std::move(error)]{
                if(!dialog) return;
                dialog->saving=false;
                if(error.empty()) {
                    dialog->status->setText("已保存    "+QString::fromStdString(data.at("path").get<std::string>()));
                    dialog->release();
                    dialog->role->setCurrentIndex(0);
                    dialog->label->setCurrentIndex(0);
                    for(auto c:dialog->defects) c->setChecked(false);
                } else {
                    dialog->status->setText("保存失败    "+QString::fromStdString(error));
                    dialog->controls();
                }
                dialog->status->setToolTip(dialog->status->text());
            },Qt::QueuedConnection);
        });
    }
};
}

void openSampleDialog(Station& station,QWidget* parent) {
    if(!captureOnly(station.config())) {
        QMessageBox::information(parent,"实物采样","请切换到 capture 采集模式。");
        return;
    }
    auto dialog=new SampleDialog(station,parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->open();
}
} // namespace iv
