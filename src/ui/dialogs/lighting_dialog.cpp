#include "common/files.hpp"
#include "lighting_dialog.hpp"
#include "lighting_steps.hpp"
#include "inspection/station.hpp"
#include <QtWidgets>
#include <algorithm>
#include <cmath>

namespace iv {
namespace {
constexpr const char* colors[]={"#4ddbc1","#76b9ff","#ff8199","#ffbf69"};

Json polygon(const QPolygon& points) {
    Json value=Json::array();
    for(auto p:points) value.push_back({p.x(),p.y()});
    return value;
}
Json box(const QRect& r) {
    if(r.isEmpty()) return nullptr;
    return Json::array({r.x(),r.y(),r.width(),r.height()});
}

class LightingImage final : public QGraphicsView {
    QImage image;
    bool panning=false;
    QPoint previous;
    std::optional<QPoint> start;
    int region=0;
    int zoom=0;

    QPoint pixel(QPoint pos) const {
        auto p=mapToScene(pos);
        return QPoint(int(std::floor(p.x())),int(std::floor(p.y())));
    }
    void mousePressEvent(QMouseEvent* e) override {
        if(!locked) return;
        if(e->button()==Qt::RightButton) {
            panning=true;
            previous=e->pos();
            return;
        }
        auto p=pixel(e->pos());
        if(hidden||e->button()!=Qt::LeftButton||!image.rect().contains(p)) return;
        if(tool<2) {
            if(!outlines[tool].contains(p)) outlines[tool].append(p);
        } else {
            region=tool-2;
            start=p;
        }
        changed();
    }
    void drawBox(QPoint pos) {
        auto p=pixel(pos);
        int x=std::clamp(p.x(),0,image.width()-1);
        int y=std::clamp(p.y(),0,image.height()-1);
        rects[region]=QRect(QPoint(std::min(start->x(),x),std::min(start->y(),y)),
                            QPoint(std::max(start->x(),x),std::max(start->y(),y)));
        changed();
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if(panning) {
            QPoint delta=previous-e->pos();
            horizontalScrollBar()->setValue(horizontalScrollBar()->value()+delta.x());
            verticalScrollBar()->setValue(verticalScrollBar()->value()+delta.y());
            previous=e->pos();
        } else if(start) drawBox(e->pos());
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if(e->button()==Qt::RightButton) panning=false;
        if(start&&e->button()==Qt::LeftButton) {
            drawBox(e->pos());
            start.reset();
        }
    }
    void wheelEvent(QWheelEvent* e) override {
        if(!locked) return;
        int next=std::clamp(zoom+(e->angleDelta().y()>0?1:-1),0,16);
        double factor=std::pow(1.25,next-zoom);
        zoom=next;
        scale(factor,factor);
    }
    void resizeEvent(QResizeEvent* event) override {
        QGraphicsView::resizeEvent(event);
        if(!zoom) fit();
    }
    void drawBackground(QPainter* p,const QRectF& exposed) override {
        p->fillRect(exposed,QColor("#080f17"));
        if(image.isNull()) return;
        p->setRenderHint(QPainter::SmoothPixmapTransform,transform().m11()<1);
        p->drawImage(QPointF(0,0),image);
    }
    void drawForeground(QPainter* p,const QRectF&) override {
        if(!locked||hidden) return;
        p->setRenderHint(QPainter::Antialiasing);
        p->setBrush(Qt::NoBrush);
        for(int i=0;i<4;++i) {
            QPen pen(QColor(colors[i]),tool==i?2.:1.25);
            pen.setCosmetic(true);
            p->setPen(pen);
            if(i<2) {
                QPolygonF points;
                for(auto pt:outlines[i]) points.append(QPointF(pt)+QPointF(.5,.5));
                p->drawPolygon(points);
                if(tool==i) {
                    double r=2.5/transform().m11();
                    for(auto point:points) p->drawEllipse(point,r,r);
                }
            } else if(!rects[i-2].isEmpty()) p->drawRect(QRectF(rects[i-2]));
        }
    }

public:
    bool locked=false,hidden=false;
    int tool=0;
    QPolygon outlines[2];
    QRect rects[2];
    std::function<void()> changed;
    LightingImage() {
        setScene(new QGraphicsScene(this));
        setFrameShape(QFrame::NoFrame);
        setMinimumSize(260,160);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
        setResizeAnchor(QGraphicsView::AnchorViewCenter);
    }
    void fit() {
        zoom=0;
        if(!image.isNull()) fitInView(sceneRect(),Qt::KeepAspectRatio);
    }
    void display(const Frame* frame) {
        QSize old=image.size();
        if(frame) {
            auto& m=frame->bgr;
            image=QImage(m.data,m.cols,m.rows,int(m.step),QImage::Format_BGR888).copy();
        } else image=QImage();
        if(image.size()!=old) {
            setSceneRect(QRectF(image.rect()));
            fit();
        }
        viewport()->update();
    }
    bool has(int i) const {
        return i<2?!outlines[i].isEmpty():!rects[i-2].isEmpty();
    }
    void reset() {
        for(auto& poly:outlines) poly.clear();
        for(auto& rect:rects) rect=QRect();
        start.reset();
        panning=false;
        fit();
    }
};

class LightingDialog final : public QDialog {
    Station& station;
    std::shared_ptr<const Frame> frame;
    Json devices,lockedRecipe;
    bool pending=false;
    LightingImage* image=new LightingImage;
    QLabel *title=new QLabel, *guide=new QLabel, *status=new QLabel;
    QTabBar* tools=new QTabBar;
    QPushButton *freeze=new QPushButton("锁定当前帧"), *undo=new QPushButton("撤销"),
                *erase=new QPushButton("清空本区"), *submit=new QPushButton("保存并继续"),
                *steps=new QPushButton("照度逐档");
    QCheckBox* hideLines=new QCheckBox("隐藏标线");
    QScrollArea* panel=new QScrollArea;
    QLineEdit *run=new QLineEdit(QString::fromStdString(uid())), *part=new QLineEdit, *notes=new QLineEdit;
    QComboBox *light=new QComboBox, *target=new QComboBox, *angle=new QComboBox,
              *contour=new QComboBox, *visible=new QComboBox;
    QSpinBox* repeat=new QSpinBox;
    QDoubleSpinBox *distance=new QDoubleSpinBox, *fov=new QDoubleSpinBox;

