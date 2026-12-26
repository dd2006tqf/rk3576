#include "ui/widgets/picture.hpp"
#include "ui/widgets/theme.hpp"
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <utility>

namespace iv {
QImage heat(const cv::Mat& values) {
    cv::Mat scaled,bgr;
    cv::normalize(values,scaled,0,255,cv::NORM_MINMAX,CV_8U);
    cv::applyColorMap(scaled,bgr,cv::COLORMAP_TURBO);
    return QImage(bgr.data,bgr.cols,bgr.rows,int(bgr.step),QImage::Format_BGR888).copy();
}

Picture::Picture(QString message):empty(message) {
    setMinimumSize(120,110);
    setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
}

void Picture::setViewKey(const QString& key) {
    if(viewKey==key) return;
    viewKey=key;
    zoom=1;
    offset={};
    dragging=false;
    unsetCursor();
    setToolTip(key.isEmpty()?QString():QString("滚轮缩放，按住左键平移，双击放大或恢复全图"));
    update();
}

void Picture::display(QImage img,QString message) {
    image=std::move(img);
    empty=message;
    update();
}

bool Picture::display(const cv::Mat& mat) {
    if(mat.data==source.data) return false;
    source=mat;
    if(mat.empty()) image=QImage();
    else if(mat.type()==CV_32FC1) image=heat(mat);
    else image=QImage(mat.data,mat.cols,mat.rows,int(mat.step),QImage::Format_BGR888).copy();
    update();
    return true;
}

QRectF Picture::target() const {
    auto extent=QSizeF(image.size()).scaled(QSizeF(size()),Qt::KeepAspectRatio)*zoom;
    return QRectF(QPointF((width()-extent.width())/2,(height()-extent.height())/2)+offset,extent);
}

void Picture::constrain() {
    auto area=target();
    auto limitX=std::max(0.,(area.width()-width())/2);
    auto limitY=std::max(0.,(area.height()-height())/2);
    offset.setX(std::clamp(offset.x(),-limitX,limitX));
    offset.setY(std::clamp(offset.y(),-limitY,limitY));
    if(zoom<=1) unsetCursor();
    else setCursor(dragging?Qt::ClosedHandCursor:Qt::OpenHandCursor);
    update();
}

void Picture::scaleAt(const QPointF& anchor,double value) {
    auto next=std::clamp(value,1.,32.);
    auto delta=anchor-QPointF(width()/2.,height()/2.);
    offset=delta-(delta-offset)*(next/zoom);
    zoom=next;
    constrain();
}

void Picture::wheelEvent(QWheelEvent* e) {
    if(viewKey.isEmpty() || image.isNull()) {e->ignore();return;}
    scaleAt(e->position(),zoom*std::pow(1.25,e->angleDelta().y()/120.));
    e->accept();
}

void Picture::mouseDoubleClickEvent(QMouseEvent* e) {
    if(viewKey.isEmpty() || image.isNull() || e->button()!=Qt::LeftButton || target().width()<=0) return;
    scaleAt(e->localPos(),zoom>1?1.:std::max(2.,image.width()/target().width()));
}

void Picture::mousePressEvent(QMouseEvent* e) {
    if(zoom<=1 || image.isNull() || e->button()!=Qt::LeftButton) return;
    last=e->localPos();
    dragging=true;
    setCursor(Qt::ClosedHandCursor);
}

void Picture::mouseMoveEvent(QMouseEvent* e) {
    if(!dragging || image.isNull() || !(e->buttons()&Qt::LeftButton)) return;
    offset+=e->localPos()-last;
    last=e->localPos();
    constrain();
}

void Picture::mouseReleaseEvent(QMouseEvent*) {
    dragging=false;
    if(!image.isNull()) constrain();
}

void Picture::resizeEvent(QResizeEvent* event) {
    QLabel::resizeEvent(event);
    if(!image.isNull() && zoom>1) constrain();
}

void Picture::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(),QColor("#080f17"));
    if(image.isNull()) {
        p.setPen(QColor("#162431"));
        for(int x=width()/2%28;x<width();x+=28)
            for(int y=height()/2%28;y<height();y+=28) p.drawPoint(x,y);
        symbol(0,QColor("#46647d")).paint(&p,width()/2-19,height()/2-35,38,38);
        p.setPen(QColor(dim));
        p.drawText(rect().adjusted(0,54,0,0),Qt::AlignCenter,empty);
        return;
    }
    auto view=target();
    p.setRenderHint(QPainter::SmoothPixmapTransform,view.width()<image.width());
    p.drawImage(view,image);
    if(!guide.isEmpty()) {
        const double sx=view.width()/image.width(),sy=view.height()/image.height();
        const QRectF box(view.left()+guide.x()*sx,view.top()+guide.y()*sy,
                         guide.width()*sx,guide.height()*sy);
        if(guidePadding>0) {
            const auto dx=guidePadding*sx,dy=guidePadding*sy;
            p.setPen(QPen(QColor(amber),2,Qt::DashLine));
            p.drawRect(box.adjusted(-dx,-dy,dx,dy));
        }
        const auto c=box.center();
        for(const auto& pen:{QPen(QColor(0,26,36,200),3.5),QPen(QColor("#50ffe2"),1.6)}) {
            p.setPen(pen);
            p.drawRect(box);
            p.drawLine(c-QPointF(6,0),c+QPointF(6,0));
            p.drawLine(c-QPointF(0,6),c+QPointF(0,6));
        }
    }
    if(zoom>1) {
        p.fillRect(QRect(8,8,112,24),QColor(8,15,23,210));
        p.setPen(QColor("#ebf6ff"));
        p.drawText(QRect(8,8,112,24),Qt::AlignCenter,
                   QString("原尺寸 %1%").arg(qRound(100*view.width()/image.width())));
    }
}
} // namespace iv
