// =============================================================================
//  DataRecovery/utils/Common.h
//
//  Small, dependency-free utilities shared by every layer of the project.
//  C++17 compatible; uses std::span when built against C++20.
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#if __cplusplus >= 202002L
  #if __has_include(<span>)
    #include <span>
    #define DATARECOVERY_HAS_STD_SPAN 1
  #endif
#endif
#ifndef DATARECOVERY_HAS_STD_SPAN
  #define DATARECOVERY_HAS_STD_SPAN 0
#endif

namespace DataRecovery {

// -----------------------------------------------------------------------------
//  Byte alias
// -----------------------------------------------------------------------------
using byte = std::byte;

// -----------------------------------------------------------------------------
//  Span<T> - non-owning view. std::span on C++20, hand-rolled fallback on C++17.
// -----------------------------------------------------------------------------
#if DATARECOVERY_HAS_STD_SPAN
template <class T>
using Span = std::span<T>;
#else
template <class T>
class Span {
public:
    using element_type = T;
    using value_type   = std::remove_cv_t<T>;
    using size_type    = std::size_t;
    using pointer      = T*;
    using reference    = T&;
    using iterator     = T*;

    constexpr Span() noexcept = default;
    constexpr Span(T* data, size_type size) noexcept : data_(data), size_(size) {}

    template <std::size_t N>
    constexpr Span(T (&arr)[N]) noexcept : data_(arr), size_(N) {}

    constexpr pointer   data()  const noexcept { return data_; }
    constexpr size_type size()  const noexcept { return size_; }
    constexpr bool      empty() const noexcept { return size_ == 0; }
    constexpr iterator  begin() const noexcept { return data_; }
    constexpr iterator  end()   const noexcept { return data_ + size_; }
    constexpr reference operator[](size_type i) const noexcept { return data_[i]; }

    constexpr Span subspan(size_type offset,
                           size_type count = static_cast<size_type>(-1)) const noexcept {
        const size_type real = (count == static_cast<size_type>(-1)) ? size_ - offset : count;
        return Span(data_ + offset, real);
    }
    constexpr Span first(size_type n) const noexcept { return Span(data_, n); }
    constexpr Span last(size_type n)  const noexcept { return Span(data_ + size_ - n, n); }

private:
    pointer   data_{nullptr};
    size_type size_{0};
};
#endif

using ByteView = Span<const byte>;
using ByteSpan = Span<byte>;

// -----------------------------------------------------------------------------
//  Status / Result<T>
// -----------------------------------------------------------------------------
enum class Status : std::int32_t {
    Ok = 0,

    // I/O
    IoOpenFailed,
    IoReadFailed,
    IoSeekFailed,
    IoUnaligned,
    IoEndOfDevice,
    IoNotOpen,

    // Plugin / parsing
    PluginAbiMismatch,
    PluginAlreadyRegistered,
    PluginNotFound,
    PluginLoadFailed,

    // Cache
    CacheMiss,

    // Generic
    InvalidArgument,
    OutOfMemory,
    Unsupported,
    Unknown,
};

inline const char* to_string(Status s) noexcept {
    switch (s) {
        case Status::Ok:                       return "Ok";
        case Status::IoOpenFailed:             return "IoOpenFailed";
        case Status::IoReadFailed:             return "IoReadFailed";
        case Status::IoSeekFailed:             return "IoSeekFailed";
        case Status::IoUnaligned:              return "IoUnaligned";
        case Status::IoEndOfDevice:            return "IoEndOfDevice";
        case Status::IoNotOpen:                return "IoNotOpen";
        case Status::PluginAbiMismatch:        return "PluginAbiMismatch";
        case Status::PluginAlreadyRegistered:  return "PluginAlreadyRegistered";
        case Status::PluginNotFound:           return "PluginNotFound";
        case Status::PluginLoadFailed:         return "PluginLoadFailed";
        case Status::CacheMiss:                return "CacheMiss";
        case Status::InvalidArgument:          return "InvalidArgument";
        case Status::OutOfMemory:              return "OutOfMemory";
        case Status::Unsupported:              return "Unsupported";
        case Status::Unknown:                  return "Unknown";
    }
    return "Unknown";
}

template <class T>
struct Result {
    Status ec{Status::Ok};
    T      value{};

    constexpr bool ok() const noexcept { return ec == Status::Ok; }
    constexpr explicit operator bool() const noexcept { return ok(); }
};

// -----------------------------------------------------------------------------
//  Convenience: cast raw memory to ByteView without ceremony.
// -----------------------------------------------------------------------------
inline ByteView as_bytes(const void* p, std::size_t n) noexcept {
    return ByteView(static_cast<const byte*>(p), n);
}
inline ByteSpan as_writable_bytes(void* p, std::size_t n) noexcept {
    return ByteSpan(static_cast<byte*>(p), n);
}

} // namespace DataRecovery
