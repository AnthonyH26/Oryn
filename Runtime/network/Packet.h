#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <span>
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
        std::memcpy(room(sizeof(T)), &v, sizeof(T));
        return *this;
    }
    Writer& operator<<(std::string_view s) {
        *this << static_cast<uint32_t>(s.size());
        append({reinterpret_cast<const uint8_t*>(s.data()), s.size()});
        return *this;
    }
    void append(std::span<const uint8_t> bytes) { if (!bytes.empty()) std::memcpy(room(bytes.size()), bytes.data(), bytes.size()); }
    void clear() { used_ = 0; }
    std::span<const uint8_t> bytes() const { return {bytes_.data(), used_}; }  // until more is written

private:
    // Where the next n bytes go. Growing the vector for each number would take ten times as long.
    uint8_t* room(size_t n) {
        if (n > bytes_.size() - used_) bytes_.resize(std::max({used_ + n, bytes_.size() * 2, size_t{128}}));
        used_ += n;
        return bytes_.data() + used_ - n;
    }
    std::vector<uint8_t> bytes_;
    size_t               used_ = 0;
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
