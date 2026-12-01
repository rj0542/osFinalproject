# Kindell + Reed
cmake_minimum_required(VERSION 3.16)
project(SecureChatServer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(ENABLE_ASAN "Enable AddressSanitizer" OFF)
option(ENABLE_TSAN "Enable ThreadSanitizer" OFF)

if(ENABLE_ASAN)
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address)
elseif(ENABLE_TSAN)
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=thread)
endif()

find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(CURL REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SODIUM REQUIRED libsodium)

include_directories(${CMAKE_SOURCE_DIR}/include ${SODIUM_INCLUDE_DIRS})

# --- Student A (Steps 0-4) ---
add_executable(echo_server src/server-3.cpp)
target_link_libraries(echo_server PRIVATE Threads::Threads)

add_executable(echo_client src/client-2.cpp)

add_executable(chat_server src/chat_server.cpp src/chat_main.cpp)
target_link_libraries(chat_server PRIVATE Threads::Threads)

add_library(rpc_core src/protocol.cpp src/rpc.cpp)
target_link_libraries(rpc_core PUBLIC Threads::Threads)

add_library(security_core src/security.cpp)
target_link_libraries(security_core PUBLIC ${SODIUM_LIBRARIES} Threads::Threads)

add_executable(rpc_server src/rpc_server_main.cpp)
target_link_libraries(rpc_server PRIVATE rpc_core)

add_executable(rpc_client src/rpc_client_main.cpp)
target_link_libraries(rpc_client PRIVATE rpc_core)

add_executable(secure_rpc_client src/secure_rpc_client.cpp)
target_link_libraries(secure_rpc_client PRIVATE rpc_core security_core OpenSSL::SSL OpenSSL::Crypto)

# --- Student B (Steps 5-8) ---
add_executable(log_service src/log_service.cpp)
target_link_libraries(log_service PRIVATE Threads::Threads)

add_library(vertex_core src/vertex_client.cpp)
target_link_libraries(vertex_core PUBLIC CURL::libcurl nlohmann_json::nlohmann_json Threads::Threads)

add_executable(bot_test tests/bot_test.cpp)
target_link_libraries(bot_test PRIVATE vertex_core Threads::Threads)

# --- Integrated Server (Student A + Student B) ---
add_executable(secure_rpc_server src/secure_rpc_server.cpp)
target_link_libraries(secure_rpc_server PRIVATE
    rpc_core security_core vertex_core OpenSSL::SSL OpenSSL::Crypto Threads::Threads)