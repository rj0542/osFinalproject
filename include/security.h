#pragma once
#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace security {
constexpr uint32_t READ=1, WRITE=2, INVITE=4, KICK=8, ADMIN=16;
using Key=std::array<unsigned char,32>;

bool initialize();
std::string password_hash(const std::string& password);
bool password_verify(const std::string& encoded, const std::string& password);
std::string random_token();
Key random_key();
std::array<unsigned char,32> sign(const Key& key, const std::vector<uint8_t>& content, uint32_t sequence);
bool verify_mac(const Key& key, const std::vector<uint8_t>& content, uint32_t sequence, const std::array<unsigned char,32>& mac);

class ReplayGuard {
    uint32_t last_ = 0;
public:
    bool accept(uint32_t sequence) { if(sequence==0 || sequence<=last_) return false; last_=sequence; return true; }
};

class RateLimiter {
    struct Slot { double tokens=5; std::chrono::steady_clock::time_point updated=std::chrono::steady_clock::now(); };
    std::mutex mutex_;
    std::unordered_map<std::string,Slot> slots_;
public:
    bool allow(const std::string& identity, double rate_per_sec=1.0, double burst=5.0);
};

class AuthStore {
    struct User { std::string hash; };
    struct Session { std::string username; std::chrono::steady_clock::time_point expires; };
    std::mutex mutex_;
    std::unordered_map<std::string,User> users_;
    std::unordered_map<std::string,Session> sessions_;
    std::unordered_map<std::string,std::unordered_map<int,uint32_t>> permissions_;
    RateLimiter limiter_;
public:
    bool register_user(const std::string& name,const std::string& password);
    std::string login(const std::string& name,const std::string& password);
    bool valid(const std::string& token);
    void grant(const std::string& name,int group,uint32_t mask);
    bool authorize(const std::string& token,int group,uint32_t required);
};
} // namespace security
