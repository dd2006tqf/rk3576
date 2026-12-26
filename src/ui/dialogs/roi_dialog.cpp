#include "roi_dialog.hpp"
#include <QtWidgets>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>

namespace iv {
namespace {
class RoiView final : public QWidget {
    QImage image;
    std::optional<QPoint> anchor;

    QRectF picture() const {
        QSizeF size=image.size();
        size.scale(QSizeF(width(),height()),Qt::KeepAspectRatio);
        return {(width()-size.width())/2,(height()-size.height())/2,size.width(),size.height()};
    }
    QPoint pixel(QPointF p) const {
        auto target=picture();
        return {std::clamp(int(std::floor((p.x()-target.x())*image.width()/target.width())),0,image.width()-1),
                std::clamp(int(std::floor((p.y()-target.y())*image.height()/target.height())),0,image.height()-1)};
    }
    void drag(QPointF position) {
        QPoint end=pixel(position);
        auto a=*anchor;
        select({std::min(a.x(),end.x()),std::min(a.y(),end.y()),
                std::abs(a.x()-end.x())+1,std::abs(a.y()-end.y())+1});
    }
    void mousePressEvent(QMouseEvent* event) override {
        if(event->button()==Qt::LeftButton&&picture().contains(event->localPos()))
            anchor=pixel(event->localPos());
    }
    void mouseMoveEvent(QMouseEvent* event) override {
        if(anchor&&(event->buttons()&Qt::LeftButton)) drag(event->localPos());
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        if(anchor&&event->button()==Qt::LeftButton) {
            drag(event->localPos());
            anchor.reset();
        }
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(),QColor("#080f17"));
        auto target=picture();
        p.setRenderHint(QPainter::SmoothPixmapTransform,target.width()<image.width());
        p.drawImage(target,image);
        double scale=target.width()/image.width();
        QRectF box(target.x()+roi.x*scale,target.y()+roi.y*scale,roi.width*scale,roi.height*scale);
        QPainterPath shade;
        shade.addRect(target);
        shade.addRect(box);
        p.fillPath(shade,QColor(3,10,18,158));
        QColor accent("#4ddbc1");
        p.setPen(QPen(QColor("#06181b"),3));
        p.drawRect(box);
        p.setPen(QPen(accent,1.5));
        p.drawRect(box);
        for(auto corner:{box.topLeft(),box.topRight(),box.bottomLeft(),box.bottomRight()})
            p.fillRect(QRectF(corner-QPointF(3,3),QSizeF(6,6)),accent);
    }
public:
    cv::Rect roi;
    std::function<void(cv::Rect)> select;
    explicit RoiView(const cv::Mat& bgr) {
        image=QImage(bgr.data,bgr.cols,bgr.rows,int(bgr.step),QImage::Format_BGR888).copy();
        setMinimumSize(230,180);
        setCursor(Qt::CrossCursor);
    }
};

std::optional<cv::Rect> initial(const Json& area,cv::Size size) {
    if(!area.is_array()||area.size()!=4) return {};
    for(auto& n:area)
        if(!n.is_number_integer()||n<0||n>std::max(size.width,size.height)) return {};
    cv::Rect r(area[0].get<int>(),area[1].get<int>(),area[2].get<int>(),area[3].get<int>());
    if(r.empty()||r.x>size.width-r.width||r.y>size.height-r.height) return {};
    return r;
}
}

