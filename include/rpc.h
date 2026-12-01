#pragma once
#include "protocol.h"
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace rpc {
enum Procedure : uint16_t { Login=1, ListGroups=2, CreateGroup=3, JoinGroup=4,
                            SendMessage=5, LeaveGroup=6, AskBot=7 };
struct Result { bool ok; std::string text; };

// Session-oriented application dispatcher. Cache key is (session, request id).
class Dispatcher {
public:
    protocol::Frame handle(uint64_t session, const protocol::Frame& request);
    int execution_count(uint64_t session, uint32_t request_id) const;
private:
    struct Group { std::string name; std::unordered_set<uint64_t> members; std::deque<std::string> history; };
    struct CacheValue { protocol::Frame response; uint16_t proc_id; std::vector<uint8_t> payload; };
    mutable std::mutex mutex_;
    int next_group_ = 1;
    std::unordered_map<int, Group> groups_;
    std::unordered_map<uint64_t, std::string> names_;
    std::unordered_map<uint64_t, int> current_group_;
    std::unordered_map<uint64_t, std::unordered_map<uint32_t, CacheValue>> cache_;
    std::unordered_map<uint64_t, std::deque<uint32_t>> cache_order_;
    std::unordered_map<uint64_t, std::unordered_map<uint32_t,int>> executions_;
};

// TCP RPC client. Retries resend the SAME request ID.
class Client {
public:
    Client(const std::string& host="127.0.0.1", uint16_t port=9091);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    Result call(uint16_t proc, const std::string& data,
                int attempts=3, int timeout_ms=500);
    Result login(const std::string& user) { return call(Login,user); }
    Result list_groups() { return call(ListGroups,""); }
    Result create_group(const std::string& name) { return call(CreateGroup,name); }
    Result join_group(int group) { return call(JoinGroup,std::to_string(group)); }
    Result send_message(const std::string& msg) { return call(SendMessage,msg); }
    Result leave_group() { return call(LeaveGroup,""); }
    Result ask_bot(const std::string& question) { return call(AskBot,question); }
private:
    std::string host_;
    uint16_t port_;
    int fd_=-1;
    uint32_t next_id_=1;
    protocol::FrameDecoder decoder_;
    bool connect_server(int timeout_ms);
    void close_connection();
};

// Serve one TCP connection until EOF. Deliberately separate from text chat port 9090.
void serve_connection(int fd, uint64_t session, Dispatcher& dispatcher);
} // namespace rpc
