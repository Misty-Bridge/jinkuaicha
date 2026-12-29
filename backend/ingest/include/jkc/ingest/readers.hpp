#pragma once
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace jkc::ingest {
// One bounded set of readers per foreground job. A completed wave has no
// detached work or queued requests. Each reader reuses its own TLS connection
// until the job returns, including when the caller aborts after a DB error.
class Readers final {
    using Read=std::function<void(std::size_t)>;
    std::mutex mutex_;
    std::condition_variable begin_,end_;
    std::vector<std::jthread> threads_;
    std::size_t epoch_=0,unfinished_=0;
    Read operation_;
    std::exception_ptr failure_;
    bool closed_=false;
    void reader(std::size_t index) {
        std::size_t last=0;
        std::unique_lock lock(mutex_);
        for (;;) {
            begin_.wait(lock,[&]{return closed_ || last!=epoch_;});
            if (closed_) return;
            last=epoch_;
            lock.unlock();
            std::exception_ptr error;
            try {operation_(index);}
            catch(...) {error=std::current_exception();}
            lock.lock();
            if (error && !failure_) failure_=error;
            if (--unfinished_==0) end_.notify_one();
        }
    }
    void close() {
        {std::lock_guard lock(mutex_);closed_=true;}
        begin_.notify_all();
        threads_.clear();
    }
public:
    explicit Readers(std::size_t n) {
        if (n>10) throw std::invalid_argument("reader_limit");
        try {
            threads_.reserve(n);
            for (std::size_t i=0;i<n;++i) threads_.emplace_back([this,i]{reader(i);});
        } catch (...) {close();throw;}
    }
    Readers(const Readers&)=delete;
    Readers& operator=(const Readers&)=delete;
    ~Readers() {close();}
    void run(Read task) {
        if (threads_.empty()) return;
        std::unique_lock lock(mutex_);
        if (unfinished_!=0) throw std::logic_error("reader_busy");
        operation_=std::move(task);
        failure_=nullptr;
        unfinished_=threads_.size();
        ++epoch_;
        begin_.notify_all();
        end_.wait(lock,[&]{return unfinished_==0;});
        operation_={};
        if (failure_) std::rethrow_exception(failure_);
    }
};
} // namespace jkc::ingest
