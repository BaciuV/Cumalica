// Big-endian read/write helpers over a byte vector. No dependencies.
#pragma once
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace cumalica {

using Bytes = std::vector<uint8_t>;

// Appends big-endian integers / blobs to a Bytes buffer.
class ByteWriter {
public:
    explicit ByteWriter(Bytes& out) : out_(out) {}

    void u8(uint8_t v)  { out_.push_back(v); }
    void u16(uint16_t v) { out_.push_back(uint8_t(v >> 8)); out_.push_back(uint8_t(v)); }
    void u32(uint32_t v) {
        out_.push_back(uint8_t(v >> 24)); out_.push_back(uint8_t(v >> 16));
        out_.push_back(uint8_t(v >> 8));  out_.push_back(uint8_t(v));
    }
    void raw(const uint8_t* p, size_t n) { out_.insert(out_.end(), p, p + n); }
    void raw(const Bytes& b) { raw(b.data(), b.size()); }
    void str(const std::string& s) { raw(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

private:
    Bytes& out_;
};

// Reads big-endian integers / blobs from a byte span, throwing on overrun.
class ByteReader {
public:
    ByteReader(const uint8_t* data, size_t size) : p_(data), end_(data + size) {}
    explicit ByteReader(const Bytes& b) : ByteReader(b.data(), b.size()) {}

    uint8_t u8() { need(1); return *p_++; }
    uint16_t u16() { need(2); uint16_t v = (uint16_t(p_[0]) << 8) | p_[1]; p_ += 2; return v; }
    uint32_t u32() {
        need(4);
        uint32_t v = (uint32_t(p_[0]) << 24) | (uint32_t(p_[1]) << 16) |
                     (uint32_t(p_[2]) << 8) | p_[3];
        p_ += 4;
        return v;
    }
    Bytes raw(size_t n) { need(n); Bytes b(p_, p_ + n); p_ += n; return b; }

    size_t remaining() const { return size_t(end_ - p_); }

private:
    void need(size_t n) const {
        if (size_t(end_ - p_) < n) throw std::runtime_error("ByteReader overrun");
    }
    const uint8_t* p_;
    const uint8_t* end_;
};

} // namespace cumalica
