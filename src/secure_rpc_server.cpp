// Kindell + Reed

#include "cache.h"
#include "rpc.h"
#include "scheduler.h"
#include "security.h"
#include "vertex_client.h"
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <arpa/inet.h>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <mutex>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>

namespace {
using namespace protocol;
using namespace security;
using namespace rpc;

volatile sig_atomic_t g_stop = 0;
void on_sigint(int) { g_stop = 1; }

std::vector<uint8_t> payload_bytes(const std::string& s) { return {s.begin(), s.end()}; }
std::string str(const std::vector<uint8_t>& p) { return {p.begin(), p.end()}; }
std::vector<uint8_t> signed_bytes(Frame f) { f.flags = 0; f.mac.clear(); return encode(f); }

void attach_mac(Frame& f, const Key& key) {
    auto b = signed_bytes(f);
    auto tag = sign(key, b, f.seq_num);
    f.flags = FLAG_HAS_MAC;
    f.mac.assign(tag.begin(), tag.end());
}

bool valid_mac(const Frame& f, const Key& key) {
    if (!(f.flags & FLAG_HAS_MAC) || f.mac.size() != 32) return false;
    std::array<unsigned char, 32> tag{};
    std::copy(f.mac.begin(), f.mac.end(), tag.begin());
    return verify_mac(key, signed_bytes(f), f.seq_num, tag);
}

bool ssl_write_all(SSL* ssl, const std::vector<uint8_t>& b) {
    size_t n = 0;
    while (n < b.size()) {
        int k = SSL_write(ssl, b.data() + n, static_cast<int>(b.size() - n));
        if (k <= 0) return false;
        n += static_cast<size_t>(k);
    }
    return true;
}

Frame error_for(const Frame& f, const std::string& s) {
    Frame r;
    r.type = MessageType::Error;
    r.request_id = f.request_id;
    r.proc_id = f.proc_id;
    r.seq_num = f.seq_num;
    r.payload = payload_bytes(s);
    return r;
}

// Step 5: Send sanitized log event to separate log_service over Unix domain socket
void log_event(const std::string& action, const std::string& user, const std::string& detail) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, "/tmp/chat_log.sock", sizeof(addr.sun_path) - 1);
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
        std::string line = action + " user=" + user + " " + detail;
        send(fd, line.data(), line.size(), MSG_NOSIGNAL);
    }
    close(fd);
}

struct Shared {
    Dispatcher rpc;
    AuthStore auth;
    std::atomic<uint64_t> next{1};
    // Step 5, 6, 7 components
    std::mutex hist_mutex;
    std::unordered_map<int, cache::CircularHistory> history;
    cache::HistoryCache hist_cache;
    scheduler::Scheduler sched;
    vertex::Client ai;

    explicit Shared(vertex::Config cfg) : ai(std::move(cfg)) {}
};

