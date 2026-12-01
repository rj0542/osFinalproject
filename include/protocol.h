#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace protocol {

constexpr uint16_t MAGIC = 0xC4A7;
constexpr uint8_t VERSION = 2;
constexpr size_t HEADER_SIZE = 20;
constexpr size_t MAC_SIZE = 32;
constexpr size_t MAX_PAYLOAD = 64 * 1024;
constexpr uint16_t FLAG_ENCRYPTED = 1;
constexpr uint16_t FLAG_HAS_MAC = 2;

enum class MessageType : uint8_t { Request = 1, Response = 2, Push = 3, Error = 4 };

struct Frame {
    MessageType type = MessageType::Request;
    uint32_t request_id = 0;
    uint16_t proc_id = 0;
    uint16_t flags = 0;
    uint32_t seq_num = 0;
    std::vector<uint8_t> payload;
    std::vector<uint8_t> mac;
};

// All integers are serialized in network (big-endian) byte order.
std::vector<uint8_t> encode(const Frame& frame);
Frame decode(const std::vector<uint8_t>& bytes);

// Feed arbitrary TCP chunks; collect whole frames, including fragmented/coalesced frames.
class FrameDecoder {
public:
    std::vector<Frame> feed(const uint8_t* data, size_t length);
    void reset() { pending_.clear(); }
private:
    std::vector<uint8_t> pending_;
};

} // namespace protocol
