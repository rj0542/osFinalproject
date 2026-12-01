#include "rpc.h"
#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <poll.h>
#include <stdexcept>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace rpc {
namespace {
std::string str(const std::vector<uint8_t>& v) { return {v.begin(),v.end()}; }
std::vector<uint8_t> bytes(const std::string& s) { return {s.begin(),s.end()}; }
int parse_id(const std::string& s) {
    size_t n=0;
    int id=std::stoi(s,&n);
    if(n!=s.size() || id<=0) throw std::invalid_argument("bad id");
    return id;
}
bool send_all(int fd, const std::vector<uint8_t>& data) {
    size_t pos=0;
    while(pos<data.size()) {
        ssize_t n=send(fd,data.data()+pos,data.size()-pos,MSG_NOSIGNAL);
        if(n<0 && errno==EINTR) continue;
        if(n<=0) return false;
        pos+=static_cast<size_t>(n);
    }
    return true;
}
} // namespace

protocol::Frame Dispatcher::handle(uint64_t session, const protocol::Frame& req) {
    std::lock_guard<std::mutex> lock(mutex_);
    protocol::Frame out;
    out.type=protocol::MessageType::Response;
    out.request_id=req.request_id;
    out.proc_id=req.proc_id;
    out.seq_num=req.seq_num;
    if(req.type!=protocol::MessageType::Request || req.request_id==0) {
        out.type=protocol::MessageType::Error;
        out.payload=bytes("Invalid RPC request");
        return out;
    }
    auto& cached=cache_[session];
    auto old=cached.find(req.request_id);
    if(old!=cached.end()) {
        if(old->second.proc_id!=req.proc_id || old->second.payload!=req.payload) {
            out.type=protocol::MessageType::Error;
            out.payload=bytes("Request ID reused with different arguments");
            return out;
        }
        return old->second.response;
    }

    std::string answer;
    bool ok=true;
    std::string arg=str(req.payload);
    try {
        if(req.proc_id==Login) {
            if(arg.empty() || arg.size()>64) throw std::invalid_argument("Invalid username");
            names_[session]=arg;
            answer="Logged in as "+arg+" (demo login; no password validation)";
        } else if(req.proc_id==ListGroups) {
            answer="Groups:";
            for(const auto& g:groups_) answer+="\n"+std::to_string(g.first)+" "+g.second.name;
        } else if(!names_.count(session)) {
            throw std::invalid_argument("Login first");
        } else if(req.proc_id==CreateGroup) {
            if(arg.empty() || arg.size()>80) throw std::invalid_argument("Invalid group name");
            int id=next_group_++;
            groups_[id].name=arg;
            answer="Created group "+std::to_string(id);
        } else if(req.proc_id==JoinGroup) {
            int id=parse_id(arg);
            if(!groups_.count(id)) throw std::invalid_argument("Group not found");
            int previous=current_group_[session];
            if(previous && groups_.count(previous)) groups_[previous].members.erase(session);
            groups_[id].members.insert(session);
            current_group_[session]=id;
            answer="Joined group "+std::to_string(id);
            for(const auto& msg:groups_[id].history) answer+="\n"+msg;
        } else if(req.proc_id==LeaveGroup) {
            int id=current_group_[session];
            if(id && groups_.count(id)) groups_[id].members.erase(session);
            current_group_[session]=0;
            answer="Left group";
        } else if(req.proc_id==SendMessage) {
            int id=current_group_[session];
            if(!id || !groups_.count(id) || !groups_[id].members.count(session))
                throw std::invalid_argument("Join a group first");
            if(arg.empty() || arg.size()>4096) throw std::invalid_argument("Invalid message");
            auto& history=groups_[id].history;
            history.push_back(names_[session]+": "+arg);
            if(history.size()>50) history.pop_front();
            answer="Message stored in group "+std::to_string(id);
        } else if(req.proc_id==AskBot) {
            answer="[Mock bot] You asked: "+arg;
        } else {
            throw std::invalid_argument("Unknown RPC procedure");
        }
    } catch(const std::exception& e) { ok=false; answer=e.what(); }
    out.type=ok?protocol::MessageType::Response:protocol::MessageType::Error;
    out.payload=bytes(answer);
    executions_[session][req.request_id]++;
    cached.emplace(req.request_id,CacheValue{out,req.proc_id,req.payload});
    auto& order=cache_order_[session];
    order.push_back(req.request_id);
    // Bound cache memory. Strict at-most-once is only for IDs still in this cache.
    if(order.size()>1024) { cached.erase(order.front()); order.pop_front(); }
    return out;
}

