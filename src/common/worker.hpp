#pragma once
#include <condition_variable>
#include <algorithm>
#include <cstdint>
#include <deque>
#include <future>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace iv {
// 单线程串行执行，终止前排空任务。预览帧不进此队列。
class Worker {
    std::mutex mu;
    std::condition_variable wake;
    std::deque<std::function<void()>> jobs;
    bool done=false,running=false;
    size_t peak=0;
    uint64_t completed=0,rejected=0;
    std::thread thread;
    void run() {
        for(;;) {
            std::unique_lock<std::mutex> lock(mu);
            wake.wait(lock,[&]{return done || !jobs.empty();});
            if(jobs.empty()) return;
            auto job=std::move(jobs.front());
            jobs.pop_front();
            running=true;
            lock.unlock();
            job();
            lock.lock();
            running=false;
            ++completed;
        }
    }
public:
    struct Snapshot { size_t waiting,peak; bool running; uint64_t completed,rejected; };
    Snapshot snapshot() {
        std::lock_guard<std::mutex> lock(mu);
        return {jobs.size(),peak,running,completed,rejected};
    }
    Worker():thread([this]{run();}) {}
    ~Worker() { stop(); }
    void stop() {
        {std::lock_guard<std::mutex> lock(mu);done=true;}
        wake.notify_one();
        if(thread.joinable()) thread.join();
    }
    template<class F> auto submit(F work,size_t limit=32) {
        using Task=std::packaged_task<decltype(work())()>;
        auto t=std::make_shared<Task>(std::move(work));
        auto result=t->get_future();
        {
            std::lock_guard<std::mutex> lock(mu);
            if(done || jobs.size()>=limit) {
                ++rejected;
                throw std::runtime_error("请求过多，请稍后重试");
            }
            jobs.emplace_back([t]{(*t)();});
            peak=std::max(peak,jobs.size());
        }
        wake.notify_one();
        return result;
    }
};
}