void connection(int fd, SSL_CTX* ctx, Shared& shared) {
    timeval tv{300, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    SSL* ssl = SSL_new(ctx);
    if (!ssl) { close(fd); return; }
    SSL_set_fd(ssl, fd);
    if (SSL_accept(ssl) != 1) { SSL_free(ssl); close(fd); return; }

    Key key{};
    if (SSL_export_keying_material(ssl, key.data(), key.size(), "CS375-RPC-MAC-v1", 16, nullptr, 0, 0) != 1) {
        SSL_shutdown(ssl); SSL_free(ssl); close(fd); return;
    }

    uint64_t session = shared.next++;
    ReplayGuard replay;
    FrameDecoder decoder;
    std::string token, username;
    int joined_group = 0;
    unsigned char buf[4096];
    bool active = true;

    while (active && !g_stop) {
        int n = SSL_read(ssl, buf, sizeof(buf));
        if (n <= 0) break;
        try {
            for (const auto& req : decoder.feed(buf, static_cast<size_t>(n))) {
                Frame response;
                if (!valid_mac(req, key) || !replay.accept(req.seq_num)) {
                    log_event("SECURITY_REJECT", username.empty() ? "anon" : username, "MAC/replay failed");
                    response = error_for(req, "MAC or sequence rejected");
                } else if (req.type != MessageType::Request) {
                    response = error_for(req, "Not an RPC request");
                } else if (req.proc_id == Login) {
                    auto creds = str(req.payload);
                    auto p = creds.find('\n');
                    if (p == std::string::npos) {
                        response = error_for(req, "Expected username and password");
                    } else {
                        auto name = creds.substr(0, p), pass = creds.substr(p + 1);
                        token = shared.auth.login(name, pass);
                        if (token.empty()) {
                            log_event("LOGIN_FAIL", name, "bad credentials");
                            response = error_for(req, "Authentication failed");
                        } else {
                            username = name;
                            Frame internal = req; internal.payload = payload_bytes(name);
                            shared.rpc.handle(session, internal);
                            response = req; response.type = MessageType::Response;
                            response.payload = payload_bytes(token);
                            log_event("LOGIN_OK", username, "authenticated");
                        }
                    }
                } else {
                    std::string payload = str(req.payload);
                    auto sep = payload.find('\n');
                    auto supplied = (sep == std::string::npos) ? "" : payload.substr(0, sep);
                    auto arg = (sep == std::string::npos) ? "" : payload.substr(sep + 1);

                    if (token.empty() || supplied != token || !shared.auth.valid(supplied)) {
                        response = error_for(req, "Invalid session token");
                    } else if (req.proc_id == SendMessage && !shared.auth.authorize(token, joined_group, WRITE)) {
                        log_event("ACL_DENY", username, "write denied");
                        response = error_for(req, "Write permission denied");
                    } else if (req.proc_id == AskBot) {
                        // Step 6 & 7: Dispatch LLM call on Q1 with authorization check
                        bool can_read = shared.auth.authorize(token, joined_group, READ);
                        auto prom = std::make_shared<std::promise<std::string>>();
                        auto fut = prom->get_future();

                        scheduler::Task t;
                        t.type = (arg == "/summarize") ? scheduler::TaskType::Summarize : scheduler::TaskType::AskBot;
                        t.user_id = username;
                        t.fn = [&, prom, joined_group, arg, can_read]() {
                            if (arg == "/summarize") {
                                std::vector<std::string> h;
                                if (auto hit = shared.hist_cache.get(joined_group)) {
                                    h = *hit;
                                } else {
                                    std::lock_guard<std::mutex> lk(shared.hist_mutex);
                                    h = shared.history[joined_group].all();
                                    shared.hist_cache.put(joined_group, h);
                                }
                                prom->set_value(shared.ai.summarize(joined_group, h, can_read));
                            } else {
                                prom->set_value(shared.ai.ask_bot(joined_group, arg, can_read));
                            }
                        };

                        if (shared.sched.submit(std::move(t)) == scheduler::Status::Busy) {
                            response = error_for(req, "BUSY: AI queue full");
                        } else {
                            response = req;
                            response.type = MessageType::Response;
                            response.payload = payload_bytes(fut.get());
                        }
                    } else {
                        // Step 6: Dispatch fast chat RPCs on Q0
                        auto prom = std::make_shared<std::promise<Frame>>();
                        auto fut = prom->get_future();
                        Frame internal = req;
                        internal.payload = payload_bytes(arg);

                        scheduler::Task t;
                        t.type = (req.proc_id == SendMessage) ? scheduler::TaskType::Send : scheduler::TaskType::List;
                        t.user_id = username;
                        t.estimated_cost = (req.proc_id == ListGroups) ? 2 : 5;
                        t.fn = [&, prom, session, internal]() {
                            prom->set_value(shared.rpc.handle(session, internal));
                        };
                        shared.sched.submit(std::move(t));
                        response = fut.get();

                        if (response.type == MessageType::Response && req.proc_id == LeaveGroup) joined_group = 0;
                        if (response.type == MessageType::Response && req.proc_id == JoinGroup) {
                            try {
                                int g = std::stoi(arg);
                                shared.auth.grant(username, g, READ | WRITE);
                                joined_group = g;
                            } catch (...) {}
                        }
                        if (response.type == MessageType::Response && req.proc_id == SendMessage) {
                            std::lock_guard<std::mutex> lk(shared.hist_mutex);
                            shared.history[joined_group].push(username + ": " + arg);
                            shared.hist_cache.invalidate(joined_group);
                            log_event("SEND_MSG", username, "group=" + std::to_string(joined_group));
                        }
                    }
                }
                attach_mac(response, key);
                if (!ssl_write_all(ssl, encode(response))) { active = false; break; }
            }
        } catch (const std::exception&) { break; }
    }
    SSL_shutdown(ssl);
    SSL_free(ssl);
    close(fd);
}
} // namespace

int main(int argc, char** argv) {
    if (!security::initialize()) return 1;
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT, on_sigint);

    const char* cert = std::getenv("CS375_TLS_CERT");
    const char* key = std::getenv("CS375_TLS_KEY");
    const char* pass = std::getenv("CS375_DEMO_PASSWORD");
    if (!cert || !key || !pass) {
        std::cerr << "Set CS375_TLS_CERT, CS375_TLS_KEY, CS375_DEMO_PASSWORD\n";
        return 1;
    }

    vertex::Config vcfg;
    vcfg.mock_mode = true; // Default to mock mode unless --live-llm is passed
    if (const char* proj = std::getenv("GCP_PROJECT_ID")) vcfg.project_id = proj;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--live-llm") vcfg.mock_mode = false;
        if (std::string(argv[i]) == "--mock-llm") vcfg.mock_mode = true;
    }

    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) return 1;
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    if (SSL_CTX_use_certificate_file(ctx, cert, SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx, key, SSL_FILETYPE_PEM) != 1) {
        ERR_print_errors_fp(stderr); SSL_CTX_free(ctx); return 1;
    }

    Shared shared(vcfg);
    cache::load_from_disk("chat_history.dat", shared.history);
   if (!shared.auth.register_user("alice", pass) ||
        !shared.auth.register_user("lamine_yamal", pass) ||
        !shared.auth.register_user("raphinha", pass)) {
        SSL_CTX_free(ctx);
        return 1;
    }
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(9443);
    if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
        listen(listener, 16) < 0) {
        perror("listen"); return 1;
    }

    std::cout << "Secure RPC server on 127.0.0.1:9443 (mock_llm="
              << (vcfg.mock_mode ? "on" : "off") << ")\n" << std::flush;

    while (!g_stop) {
        int fd = accept(listener, nullptr, nullptr);
        if (fd < 0) continue;
        std::thread([fd, ctx, &shared] { connection(fd, ctx, shared); }).detach();
    }

    // Step 5: Graceful shutdown persistence
    {
        std::lock_guard<std::mutex> lk(shared.hist_mutex);
        cache::save_to_disk("chat_history.dat", shared.history);
    }
    shared.sched.stop();
    close(listener);
    SSL_CTX_free(ctx);
    return 0;
}