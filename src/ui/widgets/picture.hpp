#pragma once
#include <QImage>
#include <QLabel>
#include <opencv2/core/mat.hpp>

namespace iv {
QImage heat(const cv::Mat& values);

class Picture final:public QLabel {
public:
    explicit Picture(QString message);
    // 仅同件同坐标系的图层共享缩放和平移。连续预览不保留查看位置。
    void setViewKey(const QString& key);
    void display(QImage img,QString message);
    bool display(const cv::Mat& mat);

    QRectF guide;  // Preview overlay only. The detector and image archive retain unmarked frames.
    int guidePadding=0;

private:
    QImage image;
    cv::Mat source;
    QString empty;
    QString viewKey;
    double zoom=1;
    QPointF offset,last;
    bool dragging=false;

    QRectF target() const;
    void constrain();
    void scaleAt(const QPointF& anchor,double value);
    void wheelEvent(QWheelEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void resizeEvent(QResizeEvent* event) override;
    void paintEvent(QPaintEvent*) override;
};
} // namespace iv
