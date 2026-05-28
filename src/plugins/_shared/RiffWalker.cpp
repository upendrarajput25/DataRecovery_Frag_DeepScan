// =============================================================================
//  DataRecovery/plugins/_shared/RiffWalker.cpp
// =============================================================================
#include "DataRecovery/plugins/_shared/RiffWalker.h"

#include <cstring>

namespace DataRecovery::plugins::shared {

namespace {

inline std::uint32_t le32(const byte* p) noexcept {
    return  static_cast<std::uint32_t>(static_cast<unsigned char>(p[0]))        |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(p[1])) << 8) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(p[2])) << 16)|
           (static_cast<std::uint32_t>(static_cast<unsigned char>(p[3])) << 24);
}

} // namespace

bool RiffWalker::is_riff(ByteView buf) noexcept {
    if (buf.size() < 4) return false;
    return  buf[0] == byte{'R'} && buf[1] == byte{'I'}
         && buf[2] == byte{'F'} && buf[3] == byte{'F'};
}

RiffWalker::Header RiffWalker::parse_header(ByteView buf) noexcept {
    Header h;
    if (buf.size() < 12) return h;
    if (!is_riff(buf)) return h;
    h.riff_size = le32(buf.data() + 4);
    h.total_file_size = static_cast<std::uint64_t>(h.riff_size) + 8ull;
    h.form_type = std::string_view(
        reinterpret_cast<const char*>(buf.data() + 8), 4);
    h.ok = true;
    return h;
}

bool RiffWalker::is_form(ByteView buf, std::string_view expected) noexcept {
    const auto h = parse_header(buf);
    if (!h.ok) return false;
    if (expected.size() != 4) return false;
    return std::memcmp(h.form_type.data(), expected.data(), 4) == 0;
}

RiffWalker::Chunk RiffWalker::parse_chunk_at(ByteView buf, std::size_t offset) noexcept {
    Chunk c;
    if (buf.size() < offset + 8) return c;
    c.fourcc = std::string_view(
        reinterpret_cast<const char*>(buf.data() + offset), 4);
    c.size = le32(buf.data() + offset + 4);
    c.payload_offset = offset + 8;
    c.ok = true;
    return c;
}

} // namespace DataRecovery::plugins::shared
