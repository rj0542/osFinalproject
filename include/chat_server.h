#pragma once
#include "thread_pool.h"
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

struct ClientSession {
    int fd = -1;
    int id = 0;
    int group = -1;
    bool processing = false;
    std::deque<std::string> commands;
    std::string input, output;
};

struct ChatGroup {
    std::string name;
    std::unordered_set<int> members;
    std::deque<std::string> history;
};

class ChatServer {
public:
    explicit ChatServer(int port, size_t workers = 4);
    ~ChatServer();
    bool start();
    void run();
    void stop();
private:
    int port_, listener_ = -1;
    std::atomic<bool> running_{false};
    int next_user_ = 1, next_group_ = 1;
    std::mutex clients_mutex_;
    std::unordered_map<int, std::shared_ptr<ClientSession>> clients_;
    std::shared_mutex groups_mutex_;
    std::unordered_map<int, ChatGroup> groups_;
    ThreadPool workers_; // destroyed first: workers finish before maps/mutexes

    void accept_clients();
    void read_client(int fd);
    void flush_client(int fd);
    void disconnect_client(int fd);
    void dispatch(int fd, const std::string& command);
    void execute(int user_id, const std::string& command);
    void reply(int user_id, const std::string& message);
    void broadcast(int group_id, const std::string& message);
};
