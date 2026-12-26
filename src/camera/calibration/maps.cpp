#include "camera/calibration/maps.hpp"

namespace iv {
// Both maps are destination -> source. The board runtime needs only imgproc.
// The calibration tool uses the same K before and after correction (no crop).
void cameraMaps(const Json& c, cv::Size size, cv::Mat& rectify, cv::Mat* distort) {
    using Point=cv::Point2d;
    if (c.at("width")!=size.width || c.at("height")!=size.height)
        throw std::runtime_error("Camera resolution differs from calibration");
    const auto k=c.at("K").get<std::vector<double>>();
    const auto d=c.at("D").get<std::vector<double>>();
    if (k.size()!=9 || d.size()!=5 || !(k[0]>0 && k[4]>0) || k[1]!=0 || k[3]!=0 ||
        k[6]!=0 || k[7]!=0 || k[8]!=1)
        throw std::runtime_error("Expected a pinhole camera and five distortion coefficients");
    rectify.create(size,CV_32FC2);
    if(distort) distort->create(size,CV_32FC2);
    auto forward=[&](Point p) {
        double r2=p.dot(p), xy=p.x*p.y;
        double radial=1+r2*(d[0]+r2*(d[1]+r2*d[4]));
        return Point(p.x*radial+2*d[2]*xy+d[3]*(r2+2*p.x*p.x),
                     p.y*radial+2*d[3]*xy+d[2]*(r2+2*p.y*p.y));
    };
    auto pixel=[&](Point p) {
        return cv::Vec2f(static_cast<float>(p.x*k[0]+k[2]),static_cast<float>(p.y*k[4]+k[5]));
    };
    cv::parallel_for_(cv::Range(0,size.height),[&](const cv::Range& rows){
        for (int y=rows.start;y<rows.end;++y) {
            auto dst=rectify.ptr<cv::Vec2f>(y), inv=distort?distort->ptr<cv::Vec2f>(y):nullptr;
            for (int x=0;x<size.width;++x) {
                Point p((x-k[2])/k[0],(y-k[5])/k[4]);
                dst[x]=pixel(forward(p));
                if(!inv) continue;
                Point u=p;
                for (int i=0;i<15;++i) {
                    Point err=p-forward(u);
                    if (err.dot(err)<1e-16) break;
                    u+=err;
                }
                Point error=forward(u)-p;
                inv[x]=error.dot(error)<1e-10 ? pixel(u) : cv::Vec2f(-1,-1);
            }
        }
    });
    if (!cv::checkRange(rectify) || (distort && !cv::checkRange(*distort)))
        throw std::runtime_error("Unusable calibration coefficients");
}
} // namespace iv
