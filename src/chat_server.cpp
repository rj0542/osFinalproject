#include "chat_server.h"
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>
#include <stdexcept>

namespace {
volatile std::sig_atomic_t interrupted = 0;
void on_interrupt(int) { interrupted = 1; }
void nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        throw std::runtime_error("fcntl failed");
}
}

ChatServer::ChatServer(int port, size_t workers) : port_(port), workers_(workers) {}
ChatServer::~ChatServer() { stop(); }

bool ChatServer::start() {
    if (running_) return true;
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT, on_interrupt);
    interrupted = 0;
    listener_ = socket(AF_INET, SOCK_STREAM, 0);
    if (listener_ < 0) return false;
    int yes = 1;
    setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port_));
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(listener_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
        listen(listener_, 32) < 0) {
        perror("bind/listen"); stop(); return false;
    }
    try { nonblocking(listener_); }
    catch (...) { stop(); return false; }
    running_ = true;
    std::cout << "Chat server started on port " << port_ << "\n";
    return true;
}

void ChatServer::stop() {
    running_ = false;
    if (listener_ >= 0) { close(listener_); listener_ = -1; }
    std::lock_guard<std::mutex> lock(clients_mutex_);
    for (auto& [fd, session] : clients_) close(fd);
    clients_.clear();
}

void ChatServer::run() {
    if (!running_) return;
    while (running_ && !interrupted) {
        std::vector<pollfd> fds{{listener_, POLLIN, 0}};
        {
            std::lock_guard<std::mutex> lock(clients_mutex_);
            for (const auto& [fd, s] : clients_)
                fds.push_back({fd, static_cast<short>(POLLIN | (s->output.empty() ? 0 : POLLOUT)), 0});
        }
        int n = poll(fds.data(), fds.size(), 100);
        if (n < 0) { if (errno == EINTR) continue; perror("poll"); break; }
        if (n == 0) continue;
        if (fds[0].revents & POLLIN) accept_clients();
        for (size_t i = 1; i < fds.size(); ++i) {
            int fd = fds[i].fd;
            short events = fds[i].revents;
            if (events & (POLLERR | POLLNVAL | POLLHUP)) {
                disconnect_client(fd); continue;
            }
            if (events & POLLIN) read_client(fd);
            if (events & POLLOUT) flush_client(fd);
        }
    }
    stop();
}

void ChatServer::accept_clients() {
    while (true) {
        int fd = accept(listener_, nullptr, nullptr);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            if (errno == EINTR) continue;
            perror("accept"); return;
        }
        try { nonblocking(fd); }
        catch (...) { close(fd); continue; }
        auto s = std::make_shared<ClientSession>();
        s->fd = fd;
        s->id = next_user_++;
        s->output = "Welcome User" + std::to_string(s->id) + "! Type /help.\n";
        {
            std::lock_guard<std::mutex> lock(clients_mutex_);
            clients_[fd] = s;
        }
        std::cout << "User" << s->id << " connected\n";
    }
}

void ChatServer::read_client(int fd) {
    char data[2048];
    while (true) {
        ssize_t n = recv(fd, data, sizeof(data), 0);
        if (n == 0) { disconnect_client(fd); return; }
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            disconnect_client(fd); return;
        }
        std::vector<std::string> lines;
        bool too_large = false;
        {
            std::lock_guard<std::mutex> lock(clients_mutex_);
            auto it = clients_.find(fd);
            if (it == clients_.end()) return;
            auto& input = it->second->input;
            input.append(data, static_cast<size_t>(n));
            if (input.size() > 8192) too_large = true;
            if (!too_large) {
                size_t pos;
                while ((pos = input.find('\n')) != std::string::npos) {
                    std::string line = input.substr(0, pos);
                    input.erase(0, pos + 1);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (line.size() > 1024) { too_large = true; break; }
                    if (!line.empty()) lines.push_back(std::move(line));
                }
            }
        }
        if (too_large) { disconnect_client(fd); return; }
        for (const auto& line : lines) dispatch(fd, line);
    }
}

void ChatServer::flush_client(int fd) {
    bool failed = false;
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        auto it = clients_.find(fd);
        if (it == clients_.end()) return;
        auto& output = it->second->output;
        while (!output.empty()) {
            ssize_t n = send(fd, output.data(), output.size(), MSG_NOSIGNAL);
            if (n > 0) output.erase(0, static_cast<size_t>(n));
            else if (n < 0 && errno == EINTR) continue;
            else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            else { failed = true; break; }
        }
    }
    if (failed) disconnect_client(fd);
}

void ChatServer::disconnect_client(int fd) {
    int user = 0;
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        auto it = clients_.find(fd);
        if (it == clients_.end()) return;
        user = it->second->id;
        clients_.erase(it);
        close(fd); // only I/O thread closes client sockets
    }
    {
        std::unique_lock<std::shared_mutex> lock(groups_mutex_);
        for (auto& [id, group] : groups_) group.members.erase(user);
    }
    std::cout << "User" << user << " disconnected\n";
}

