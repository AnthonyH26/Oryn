#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace network {

// What is sent over the network. Written and read in the same order; all computers that run the engine store numbers alike.
class Writer {
public:
    template <typename T>
        requires(std::is_arithmetic_v<T> || std::is_enum_v<T>)
    Writer& operator<<(T v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        bytes_.insert(bytes_.end(), p, p + sizeof(T));
        return *this;
    }
    Writer& operator<<(std::string_view s) {
        *this << static_cast<uint32_t>(s.size());
        bytes_.insert(bytes_.end(), s.begin(), s.end());
        return *this;
    }
    void append(const std::vector<uint8_t>& bytes) { bytes_.insert(bytes_.end(), bytes.begin(), bytes.end()); }
    void clear() { bytes_.clear(); }
    const std::vector<uint8_t>& bytes() const { return bytes_; }

private:
    std::vector<uint8_t> bytes_;
};

// Whatever arrives may be damaged or made up. After something that isn't there, everything is 0 or empty and ok() false.
class Reader {
public:
    Reader(const void* data, size_t size) : at_(static_cast<const uint8_t*>(data)), left_(size) {}

    template <typename T>
        requires std::is_arithmetic_v<T>
    T read() {
        T v{};
        if (!take(sizeof(T))) return v;
        if constexpr (std::is_same_v<T, bool>) v = at_[-1] != 0;
        else std::memcpy(&v, at_ - sizeof(T), sizeof(T));
        return v;
    }
    std::string text(size_t most) {
        const auto size = read<uint32_t>();
        if (size > most) ok_ = false;
        if (!take(size)) return {};
        return {reinterpret_cast<const char*>(at_ - size), size};
    }
    std::string rest() {
        const size_t n = left_;
        return take(n) ? std::string(reinterpret_cast<const char*>(at_ - n), n) : std::string();
    }
    bool ok() const { return ok_; }
    bool finished() const { return ok_ && left_ == 0; }  // everything was as expected, and nothing is left

private:
    bool take(size_t n) {
        if (!ok_ || n > left_) return ok_ = false;
        at_ += n;
        left_ -= n;
        return true;
    }
    const uint8_t* at_;
    size_t         left_;
    bool           ok_ = true;
};

// A name as it can be shown and saved: valid UTF-8 without control characters, and not too long.
std::string cleanName(const std::string& name);

}  // namespace network
