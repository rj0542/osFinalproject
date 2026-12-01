
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/socket.h>
#include <unistd.h>

bool send_all(int fd, const std::string& message) {
    size_t total = 0;

    while (total < message.size()) {
        ssize_t sent = send(
            fd,
            message.data() + total,
            message.size() - total,
            MSG_NOSIGNAL
        );

        if (sent < 0 && errno == EINTR) {
            continue;
        }

        if (sent <= 0) {
            return false;
        }

        total += static_cast<size_t>(sent);
    }

    return true;
}

int main() {
    const int PORT = 8080;

    int sock = socket(AF_INET, SOCK_STREAM, 0);

    if (sock < 0) {
        perror("Socket creation failed");
        return 1;
    }

    sockaddr_in server{};
    server.sin_family = AF_INET;
    server.sin_port = htons(PORT);

    if (inet_pton(AF_INET, "127.0.0.1",
                  &server.sin_addr) <= 0) {
        perror("Invalid address");
        close(sock);
        return 1;
    }

    if (connect(
        sock,
        reinterpret_cast<sockaddr*>(&server),
        sizeof(server)
    ) < 0) {
        perror("Connection failed");
        close(sock);
        return 1;
    }

    std::cout << "Connected to echo server.\n";
    std::cout << "Type a message or 'exit' to quit.\n";

    std::string message;

    while (std::getline(std::cin, message)) {
        if (message == "exit") {
            break;
        }

        message += '\n';

        if (!send_all(sock, message)) {
            std::cerr << "Send failed.\n";
            break;
        }

        std::string response;
        char buffer[1024];

        while (response.size() < message.size()) {
            ssize_t bytes = recv(
                sock,
                buffer,
                sizeof(buffer),
                0
            );

            if (bytes < 0 && errno == EINTR) {
                continue;
            }

            if (bytes <= 0) {
                std::cerr << "Server disconnected.\n";
                close(sock);
                return 1;
            }

            response.append(buffer, bytes);
        }

        std::cout << "Server echoed: " << response;
    }

    close(sock);
    return 0;
}
