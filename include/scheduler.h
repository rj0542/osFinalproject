// Kindell

#pragma once
#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace scheduler {

enum class TaskType { Login, Join, Send, List, AskBot, Summarize };
enum class Status { Accepted, Busy };

struct Task {
    TaskType type;
    std::string user_id;
    std::chrono::steady_clock::time_point enqueue_time;
    uint32_t estimated_cost = 10; // Lower = shorter job for Q0 SJF
    bool rate_limited = false;
    std::function<void()> fn;
};

struct Metric {
    TaskType type;
    double wait_ms;
    double service_ms;
};

class Scheduler {
public:
    Scheduler(size_t q0_threads = 4, size_t q1_threads = 2,
              size_t q1_max = 16, std::chrono::milliseconds aging_ms = std::chrono::milliseconds(500))
        : q1_max_(q1_max), aging_ms_(aging_ms) {
        for (size_t i = 0; i < q0_threads; ++i)
            q0_workers_.emplace_back(&Scheduler::q0_loop, this);
        for (size_t i = 0; i < q1_threads; ++i)
            q1_workers_.emplace_back(&Scheduler::q1_loop, this);
    }

    ~Scheduler() { stop(); }

    Status submit(Task task) {
        task.enqueue_time = std::chrono::steady_clock::now();
        bool is_llm = (task.type == TaskType::AskBot || task.type == TaskType::Summarize);

        // Slow LLM tasks and rate-limited users go to bounded Q1
        if (is_llm || task.rate_limited) {
            std::lock_guard<std::mutex> lock(q1_mutex_);
            if (q1_.size() >= q1_max_) return Status::Busy; // Backpressure
            q1_.push_back(std::move(task));
            q1_cv_.notify_one();
            return Status::Accepted;
        }

        // Fast chat tasks go to high-priority Q0
        {
            std::lock_guard<std::mutex> lock(q0_mutex_);
            q0_.push_back(std::move(task));
        }
        q0_cv_.notify_one();
        return Status::Accepted;
    }

    void stop() {
        if (stopped_.exchange(true)) return;
        q0_cv_.notify_all();
        q1_cv_.notify_all();
        for (auto& t : q0_workers_) if (t.joinable()) t.join();
        for (auto& t : q1_workers_) if (t.joinable()) t.join();
    }

    std::vector<Metric> metrics() const {
        std::lock_guard<std::mutex> lock(metrics_mutex_);
        return metrics_;
    }

private:
    void record(TaskType type,
                std::chrono::steady_clock::time_point enq,
                std::chrono::steady_clock::time_point start,
                std::chrono::steady_clock::time_point end) {
        double w = std::chrono::duration<double, std::milli>(start - enq).count();
        double s = std::chrono::duration<double, std::milli>(end - start).count();
        std::lock_guard<std::mutex> lock(metrics_mutex_);
        metrics_.push_back({type, w, s});
    }

    void q0_loop() {
        while (true) {
            Task task;
            {
                std::unique_lock<std::mutex> lock(q0_mutex_);
                q0_cv_.wait(lock, [&] { return stopped_ || !q0_.empty(); });
                if (stopped_ && q0_.empty()) return;

                // SJF with Aging to prevent starvation
                auto now = std::chrono::steady_clock::now();
                size_t best = 0;
                uint32_t best_cost = UINT32_MAX;
                for (size_t i = 0; i < q0_.size(); ++i) {
                    auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(now - q0_[i].enqueue_time);
                    uint32_t cost = (waited >= aging_ms_) ? 0 : q0_[i].estimated_cost;
                    if (cost < best_cost) { best_cost = cost; best = i; }
                }
                task = std::move(q0_[best]);
                q0_.erase(q0_.begin() + static_cast<ptrdiff_t>(best));
            }
            auto t0 = std::chrono::steady_clock::now();
            task.fn();
            auto t1 = std::chrono::steady_clock::now();
            record(task.type, task.enqueue_time, t0, t1);
        }
    }

    void q1_loop() {
        while (true) {
            Task task;
            {
                std::unique_lock<std::mutex> lock(q1_mutex_);
                q1_cv_.wait(lock, [&] { return stopped_ || !q1_.empty(); });
                if (stopped_ && q1_.empty()) return;
                task = std::move(q1_.front());
                q1_.pop_front();
            }
            auto t0 = std::chrono::steady_clock::now();
            task.fn();
            auto t1 = std::chrono::steady_clock::now();
            record(task.type, task.enqueue_time, t0, t1);
        }
    }

    std::atomic<bool> stopped_{false};
    size_t q1_max_;
    std::chrono::milliseconds aging_ms_;

    std::vector<Task> q0_;
    std::mutex q0_mutex_;
    std::condition_variable q0_cv_;
    std::vector<std::thread> q0_workers_;

    std::deque<Task> q1_;
    std::mutex q1_mutex_;
    std::condition_variable q1_cv_;
    std::vector<std::thread> q1_workers_;

    mutable std::mutex metrics_mutex_;
    std::vector<Metric> metrics_;
};

} 