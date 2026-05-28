// =============================================================================
//  DataRecovery/utils/ZlibStreamValidator.cpp
// =============================================================================
#include "DataRecovery/utils/ZlibStreamValidator.h"

#define MINIZ_NO_STDIO 1
#define MINIZ_NO_TIME  1
#include "miniz.h"

#include <cstring>

namespace DataRecovery {

namespace {
constexpr std::size_t kDictSize = 32 * 1024;     // tinfl requires 32 KB sliding window
} // namespace

struct ZlibStreamValidator::Impl {
    tinfl_decompressor   tinfl{};
    std::vector<mz_uint8> dict;                // 32 KB sliding output dictionary
    std::size_t          dict_pos = 0;         // current write head into dict (mod kDictSize)
    Status               status   = Status::Init;
    std::uint64_t        bytes_in = 0;
    std::uint64_t        bytes_out = 0;

    Impl() : dict(kDictSize, 0) {
        tinfl_init(&tinfl);
    }
};

// -----------------------------------------------------------------------------
//  ctor / dtor / move
// -----------------------------------------------------------------------------
ZlibStreamValidator::ZlibStreamValidator()
    : impl_(std::make_unique<Impl>()) {}

ZlibStreamValidator::~ZlibStreamValidator() = default;

ZlibStreamValidator::ZlibStreamValidator(ZlibStreamValidator&& o) noexcept
    : impl_(std::move(o.impl_)) {}

ZlibStreamValidator&
ZlibStreamValidator::operator=(ZlibStreamValidator&& o) noexcept {
    impl_ = std::move(o.impl_);
    return *this;
}

void ZlibStreamValidator::reset() {
    auto& s = *impl_;
    tinfl_init(&s.tinfl);
    std::fill(s.dict.begin(), s.dict.end(), mz_uint8{0});
    s.dict_pos  = 0;
    s.status    = Status::Init;
    s.bytes_in  = 0;
    s.bytes_out = 0;
}

// -----------------------------------------------------------------------------
//  feed
// -----------------------------------------------------------------------------
ZlibStreamValidator::Status
ZlibStreamValidator::feed(ByteView input) {
    if (!impl_) return Status::Error;
    auto& s = *impl_;
    if (s.status == Status::Error || s.status == Status::Complete) return s.status;
    if (input.empty()) return s.status;

    const mz_uint32 flags =
        TINFL_FLAG_PARSE_ZLIB_HEADER |
        TINFL_FLAG_HAS_MORE_INPUT;

    const mz_uint8* in_ptr = reinterpret_cast<const mz_uint8*>(input.data());
    std::size_t     in_remaining = input.size();

    // Loop because tinfl returns HAS_MORE_OUTPUT whenever the 32 KB
    // dictionary wraps; we just keep going.
    while (in_remaining > 0) {
        std::size_t this_in  = in_remaining;
        std::size_t this_out = kDictSize - s.dict_pos;

        const tinfl_status st = tinfl_decompress(
            &s.tinfl,
            in_ptr, &this_in,
            s.dict.data(), s.dict.data() + s.dict_pos,
            &this_out,
            flags);

        in_ptr        += this_in;
        in_remaining  -= this_in;
        s.bytes_in    += this_in;
        s.bytes_out   += this_out;
        s.dict_pos     = (s.dict_pos + this_out) & (kDictSize - 1);

        if (st == TINFL_STATUS_DONE) {
            s.status = Status::Complete;
            return s.status;
        }
        if (st < 0) {
            s.status = Status::Error;
            return s.status;
        }
        if (st == TINFL_STATUS_NEEDS_MORE_INPUT) {
            s.status = Status::InProgress;
            return s.status;
        }
        // TINFL_STATUS_HAS_MORE_OUTPUT: dictionary wrapped; loop again.
    }
    s.status = Status::InProgress;
    return s.status;
}

// -----------------------------------------------------------------------------
//  Snapshot / restore
// -----------------------------------------------------------------------------
ZlibStreamValidator::Snapshot
ZlibStreamValidator::save() const {
    Snapshot snap;
    if (!impl_) return snap;
    const auto& s = *impl_;

    const std::size_t total =
        sizeof(tinfl_decompressor)
      + kDictSize
      + sizeof(std::size_t)
      + sizeof(Status)
      + sizeof(std::uint64_t) * 2;

    snap.blob.resize(total);
    auto* p = snap.blob.data();
    std::memcpy(p, &s.tinfl, sizeof(tinfl_decompressor));    p += sizeof(tinfl_decompressor);
    std::memcpy(p, s.dict.data(), kDictSize);                p += kDictSize;
    std::memcpy(p, &s.dict_pos, sizeof(std::size_t));        p += sizeof(std::size_t);
    std::memcpy(p, &s.status,   sizeof(Status));             p += sizeof(Status);
    std::memcpy(p, &s.bytes_in, sizeof(std::uint64_t));      p += sizeof(std::uint64_t);
    std::memcpy(p, &s.bytes_out, sizeof(std::uint64_t));
    return snap;
}

void ZlibStreamValidator::restore(const Snapshot& snap) {
    if (!impl_) return;
    if (snap.blob.empty()) { reset(); return; }
    auto& s = *impl_;
    const auto* p = snap.blob.data();
    std::memcpy(&s.tinfl,    p, sizeof(tinfl_decompressor));   p += sizeof(tinfl_decompressor);
    std::memcpy(s.dict.data(), p, kDictSize);                   p += kDictSize;
    std::memcpy(&s.dict_pos, p, sizeof(std::size_t));           p += sizeof(std::size_t);
    std::memcpy(&s.status,   p, sizeof(Status));                p += sizeof(Status);
    std::memcpy(&s.bytes_in, p, sizeof(std::uint64_t));         p += sizeof(std::uint64_t);
    std::memcpy(&s.bytes_out, p, sizeof(std::uint64_t));
}

// -----------------------------------------------------------------------------
//  accessors
// -----------------------------------------------------------------------------
ZlibStreamValidator::Status
ZlibStreamValidator::status() const noexcept {
    return impl_ ? impl_->status : Status::Error;
}

std::uint64_t ZlibStreamValidator::bytes_in() const noexcept {
    return impl_ ? impl_->bytes_in : 0;
}

std::uint64_t ZlibStreamValidator::bytes_out() const noexcept {
    return impl_ ? impl_->bytes_out : 0;
}

} // namespace DataRecovery