void ChatServer::dispatch(int fd, const std::string& command) {
    int user;
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        auto it = clients_.find(fd);
        if (it == clients_.end()) return;
        auto& s = *it->second;
        if (s.commands.size() >= 100) return;
        s.commands.push_back(command);
        if (s.processing) return;
        s.processing = true;
        user = s.id;
    }
    workers_.enqueue([this, user]() {
        while (true) {
            std::string cmd;
            {
                std::lock_guard<std::mutex> lock(clients_mutex_);
                std::shared_ptr<ClientSession> s;
                for (auto& [fd, candidate] : clients_)
                    if (candidate->id == user) { s = candidate; break; }
                if (!s) return;
                if (s->commands.empty()) { s->processing = false; return; }
                cmd = std::move(s->commands.front());
                s->commands.pop_front();
            }
            execute(user, cmd);
        }
    });
}

void ChatServer::reply(int user, const std::string& message) {
    constexpr size_t LIMIT = 1024 * 1024;
    std::lock_guard<std::mutex> lock(clients_mutex_);
    for (auto& [fd, s] : clients_) {
        if (s->id != user) continue;
        if (message.size() <= LIMIT && s->output.size() <= LIMIT - message.size())
            s->output += message;
        else shutdown(fd, SHUT_RDWR); // I/O thread handles disconnect
        return;
    }
}

void ChatServer::broadcast(int group_id, const std::string& message) {
    std::vector<int> recipients;
    {
        std::shared_lock<std::shared_mutex> lock(groups_mutex_);
        auto it = groups_.find(group_id);
        if (it == groups_.end()) return;
        recipients.assign(it->second.members.begin(), it->second.members.end());
    }
    for (int user : recipients) reply(user, message);
}

void ChatServer::execute(int user, const std::string& command) {
    if (command == "/help") {
        reply(user, "/create NAME | /groups | /join ID | /leave | /history | /help\n");
        return;
    }
    if (command.rfind("/create ", 0) == 0) {
        std::string name = command.substr(8);
        if (name.empty()) { reply(user, "Invalid name\n"); return; }
        int id;
        {
            std::unique_lock<std::shared_mutex> lock(groups_mutex_);
            id = next_group_++;
            groups_[id].name = name;
        }
        reply(user, "Created group ID: " + std::to_string(id) + "\n");
        return;
    }
    if (command == "/groups") {
        std::string text = "Available groups:\n";
        {
            std::shared_lock<std::shared_mutex> lock(groups_mutex_);
            for (const auto& [id, group] : groups_)
                text += std::to_string(id) + " - " + group.name + "\n";
        }
        reply(user, text);
        return;
    }
    if (command.rfind("/join ", 0) == 0) {
        int id = -1;
        try {
            size_t used = 0;
            id = std::stoi(command.substr(6), &used);
            if (used != command.size() - 6) id = -1;
        } catch (...) {}
        std::deque<std::string> history;
        {
            std::unique_lock<std::shared_mutex> lock(groups_mutex_);
            auto it = groups_.find(id);
            if (it == groups_.end()) { reply(user, "Group not found\n"); return; }
            for (auto& [gid, group] : groups_) group.members.erase(user);
            it->second.members.insert(user);
            history = it->second.history;
        }
        {
            std::lock_guard<std::mutex> lock(clients_mutex_);
            for (auto& [fd, s] : clients_) if (s->id == user) s->group = id;
        }
        reply(user, "Joined group " + std::to_string(id) + "\n");
        for (const auto& line : history) reply(user, line);
        return;
    }
    if (command == "/leave") {
        {
            std::unique_lock<std::shared_mutex> lock(groups_mutex_);
            for (auto& [id, group] : groups_) group.members.erase(user);
        }
        {
            std::lock_guard<std::mutex> lock(clients_mutex_);
            for (auto& [fd, s] : clients_) if (s->id == user) s->group = -1;
        }
        reply(user, "Left group\n");
        return;
    }
    int group_id = -1;
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        for (auto& [fd, s] : clients_) if (s->id == user) group_id = s->group;
    }
    if (group_id < 0) { reply(user, "Join a group first\n"); return; }
    if (command == "/history") {
        std::deque<std::string> history;
        {
            std::shared_lock<std::shared_mutex> lock(groups_mutex_);
            auto it = groups_.find(group_id);
            if (it != groups_.end() && it->second.members.count(user)) history = it->second.history;
        }
        if (history.empty()) reply(user, "No message history\n");
        for (const auto& line : history) reply(user, line);
        return;
    }
    if (command[0] == '/') { reply(user, "Unknown command\n"); return; }
    std::string line = "User" + std::to_string(user) + ": " + command + "\n";
    {
        std::unique_lock<std::shared_mutex> lock(groups_mutex_);
        auto it = groups_.find(group_id);
        if (it == groups_.end() || !it->second.members.count(user)) return;
        auto& history = it->second.history;
        history.push_back(line);
        if (history.size() > 50) history.pop_front();
    }
    broadcast(group_id, line);
}