std::optional<cv::Rect> chooseRoi(QWidget* parent,const cv::Mat& bgr,const Json& area,bool corrected) {
    if(bgr.empty()||bgr.type()!=CV_8UC3) {
        QMessageBox::warning(parent,"选择检测区","未取得有效的 BGR 单帧。");
        return {};
    }
    cv::Mat gray;
    cv::cvtColor(bgr,gray,cv::COLOR_BGR2GRAY);
    const cv::Rect full(0,0,bgr.cols,bgr.rows);
    auto draft=initial(area,bgr.size());
    QDialog dialog(parent);
    dialog.setWindowTitle("检测区选择");
    dialog.resize(QSize(1240,760).boundedTo(dialog.screen()->availableGeometry().size()*0.92));
    auto layout=new QVBoxLayout(&dialog);
    layout->setContentsMargins(16,14,16,14);
    layout->setSpacing(10);
    auto heading=new QLabel(QString("%1     %2 × %3 px").arg(corrected?"校正图选区":"原图选区   ·   标定后请重新框选")
                            .arg(full.width).arg(full.height));
    heading->setObjectName("title");
    layout->addWidget(heading);
    auto body=new QHBoxLayout;
    layout->addLayout(body,1);
    auto view=new RoiView(bgr);
    body->addWidget(view,1);
    auto panel=new QFrame;
    panel->setObjectName("panel");
    panel->setFixedWidth(280);
    body->addWidget(panel);
    auto side=new QVBoxLayout(panel);
    side->setSpacing(12);
    auto presets=new QHBoxLayout;
    auto whole=new QPushButton("全图"), square=new QPushButton("居中正方形");
    presets->addWidget(whole);
    presets->addWidget(square);
    side->addLayout(presets);
    auto form=new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setSpacing(8);
    side->addLayout(form);
    std::array<QSpinBox*,4> input;
    const char* fields[]={"左侧  X","顶部  Y","宽度  W","高度  H"};
    for(int i=0;i<4;++i) {
        auto edit=input[i]=new QSpinBox;
        edit->setRange(i<2?0:1,(i%2?full.height:full.width)-(i<2?1:0));
        edit->setSuffix(" px");
        edit->setKeyboardTracking(false);
        edit->setStyleSheet("QSpinBox {background:#0c1623;border:1px solid #2a4056;border-radius:6px;padding:5px;}");
        form->addRow(fields[i],edit);
    }
    auto title=new QLabel("选区成像指标");
    title->setObjectName("title");
    side->addWidget(title);
    auto measures=new QLabel;
    measures->setStyleSheet("color:#9ed5df;");
    measures->setMinimumHeight(108);
    side->addWidget(measures);
    auto note=new QLabel("在画面上拖动框选。坐标原点为本帧左上角，指标统计框内全部像素，包含背景。");
    note->setWordWrap(true);
    note->setObjectName("sub");
    side->addWidget(note);
    side->addStretch();

    auto footer=new QHBoxLayout;
    layout->addLayout(footer);
    if(!draft) {
        auto warning=new QLabel("草稿选区无效，已显示全图。请重新框选或确认。");
        warning->setStyleSheet("color:#ffbe69;");
        warning->setWordWrap(true);
        footer->addWidget(warning,1);
    } else footer->addStretch();
    auto cancel=new QPushButton("取消"), accept=new QPushButton("使用此选区");
    accept->setObjectName("primary");
    footer->addWidget(cancel);
    footer->addWidget(accept);
    for(auto b:{whole,square,cancel,accept}) b->setAutoDefault(false);

    QTimer metrics;
    metrics.setSingleShot(true);
    QObject::connect(&metrics,&QTimer::timeout,&dialog,[&]{
        auto crop=gray(view->roi);
        cv::Scalar mean,sd,lapMean,lapSd;
        cv::meanStdDev(crop,mean,sd);
        cv::Mat lap;
        cv::Laplacian(crop,lap,CV_32F,1,1,0,cv::BORDER_DEFAULT|cv::BORDER_ISOLATED);
        cv::meanStdDev(lap,lapMean,lapSd);
        auto pct=100.0/crop.total();
        measures->setText(QString("灰度均值      %1\n标准差         %2\n过曝 ≥ 250    %3%\n暗像素 ≤ 5    %4%\n拉普拉斯方差    %5")
            .arg(mean[0],0,'f',2).arg(sd[0],0,'f',2)
            .arg(cv::countNonZero(crop>=250)*pct,0,'f',2)
            .arg(cv::countNonZero(crop<=5)*pct,0,'f',2).arg(lapSd[0]*lapSd[0],0,'f',2));
    });
    view->select=[&](cv::Rect r){
        r.width=std::min(r.width,full.width-r.x);
        r.height=std::min(r.height,full.height-r.y);
        if(view->roi==r) return;
        view->roi=r;
        accept->setEnabled(r.width>=3 && r.height>=3);
        int values[]={r.x,r.y,r.width,r.height};
        for(int i=0;i<4;++i) {
            QSignalBlocker block(input[i]);
            if(i==2) input[i]->setMaximum(full.width-r.x);
            if(i==3) input[i]->setMaximum(full.height-r.y);
            input[i]->setValue(values[i]);
        }
        view->update();
        measures->setText("正在更新…");
        metrics.start(75);
    };
    for(auto e:input)
        QObject::connect(e,qOverload<int>(&QSpinBox::valueChanged),&dialog,[&]{
            view->select({input[0]->value(),input[1]->value(),input[2]->value(),input[3]->value()});
        });
    QObject::connect(whole,&QPushButton::clicked,&dialog,[&]{view->select(full);});
    QObject::connect(square,&QPushButton::clicked,&dialog,[&]{
        int edge=std::min(full.width,full.height);
        view->select({(full.width-edge)/2,(full.height-edge)/2,edge,edge});
    });
    QObject::connect(cancel,&QPushButton::clicked,&dialog,&QDialog::reject);
    QObject::connect(accept,&QPushButton::clicked,&dialog,&QDialog::accept);
    view->select(draft.value_or(full));
    if(dialog.exec()!=QDialog::Accepted) return {};
    return view->roi;
}
}
