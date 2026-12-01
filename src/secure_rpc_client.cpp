#include "protocol.h"
#include "rpc.h"
#include "security.h"
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <arpa/inet.h>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace protocol;
using namespace security;
namespace {
std::vector<uint8_t> data(const std::string& s){return {s.begin(),s.end()};}
std::vector<uint8_t> signed_bytes(Frame f){f.flags=0;f.mac.clear();return encode(f);}
void mac(Frame& f,const Key& key){auto b=signed_bytes(f);auto m=sign(key,b,f.seq_num);f.flags=FLAG_HAS_MAC;f.mac.assign(m.begin(),m.end());}
bool write_all(SSL* s,const std::vector<uint8_t>& b){size_t p=0;while(p<b.size()){int n=SSL_write(s,b.data()+p,static_cast<int>(b.size()-p));if(n<=0)return false;p+=n;}return true;}
}
int main(){
    if(!initialize())return 1;
    const char* cert=std::getenv("CS375_TLS_CERT");const char* pass=std::getenv("CS375_DEMO_PASSWORD");
    if(!cert || !pass){std::cerr<<"Set CS375_TLS_CERT and CS375_DEMO_PASSWORD\n";return 1;}
    SSL_CTX* ctx=SSL_CTX_new(TLS_client_method());if(!ctx)return 1;
    SSL_CTX_set_min_proto_version(ctx,TLS1_2_VERSION);
    if(SSL_CTX_load_verify_locations(ctx,cert,nullptr)!=1){SSL_CTX_free(ctx);return 1;}
    SSL_CTX_set_verify(ctx,SSL_VERIFY_PEER,nullptr);
    int fd=socket(AF_INET,SOCK_STREAM,0);sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_port=htons(9443);
    inet_pton(AF_INET,"127.0.0.1",&addr.sin_addr);
    if(fd<0||connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))<0){perror("connect");SSL_CTX_free(ctx);return 1;}
    SSL* ssl=SSL_new(ctx);SSL_set_fd(ssl,fd);SSL_set1_host(ssl,"localhost");
    if(SSL_connect(ssl)!=1 || SSL_get_verify_result(ssl)!=X509_V_OK){std::cerr<<"TLS verification failed\n";ERR_print_errors_fp(stderr);return 1;}
    Key key{};if(SSL_export_keying_material(ssl,key.data(),key.size(),"CS375-RPC-MAC-v1",16,nullptr,0,0)!=1)return 1;
    FrameDecoder decoder;uint32_t id=1,seq=1;std::string token;
    auto call=[&](uint16_t proc,const std::string& payload)->bool{
        Frame req;req.request_id=id++;req.seq_num=seq++;req.proc_id=proc;req.payload=data(proc==rpc::Login?payload:token+"\n"+payload);
        mac(req,key);if(!write_all(ssl,encode(req)))return false;
        while(true){unsigned char chunk[4096];int n=SSL_read(ssl,chunk,sizeof(chunk));if(n<=0)return false;
            for(auto& response:decoder.feed(chunk,n)){
                if(response.request_id!=req.request_id)continue;
                std::array<unsigned char,32> tag{};if(response.mac.size()!=32)return false;
                std::copy(response.mac.begin(),response.mac.end(),tag.begin());
                if(!verify_mac(key,signed_bytes(response),response.seq_num,tag))return false;
                std::string message(response.payload.begin(),response.payload.end());
                std::cout<<(response.type==MessageType::Response?"OK: ":"ERROR: ")
                          <<(proc==rpc::Login && response.type==MessageType::Response?"Authenticated":message)<<"\n";
                if(proc==rpc::Login && response.type==MessageType::Response)token=message;
                return response.type==MessageType::Response;
            }
        }
    };
    std::string line;std::cout<<"Secure TLS RPC: login alice PASSWORD, create NAME, join ID, send TEXT, groups, leave, bot TEXT, exit\n";
    while(std::getline(std::cin,line)){
        if(line=="exit")break;
        auto i=line.find(' ');std::string cmd=line.substr(0,i),arg=i==std::string::npos?"":line.substr(i+1);
        if(cmd=="login") { auto space=arg.find(' '); if(space==std::string::npos) std::cout<<"Use: login USER PASSWORD\n"; else call(rpc::Login,arg.substr(0,space)+"\n"+arg.substr(space+1)); }
        else if(cmd=="groups")call(rpc::ListGroups,"");
        else if(cmd=="create")call(rpc::CreateGroup,arg);
        else if(cmd=="join")call(rpc::JoinGroup,arg);
        else if(cmd=="send")call(rpc::SendMessage,arg);
        else if(cmd=="leave")call(rpc::LeaveGroup,"");
        else if(cmd=="bot")call(rpc::AskBot,arg);
        else std::cout<<"Unknown command\n";
    }
    SSL_shutdown(ssl);SSL_free(ssl);close(fd);SSL_CTX_free(ctx);
}