int Dispatcher::execution_count(uint64_t session,uint32_t id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto a=executions_.find(session);
    if(a==executions_.end()) return 0;
    auto b=a->second.find(id);
    return b==a->second.end()?0:b->second;
}

Client::Client(const std::string& host,uint16_t port):host_(host),port_(port) {}
Client::~Client(){ close_connection(); }
void Client::close_connection(){ if(fd_>=0){close(fd_);fd_=-1;} decoder_.reset(); }
bool Client::connect_server(int timeout_ms) {
    if(fd_>=0) return true;
    fd_=socket(AF_INET,SOCK_STREAM,0);
    if(fd_<0) return false;
    sockaddr_in addr{};
    addr.sin_family=AF_INET;
    addr.sin_port=htons(port_);
    if(inet_pton(AF_INET,host_.c_str(),&addr.sin_addr)!=1) {close_connection();return false;}
    timeval tv{timeout_ms/1000,(timeout_ms%1000)*1000};
    setsockopt(fd_,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof(tv));
    setsockopt(fd_,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof(tv));
    if(connect(fd_,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))<0) {
        close_connection();return false;
    }
    return true;
}
Result Client::call(uint16_t proc,const std::string& data,int attempts,int timeout_ms) {
    if(attempts<1 || timeout_ms<1) return {false,"Invalid retry parameters"};
    protocol::Frame req;
    req.request_id=next_id_++;
    req.proc_id=proc;
    req.payload=bytes(data);
    std::vector<uint8_t> encoded;
    try { encoded=protocol::encode(req); }
    catch(const std::exception& e) {return {false,e.what()};}
    for(int attempt=0; attempt<attempts; ++attempt) {
        if(!connect_server(timeout_ms)) return {false,"Connection failed"};
        if(!send_all(fd_,encoded)) return {false,"Send failed"};
        // Receive in chunks; accept out-of-order/duplicate responses for other IDs.
        while(true) {
            pollfd p{fd_,POLLIN,0};
            int result=poll(&p,1,timeout_ms);
            if(result==0) break;
            if(result<0 && errno==EINTR) continue;
            if(result<=0 || (p.revents&(POLLERR|POLLHUP|POLLNVAL)))
                return {false,"Connection closed"};
            uint8_t buf[4096];
            ssize_t n=recv(fd_,buf,sizeof(buf),0);
            if(n<=0) return {false,"Connection closed"};
            try {
                for(auto& frame:decoder_.feed(buf,static_cast<size_t>(n))) {
                    if(frame.request_id==req.request_id && frame.proc_id==proc) {
                        return {frame.type==protocol::MessageType::Response,str(frame.payload)};
                    }
                }
            } catch(const std::exception& e){ return {false,e.what()}; }
        }
        // Timeout: resend identical request ID on the same TCP session.
    }
    return {false,"RPC timed out after retries"};
}

void serve_connection(int fd,uint64_t session,Dispatcher& dispatcher) {
    protocol::FrameDecoder decoder;
    uint8_t buf[4096];
    while(true) {
        ssize_t n=recv(fd,buf,sizeof(buf),0);
        if(n<0 && errno==EINTR) continue;
        if(n<=0) break;
        try {
            for(const auto& request:decoder.feed(buf,static_cast<size_t>(n))) {
                auto response=protocol::encode(dispatcher.handle(session,request));
                if(!send_all(fd,response)) { close(fd); return; }
            }
        } catch(const std::exception&) { break; }
    }
    close(fd);
}
} // namespace rpc
