// Kindell

#pragma once
#include <chrono>
#include <cstdint>
#include <fstream>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <sys/stat.h>
#include <unordered_map>
#include <vector>

namespace cache {

// Fixed-size circular buffer for per-group chat history
class CircularHistory {
public:
    explicit CircularHistory(size_t cap = 50) : buf_(cap), cap_(cap) {}

    void push(const std::string& msg) {
        buf_[head_] = msg;
        head_ = (head_ + 1) % cap_;
        if (count_ < cap_) ++count_;
    }

    std::vector<std::string> all() const {
        std::vector<std::string> out;
        out.reserve(count_);
        size_t start = (count_ == cap_) ? head_ : 0;
        for (size_t i = 0; i < count_; ++i)
            out.push_back(buf_[(start + i) % cap_]);
        return out;
    }

private:
    std::vector<std::string> buf_;
    size_t cap_, head_ = 0, count_ = 0;
};

struct Stats {
    uint64_t hits = 0, misses = 0, evictions = 0;
};

// Thread-safe LRU + TTL cache using std::unique_ptr (zero leaks under ASan)
// Lock ordering rule: session -> group table -> individual group -> cache
class HistoryCache {
public:
    using Clock = std::chrono::steady_clock;

    HistoryCache(size_t capacity = 32, std::chrono::seconds ttl = std::chrono::seconds(60))
        : capacity_(capacity), ttl_(ttl) {}

    std::optional<std::vector<std::string>> get(int group_id) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = map_.find(group_id);
        if (it == map_.end()) { ++stats_.misses; return std::nullopt; }

        if (Clock::now() - it->second->inserted > ttl_) {
            lru_.erase(it->second);
            map_.erase(it);
            ++stats_.evictions;
            ++stats_.misses;
            return std::nullopt;
        }
        lru_.splice(lru_.begin(), lru_, it->second);
        ++stats_.hits;
        return *(it->second->messages);
    }

    void put(int group_id, std::vector<std::string> msgs) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto now = Clock::now();
        auto it = map_.find(group_id);
        if (it != map_.end()) {
            it->second->messages = std::make_unique<std::vector<std::string>>(std::move(msgs));
            it->second->inserted = now;
            lru_.splice(lru_.begin(), lru_, it->second);
            return;
        }
        if (lru_.size() >= capacity_) {
            map_.erase(lru_.back().group_id);
            lru_.pop_back();
            ++stats_.evictions;
        }
        lru_.push_front(Entry{group_id, std::make_unique<std::vector<std::string>>(std::move(msgs)), now});
        map_[group_id] = lru_.begin();
    }

    void invalidate(int group_id) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = map_.find(group_id);
        if (it != map_.end()) { lru_.erase(it->second); map_.erase(it); }
    }

    Stats stats() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return stats_;
    }

private:
    struct Entry {
        int group_id;
        std::unique_ptr<std::vector<std::string>> messages;
        Clock::time_point inserted;
    };
    size_t capacity_;
    std::chrono::seconds ttl_;
    std::list<Entry> lru_;
    std::unordered_map<int, std::list<Entry>::iterator> map_;
    mutable std::mutex mutex_;
    Stats stats_;
};

// Persistence with restrictive 0600 file permissions
inline bool save_to_disk(const std::string& path,
                         const std::unordered_map<int, CircularHistory>& groups) {
    umask(0077);
    std::ofstream out(path, std::ios::trunc);
    if (!out) return false;
    chmod(path.c_str(), 0600);
    for (const auto& [gid, hist] : groups) {
        for (std::string msg : hist.all()) {
            for (char& c : msg) if (c == '\n' || c == '\r') c = ' ';
            out << gid << '\t' << msg << '\n';
        }
    }
    return out.good();
}

inline bool load_from_disk(const std::string& path,
                           std::unordered_map<int, CircularHistory>& groups) {
    std::ifstream in(path);
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        try {
            int gid = std::stoi(line.substr(0, tab));
            groups[gid].push(line.substr(tab + 1));
        } catch (...) {}
    }
    return true;
}

} 