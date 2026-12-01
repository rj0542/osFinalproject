// Kindell

#include <algorithm>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
volatile sig_atomic_t running = 1;
void on_sigint(int) { running = 0; }

// Prevent log injection by stripping CR/LF
std::string sanitize(std::string s) {
    std::replace(s.begin(), s.end(), '\n', ' ');
    std::replace(s.begin(), s.end(), '\r', ' ');
    return s;
}

class RotatingLogger {
public:
    RotatingLogger(std::string dir, std::string name, size_t max_bytes, int max_files)
        : dir_(std::move(dir)), name_(std::move(name)),
          max_bytes_(max_bytes), max_files_(max_files) {
        umask(0077);
        fs::create_directories(dir_);
        chmod(dir_.c_str(), 0700);
        open_file();
    }

    ~RotatingLogger() {
        if (fd_ >= 0) { fsync(fd_); close(fd_); }
    }

    void write_line(const std::string& line, bool do_fsync) {
        std::string safe = sanitize(line) + "\n";
        ssize_t n = write(fd_, safe.data(), safe.size());
        if (n > 0) size_ += static_cast<size_t>(n);
        if (do_fsync) fsync(fd_);
        if (size_ >= max_bytes_) rotate();
    }

private:
    std::string path() const { return dir_ + "/" + name_; }

    void open_file() {
        fd_ = open(path().c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
        struct stat st{};
        size_ = (fstat(fd_, &st) == 0) ? static_cast<size_t>(st.st_size) : 0;
    }

    void rotate() {
        fsync(fd_);
        close(fd_);
        std::string oldest = path() + "." + std::to_string(max_files_);
        if (fs::exists(oldest)) fs::remove(oldest);
        for (int i = max_files_ - 1; i >= 1; --i) {
            std::string src = path() + "." + std::to_string(i);
            std::string dst = path() + "." + std::to_string(i + 1);
            if (fs::exists(src)) fs::rename(src, dst);
        }
        fs::rename(path(), path() + ".1");
        open_file();
    }

    std::string dir_, name_;
    size_t max_bytes_, size_ = 0;
    int max_files_, fd_ = -1;
};
} // namespace

int main(int argc, char** argv) {
    std::signal(SIGINT, on_sigint);
    std::signal(SIGPIPE, SIG_IGN);
    bool do_fsync = (argc > 1 && std::string(argv[1]) == "--fsync");

    const char* sock_path = "/tmp/chat_log.sock";
    unlink(sock_path);

    int server_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (server_fd < 0) { perror("socket"); return 1; }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);
    if (bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
        listen(server_fd, 32) < 0) {
        perror("bind/listen");
        close(server_fd);
        return 1;
    }
    chmod(sock_path, 0600);

    RotatingLogger logger("./logs", "server.log", 64 * 1024, 5);
    std::cout << "[log_service] Listening on " << sock_path
              << " (fsync=" << (do_fsync ? "on" : "off") << ")\n";

    while (running) {
        int client_fd = accept(server_fd, nullptr, nullptr);
        if (client_fd < 0) continue;
        char buf[4096];
        ssize_t n;
        while ((n = read(client_fd, buf, sizeof(buf) - 1)) > 0) {
            buf[n] = '\0';
            logger.write_line(std::string(buf, static_cast<size_t>(n)), do_fsync);
        }
        close(client_fd);
    }

    close(server_fd);
    unlink(sock_path);
    return 0;
}