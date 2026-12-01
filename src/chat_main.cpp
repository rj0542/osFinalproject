#include "chat_server.h"
#include <iostream>
int main() {
    ChatServer server(9090, 4);
    if (!server.start()) { std::cerr << "Could not start server\n"; return 1; }
    server.run();
}
