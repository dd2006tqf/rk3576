#include "inspection/station_impl.hpp"

namespace iv {
void Station::Impl::exportOne(Reply reply,std::function<Json(Store&)> fn) {
    if(exporting.exchange(true)) {reply({},"已有导出任务，请稍后重试");return;}
    request(false,[this,reply=std::move(reply)](Json data,std::string failure) {
        exporting=false;
        if(failure.empty()) {
            Guard l(mu);
            event("EXPORTED",data.dump());
        }
        reply(std::move(data),std::move(failure));
    },std::move(fn));
}

void Station::cancelExportDialog() {
    Impl::Guard lock(impl_->mu);
    impl_->exports.cancel();
}
void Station::exportCsv(Filter f,fs::path path,Reply reply,Report type) {
    auto key="csv-"+std::to_string(int(type));
    impl_->exportOne(impl_->track(impl_->exports,key,std::move(reply)),[p=impl_.get(),f,path,type](Store& db){
        if(type==Report::Capture) return p->capture.exportFrames(p->runId,path);
        return db.exportCsv(f,path,type);
    });
}
} // namespace iv
