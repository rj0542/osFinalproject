#include "rpc.h"
#include <iostream>
#include <string>
int main() {
    rpc::Client client;
    std::cout << "Binary RPC client. Commands: login NAME, groups, create NAME, join ID,\n"
                 "send MESSAGE, leave, bot QUESTION, exit\n";
    std::string line;
    while(std::getline(std::cin,line)) {
        if(line=="exit") break;
        size_t pos=line.find(' ');
        std::string cmd=line.substr(0,pos);
        std::string arg=pos==std::string::npos?"":line.substr(pos+1);
        rpc::Result r{false,"Unknown command"};
        if(cmd=="login") r=client.login(arg);
        else if(cmd=="groups") r=client.list_groups();
        else if(cmd=="create") r=client.create_group(arg);
        else if(cmd=="join") {
            try {r=client.join_group(std::stoi(arg));}
            catch(...) {r={false,"Invalid group ID"};}
        }
        else if(cmd=="send") r=client.send_message(arg);
        else if(cmd=="leave") r=client.leave_group();
        else if(cmd=="bot") r=client.ask_bot(arg);
        std::cout<<(r.ok?"OK: ":"ERROR: ")<<r.text<<"\n";
    }
}
