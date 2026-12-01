//kindell

#pragma once
#include <atomic>
#include <chrono>
#include <list>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace vertex {

struct Config {
    std::string project_id;
    std::string location = "us-central1";
    std::string model = "gemini-2.5-flash";
    bool mock_mode = true;
    int mock_min_ms = 120;
    int mock_max_ms = 300;
    long connect_timeout_sec = 5;
    long total_timeout_sec = 15;
    size_t max_context_chars = 4000;
    size_t max_output_chars = 1500;
};

// Reader-writer lock (std::shared_mutex) token manager
class TokenManager {
public:
    explicit TokenManager(bool mock_mode);
    ~TokenManager();
    std::string get_token() const;
    void refresh_now();
private:
    void refresher_loop();
    std::string fetch_gcloud_token();
    bool mock_mode_;
    std::atomic<bool> stop_{false};
    mutable std::shared_mutex rw_mutex_;
    std::string token_;
    std::thread refresher_;
};

// Global token bucket for outbound Vertex AI calls
class GlobalLimiter {
public:
    GlobalLimiter(double rate, double burst);
    bool allow();
private:
    double rate_, burst_, tokens_;
    std::chrono::steady_clock::time_point updated_;
    std::mutex mutex_;
};

struct CacheStats {
    uint64_t hits = 0, misses = 0, evictions = 0;
    double latency_saved_ms = 0.0;
};

// LRU + TTL Response Cache keyed by hash(normalized prompt + group_id)
class ResponseCache {
public:
    ResponseCache(size_t cap, std::chrono::seconds ttl);
    std::optional<std::string> get(const std::string& key);
    void put(const std::string& key, const std::string& val, double api_ms);
    CacheStats stats() const;
private:
    struct Entry {
        std::string key, val;
        double api_ms;
        std::chrono::steady_clock::time_point inserted;
    };
    size_t cap_;
    std::chrono::seconds ttl_;
    std::list<Entry> lru_;
    std::unordered_map<std::string, std::list<Entry>::iterator> map_;
    mutable std::mutex mutex_;
    CacheStats stats_;
};

class Client {
public:
    explicit Client(Config cfg);
    ~Client();

    std::string ask_bot(int group_id, const std::string& prompt, bool has_read_perm);
    std::string summarize(int group_id, const std::vector<std::string>& history, bool has_read_perm);

    void set_injected_delay_ms(int ms) { injected_delay_ms_.store(ms); }
    CacheStats cache_stats() const { return cache_.stats(); }
    uint64_t retry_count() const { return retries_.load(); }
    uint64_t error_count() const { return errors_.load(); }

private:
    std::string call_api(const std::string& sys_prompt, const std::string& user_payload);
    static std::string make_key(int group_id, const std::string& prompt);
    static std::string sanitize_output(const std::string& raw, size_t max_chars);

    Config cfg_;
    TokenManager tokens_;
    GlobalLimiter limiter_;
    ResponseCache cache_;
    std::atomic<int> injected_delay_ms_{0};
    std::atomic<uint64_t> retries_{0};
    std::atomic<uint64_t> errors_{0};
};

} // namespace vertex