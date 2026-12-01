
#include "thread_pool.h"

#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <iostream>
#include <mutex>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

std::mutex output_mutex;

void handle_client(int client_fd) {
    char buffer[1024];

    while (true) {
        ssize_t bytes = recv(client_fd, buffer, sizeof(buffer), 0);

        if (bytes <= 0) {
            break;
        }

        ssize_t total_sent = 0;

        while (total_sent < bytes) {
            ssize_t sent = send(
                client_fd,
                buffer + total_sent,
                bytes - total_sent,
                MSG_NOSIGNAL
            );

            if (sent <= 0) {
                close(client_fd);
                return;
            }

            total_sent += sent;
        }
    }

    close(client_fd);

    std::lock_guard<std::mutex> lock(output_mutex);
    std::cout << "Client disconnected." << std::endl;
}

int main() {
    signal(SIGPIPE, SIG_IGN);

    const int PORT = 8080;
    const int MAX_CLIENTS = 10;

    int server_fd = socket(AF_INET, SOCK_STREAM, 0);

    if (server_fd < 0) {
        perror("Socket creation failed");
        return 1;
    }

    int opt = 1;
    setsockopt(
        server_fd,
        SOL_SOCKET,
        SO_REUSEADDR,
        &opt,
        sizeof(opt)
    );

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = INADDR_ANY;
    address.sin_port = htons(PORT);

    if (bind(
        server_fd,
        reinterpret_cast<sockaddr*>(&address),
        sizeof(address)
    ) < 0) {
        perror("Bind failed");
        close(server_fd);
        return 1;
    }

    if (listen(server_fd, MAX_CLIENTS) < 0) {
        perror("Listen failed");
        close(server_fd);
        return 1;
    }

    ThreadPool pool(4);

    std::cout << "Echo server running on port "
              << PORT << std::endl;

    while (true) {
        sockaddr_in client_address{};
        socklen_t client_length = sizeof(client_address);

        int client_fd = accept(
            server_fd,
            reinterpret_cast<sockaddr*>(&client_address),
            &client_length
        );

        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }

            perror("Accept failed");
            continue;
        }

        {
            std::lock_guard<std::mutex> lock(output_mutex);
            std::cout << "New client connected."
                      << std::endl;
        }

        pool.enqueue([client_fd]() {
            handle_client(client_fd);
        });
    }

    close(server_fd);
    return 0;
}
