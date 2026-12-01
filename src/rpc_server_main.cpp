#include "rpc.h"
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <iostream>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

int main() {
    std::signal(SIGPIPE,SIG_IGN);
    int listener=socket(AF_INET,SOCK_STREAM,0);
    if(listener<0) return 1;
    int opt=1;
    setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&opt,sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family=AF_INET;
    addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK); // Step 3 demo runs locally
    addr.sin_port=htons(9091);
    if(bind(listener,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))<0 ||
       listen(listener,16)<0){ perror("RPC listen"); close(listener); return 1; }
    rpc::Dispatcher dispatcher;
    std::atomic<uint64_t> session{1};
    std::cout<<"Binary RPC demo server listening on 127.0.0.1:9091\n";
    while(true) {
        int fd=accept(listener,nullptr,nullptr);
        if(fd<0){ if(errno==EINTR) continue; perror("accept"); break; }
        std::thread([fd,id=session++, &dispatcher]{rpc::serve_connection(fd,id,dispatcher);}).detach();
    }
    close(listener);
}
