#include "inspection/station_impl.hpp"

namespace iv {
Reply Station::Impl::track(RequestActivity& activity,std::string key,Reply reply) {
    Guard lock(mu);
    activity.begin(key);
    return [this,&activity,key=std::move(key),reply=std::move(reply)](Json out,std::string error){
        {
            Guard lock(mu);
            activity.finish(key,error.empty());
            if(!error.empty()) event(activity.failureEvent,error,false,{{"request",key}});
        }
        reply(std::move(out),std::move(error));
    };
}

void Station::Impl::request(bool write,Reply reply,std::function<Json(Store&)> fn) {
    try {
        Json config;
        if(!write) {Guard l(mu);config=cfg;}
        auto& queue=write?writer:reader;
        queue.submit([this,config=std::move(config),write,reply,fn=std::move(fn)]{
            Json output;
            std::string error;
            try {
                if(write) output=fn(*store);
                else {
                    Store readOnly(config,true);
                    output=fn(readOnly);
                }
            } catch(const std::exception& e) {error=e.what();}
            reply(std::move(output),std::move(error));
        },8);
    } catch(const std::exception& e) {reply({},e.what());}
}

void Station::history(Filter f,Reply reply) {
    impl_->request(false,std::move(reply),[f](Store& db){return db.history(f);});
}
void Station::detail(std::string id,Reply reply) {
    impl_->request(false,std::move(reply),[id](Store& db){return db.detail(id);});
}
void Station::linkVideo(std::string id,std::string reference,Reply reply) {
    impl_->request(true,std::move(reply),[id,reference](Store& db){
        db.log({{"device","station"},{"code","VIDEO_LINKED"},{"inspection_id",id},{"video_ref",reference}});
        return Json::object();
    });
}
void Station::review(std::string id,int64_t prior,std::string reviewer,std::string decision,
                     std::string reason,Reply reply) {
    impl_->request(true,impl_->track(impl_->reviews,id,std::move(reply)),[=](Store& db){
        if(reviewer.find_first_not_of(" \n\r\t")==std::string::npos ||
           reason.find_first_not_of(" \n\r\t")==std::string::npos ||
           (decision!="OK" && decision!="NG" && decision!="REVIEW"))
            throw std::invalid_argument("请填写复核人、有效判定和复核原因");
        db.review(id,prior,reviewer,decision,reason);
        return db.detail(id);
    });
}
void Station::statistics(Filter f,Reply reply) {
    impl_->request(false,std::move(reply),[f](Store& db){return db.statistics(f);});
}
void Station::events(Reply reply) {
    impl_->request(false,std::move(reply),[](Store& db){return db.events();});
}
void Station::discardReviewDraft() {
    Impl::Guard lock(impl_->mu);
    impl_->reviews.cancel();
}
} // namespace iv
