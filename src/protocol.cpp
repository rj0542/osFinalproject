#include "protocol.h"

#include <algorithm>
#include <stdexcept>

namespace protocol {
namespace {
void put16(std::vector<uint8_t>& out, uint16_t x) {
    out.push_back(static_cast<uint8_t>(x >> 8));
    out.push_back(static_cast<uint8_t>(x));
}
void put32(std::vector<uint8_t>& out, uint32_t x) {
    out.push_back(static_cast<uint8_t>(x >> 24));
    out.push_back(static_cast<uint8_t>(x >> 16));
    out.push_back(static_cast<uint8_t>(x >> 8));
    out.push_back(static_cast<uint8_t>(x));
}
uint16_t get16(const uint8_t* p) {
    return (static_cast<uint16_t>(p[0]) << 8) | p[1];
}
uint32_t get32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}
size_t inspect_header(const uint8_t* p) {
    if (get16(p) != MAGIC) throw std::runtime_error("Invalid magic");
    if (p[2] != VERSION) throw std::runtime_error("Unsupported protocol version");
    if (p[3] < 1 || p[3] > 4) throw std::runtime_error("Invalid message type");
    uint16_t flags = get16(p + 10);
    if (flags & ~(FLAG_ENCRYPTED | FLAG_HAS_MAC)) throw std::runtime_error("Invalid flags");
    uint32_t payload = get32(p + 16);
    if (payload > MAX_PAYLOAD) throw std::runtime_error("Oversized payload");
    return HEADER_SIZE + static_cast<size_t>(payload) + ((flags & FLAG_HAS_MAC) ? MAC_SIZE : 0);
}
} // namespace

std::vector<uint8_t> encode(const Frame& f) {
    if (f.payload.size() > MAX_PAYLOAD) throw std::runtime_error("Oversized payload");
    if (static_cast<uint8_t>(f.type) < 1 || static_cast<uint8_t>(f.type) > 4)
        throw std::runtime_error("Invalid message type");
    if (f.flags & ~(FLAG_ENCRYPTED | FLAG_HAS_MAC)) throw std::runtime_error("Invalid flags");
    if ((f.flags & FLAG_HAS_MAC) ? f.mac.size() != MAC_SIZE : !f.mac.empty())
        throw std::runtime_error("MAC size does not match flags");

    std::vector<uint8_t> out;
    out.reserve(HEADER_SIZE + f.payload.size() + f.mac.size());
    put16(out, MAGIC);
    out.push_back(VERSION);
    out.push_back(static_cast<uint8_t>(f.type));
    put32(out, f.request_id);
    put16(out, f.proc_id);
    put16(out, f.flags);
    put32(out, f.seq_num);
    put32(out, static_cast<uint32_t>(f.payload.size()));
    out.insert(out.end(), f.payload.begin(), f.payload.end());
    out.insert(out.end(), f.mac.begin(), f.mac.end());
    return out;
}

Frame decode(const std::vector<uint8_t>& bytes) {
    if (bytes.size() < HEADER_SIZE) throw std::runtime_error("Truncated header");
    size_t total = inspect_header(bytes.data());
    if (bytes.size() != total) throw std::runtime_error("Incomplete or extra data");

    Frame f;
    const uint8_t* p = bytes.data();
    f.type = static_cast<MessageType>(p[3]);
    f.request_id = get32(p + 4);
    f.proc_id = get16(p + 8);
    f.flags = get16(p + 10);
    f.seq_num = get32(p + 12);
    uint32_t payload_size = get32(p + 16);
    f.payload.assign(bytes.begin() + HEADER_SIZE,
                     bytes.begin() + HEADER_SIZE + payload_size);
    if (f.flags & FLAG_HAS_MAC)
        f.mac.assign(bytes.end() - MAC_SIZE, bytes.end());
    return f;
}

std::vector<Frame> FrameDecoder::feed(const uint8_t* data, size_t length) {
    if (length && data == nullptr) throw std::invalid_argument("Null buffer");
    if (length > MAX_PAYLOAD + HEADER_SIZE + MAC_SIZE ||
        pending_.size() + length > 2 * (MAX_PAYLOAD + HEADER_SIZE + MAC_SIZE))
        throw std::runtime_error("Receive buffer limit exceeded");
    if (length) pending_.insert(pending_.end(), data, data + length);

    std::vector<Frame> frames;
    size_t consumed = 0;
    while (pending_.size() - consumed >= HEADER_SIZE) {
        size_t expected = inspect_header(pending_.data() + consumed);
        if (pending_.size() - consumed < expected) break;
        auto first = pending_.begin() + static_cast<std::ptrdiff_t>(consumed);
        std::vector<uint8_t> raw(first, first + static_cast<std::ptrdiff_t>(expected));
        frames.push_back(decode(raw));
        consumed += expected;
    }
    if (consumed)
        pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(consumed));
    return frames;
}
} // namespace protocol