    void buildForm() {
        panel->setFrameShape(QFrame::NoFrame);
        panel->setWidgetResizable(true);
        panel->setMinimumWidth(330);
        panel->setMaximumWidth(390);
        auto card=new QFrame;
        card->setObjectName("panel");
        card->setStyleSheet("QSpinBox,QDoubleSpinBox {background:#0c1623;border:1px solid #2a4056;border-radius:6px;padding:5px;}");
        auto form=new QFormLayout(card);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setContentsMargins(14,14,14,14);
        form->setSpacing(9);
        auto heading=new QLabel("拍摄条件   /   pilot");
        heading->setObjectName("title");
        form->addRow(heading);
        run->setValidator(new QRegularExpressionValidator(QRegularExpression("[a-zA-Z0-9_-]{1,96}"),run));
        run->setToolTip("默认新建一组。续拍时在首次保存前填入已有组号。");
        part->setPlaceholderText("练习件编号");
        notes->setPlaceholderText("来源、灯位或异常情况");
        target->addItem("选择目标");
        target->addItem("良品  /  无目标","none");
        target->addItem("实物划痕","scratch");
        target->addItem("模拟细线","simulated");
        light->addItem("选择灯位");
        light->addItem("A   白卡柔光","A");
        light->addItem("B   低角度斜射","B");
        light->addItem("C   斜射转 90°","C");
        angle->addItem("选择朝向");
        for(int degrees:{0,30,60,90}) angle->addItem(QString::number(degrees)+"°",degrees);
        repeat->setRange(1,9999);
        for(auto spin:{distance,fov}) {
            spin->setRange(0,99999.99);
            spin->setSpecialValueText("待填写");
            spin->setSuffix(" mm");
        }
        contour->addItems({"选择轮廓状态","完整","不完整"});
        visible->addItems({"选择可见性","可见","不可见"});
        form->addRow("组号",run);
        form->addRow("实物号",part);
        form->addRow("目标",target);
        form->addRow("灯位",light);
        form->addRow("朝向",angle);
        form->addRow("轮次",repeat);
        form->addRow("工作距离",distance);
        form->addRow("水平视野",fov);
        form->addRow("轮廓",contour);
        form->addRow("目标可见",visible);
        form->addRow("备注",notes);
        auto note=new QLabel("同组续拍可填写已有组号。每个朝向重新摆放三次，保存后轮次递增。模拟目标请在备注写明来源。");
        note->setWordWrap(true);
        note->setObjectName("sub");
        form->addRow(note);
        panel->setWidget(card);
        for(auto e:{run,part,notes}) connect(e,&QLineEdit::textChanged,this,[this]{controls();});
        for(auto c:{light,angle,contour,visible,target}) connect(c,&QComboBox::currentTextChanged,this,[this]{controls();});
        for(auto spin:{distance,fov}) connect(spin,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this]{controls();});
    }

public:
    LightingDialog(Station& s,QWidget* parent):QDialog(parent),station(s) {
        setWindowTitle("打光采集与局部对比度");
        resize(QSize(1320,810).boundedTo(screen()->availableGeometry().size()*.93));
        auto layout=new QVBoxLayout(this);
        layout->setContentsMargins(14,14,14,14);
        layout->setSpacing(10);
        auto body=new QHBoxLayout;
        layout->addLayout(body,1);
        auto left=new QVBoxLayout;
        body->addLayout(left,1);
        auto header=new QHBoxLayout;
        title->setObjectName("title");
        title->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        header->addWidget(title,1);
        header->addWidget(freeze);
        left->addLayout(header);
        tools->setDrawBase(false);
        for(auto name:{"端面外轮廓","中心孔","划痕区","邻近平整区"}) tools->addTab(name);
        left->addWidget(tools);
        left->addWidget(image,1);
        guide->setWordWrap(true);
        guide->setObjectName("sub");
        left->addWidget(guide);
        auto actions=new QHBoxLayout;
        auto fit=new QPushButton("适应窗口");
        actions->addWidget(fit);
        actions->addWidget(hideLines);
        actions->addStretch();
        actions->addWidget(undo);
        actions->addWidget(erase);
        left->addLayout(actions);
        buildForm();
        body->addWidget(panel);
        auto footer=new QHBoxLayout;
        layout->addLayout(footer);
        status->setTextFormat(Qt::PlainText);
        status->setTextInteractionFlags(Qt::TextSelectableByMouse);
        status->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        footer->addWidget(status,1);
        auto close=new QPushButton("关闭");
        steps->setToolTip("锁定轮廓完整、目标可见的练习件，填写拍摄条件并圈选全部区域后，逐档记录 30 秒。");
        footer->addWidget(steps);
        footer->addWidget(close);
        submit->setObjectName("primary");
        footer->addWidget(submit);
        for(auto b:{fit,freeze,undo,erase,close,submit,steps}) b->setAutoDefault(false);
        connect(close,&QPushButton::clicked,this,&QDialog::reject);
        connect(fit,&QPushButton::clicked,this,[this]{image->fit();});
        connect(undo,&QPushButton::clicked,this,[this]{image->outlines[image->tool].removeLast();controls();});
        connect(erase,&QPushButton::clicked,this,[this]{
            int i=image->tool;
            if(i<2) image->outlines[i].clear();
            else image->rects[i-2]=QRect();
            controls();
        });
        connect(hideLines,&QCheckBox::toggled,this,[this]{controls();});
        connect(tools,&QTabBar::currentChanged,this,[this]{controls();});
        connect(freeze,&QPushButton::clicked,this,[this]{lockOrRelease();});
        connect(steps,&QPushButton::clicked,this,[this]{
            openLightingSteps(station,frame,metadata(),lockedRecipe,this);
        });
        connect(submit,&QPushButton::clicked,this,[this]{save();});
        image->changed=[this]{controls();};
        auto timer=new QTimer(this);
        connect(timer,&QTimer::timeout,this,[this]{if(!frame) preview(false);});
        timer->start(100);
        message("请锁定真实画面，逐帧圈选区域。打光采集不计产量。");
        preview(false);
        controls();
    }

private:
    void message(const QString& text,bool failed=false) {
        status->setText(text);
        status->setToolTip(text);
        status->setStyleSheet(failed?"color:#ffbe69":"color:#a6d8d4");
    }
    void preview(bool lock) {
        auto v=station.view();
        bool ready=v.cameraOk&&v.preview&&!v.busy&&!v.sampling;
        freeze->setEnabled(ready);
        if(lock&&ready&&captureOnly(station.config())) {
            try {
                devices=station.frameDevices(v.preview);
                lockedRecipe=station.config();
                frame=v.preview;
            } catch(const std::exception& e) {
                message(QString::fromUtf8(e.what()),true);
                return;
            }
        }
        image->display(v.preview.get());
        auto caption=frame?QString("已锁定"):!v.cameraOk?QString("相机离线"):!ready?QString("采集中，请稍候"):QString("实时预览");
        if(v.preview) caption+=QString("    ·    帧 %1     %2 × %3").arg(v.preview->seq)
                                      .arg(v.preview->bgr.cols).arg(v.preview->bgr.rows);
        title->setText(caption);
    }
    void release() {
        frame.reset();
        devices=Json();
        image->reset();
        tools->setCurrentIndex(0);
        hideLines->setChecked(false);
        contour->setCurrentIndex(0);
        visible->setCurrentIndex(0);
        freeze->setText("锁定当前帧");
        preview(false);
        controls();
    }
    void lockOrRelease() {
        if(frame) {
            if((image->has(0)||image->has(1)||image->has(2)||image->has(3))&&
               QMessageBox::question(this,"返回预览","放弃本帧全部选区？",QMessageBox::Yes|QMessageBox::No,
                                     QMessageBox::No)!=QMessageBox::Yes) return;
            release();
            message("已返回预览，请重新摆放工件。");
            return;
        }
        preview(true);
        if(!frame) return;
        freeze->setText("返回预览");
        controls();
    }
    void controls() {
        bool active=frame&&!pending;
        bool reference=target->currentIndex()>=2;
        bool boxes=image->has(2)||image->has(3);
        panel->setEnabled(!pending);
        if(frame) freeze->setEnabled(!pending);
        target->setEnabled(!boxes);
        contour->setEnabled(active);
        visible->setEnabled(active&&reference);
        hideLines->setEnabled(active);
        if(!reference&&tools->currentIndex()>=2) tools->setCurrentIndex(0);
        for(int i:{2,3}) tools->setTabEnabled(i,reference);
        tools->setEnabled(active);
        image->locked=active;
        image->hidden=hideLines->isChecked();
        int tool=image->tool=tools->currentIndex();
        bool editing=active&&!image->hidden;
        image->viewport()->setCursor(editing?Qt::CrossCursor:Qt::ArrowCursor);
        image->viewport()->update();
        undo->setEnabled(editing&&tool<2&&image->has(tool));
        erase->setEnabled(editing&&image->has(tool));
        for(int i=0;i<4;++i) tools->setTabTextColor(i,QColor(colors[i]));
        if(!frame) guide->setText("锁定后分别圈选端面和孔。每张图均需重新选区。");
        else if(image->hidden) guide->setText("标线已隐藏。取消隐藏可继续编辑。");
        else {
            QString tips=tool<2?"左键逐点描边，三点起自动闭合。":"按住左键拖框，两框在端面内且互不重叠。";
            guide->setText(QString("外轮廓 %1 点    ·    孔 %2 点    ·    %3\n%4滚轮缩放，按住右键平移。")
                .arg(image->outlines[0].size()).arg(image->outlines[1].size())
                .arg(reference?QString("已画 %1 / 2 框").arg(int(image->has(2))+int(image->has(3))):"无需对照框")
                .arg(tips));
        }
        bool complete=image->outlines[0].size()>=3&&image->outlines[1].size()>=3;
        if(reference) complete=complete&&image->has(2)&&image->has(3)&&visible->currentIndex()>0;
        submit->setEnabled(active&&complete&&target->currentIndex()>0&&contour->currentIndex()>0&&
            run->hasAcceptableInput()&&!part->text().trimmed().isEmpty()&&light->currentIndex()>0&&
            angle->currentIndex()>0&&distance->value()>0&&fov->value()>0);
        steps->setEnabled(submit->isEnabled()&&reference&&contour->currentIndex()==1&&visible->currentIndex()==1);
    }
    Json metadata() const {
        return {{"run_id",run->text().toStdString()},{"part_id",part->text().trimmed().toStdString()},
            {"target",target->currentData().toString().toStdString()},{"light_id",light->currentData().toString().toStdString()},
            {"angle_deg",angle->currentData().toInt()},{"repeat",repeat->value()},
            {"work_distance_mm",distance->value()},{"fov_mm",fov->value()},
            {"contour_ok",contour->currentIndex()==1},{"notes",notes->text().trimmed().toStdString()},
            {"visible",target->currentIndex()>=2?Json(visible->currentIndex()==1):Json(nullptr)},
            {"outer",polygon(image->outlines[0])},{"hole",polygon(image->outlines[1])},
            {"scratch",box(image->rects[0])},{"adjacent",box(image->rects[1])},{"devices",devices}};
    }
    void save() {
        pending=true;
        controls();
        message("正在保存原图、选区与测量记录…");
        station.lighting(frame,metadata(),[guard=QPointer<LightingDialog>(this)](Json data,std::string error){
            QMetaObject::invokeMethod(qApp,[guard,data=std::move(data),error=std::move(error)]{
                if(!guard) return;
                guard->pending=false;
                if(!error.empty()) {
                    guard->message(QString::fromStdString(error),true);
                    guard->controls();
                    return;
                }
                auto& contrast=data.at("contrast");
                auto saturation=data.at("saturation_ratio").get<double>();
                guard->message(QString("上次保存    过曝 %1%    ·    局部对比度 %2    ·    %3")
                    .arg(saturation*100,0,'f',2)
                    .arg(contrast.is_null()?"—":QString::number(contrast.get<double>(),'f',2))
                    .arg(QString::fromStdString(data.at("path").get<std::string>())));
                guard->run->setReadOnly(true);
                guard->release();
                if(guard->repeat->value()==3) {
                    guard->repeat->setValue(1);
                    guard->angle->setCurrentIndex(0);
                } else guard->repeat->stepUp();
            },Qt::QueuedConnection);
        });
    }
};
}

void openLightingDialog(Station& station,QWidget* parent) {
    if(!captureOnly(station.config())) {
        QMessageBox::information(parent,"打光采集","请先切换到 capture 采集模式。");
        return;
    }
    auto dialog=new LightingDialog(station,parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->open();
}
}
