// =============================================================================
//  DataRecovery/plugins/png/PngPlugin.cpp
//
//  PNG layout:
//    [ 89 50 4E 47 0D 0A 1A 0A ][ chunk* ]
//  Each chunk: [ length:u32_be ][ type:4 ][ data:length ][ crc:u32_be ]
//  Terminator chunk type = "IEND".
// =============================================================================
#include "DataRecovery/plugins/png/PngPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"
#include "DataRecovery/utils/ZlibStreamValidator.h"

#include <cstring>

namespace DataRecovery::plugins::png {

namespace {

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

const unsigned char kMagic[8] = {0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A};

bool starts_with_magic(ByteView buf) noexcept {
    if (buf.size() < 8) return false;
    return std::memcmp(buf.data(), kMagic, 8) == 0;
}

bool contains_iend_chunk(ByteView buf) noexcept {
    // "IEND" chunk: 4-byte length=0, "IEND", 4-byte CRC = AE 42 60 82.
    static const unsigned char kIend[12] = {
        0,0,0,0, 'I','E','N','D', 0xAE,0x42,0x60,0x82};
    if (buf.size() < 12) return false;
    for (std::size_t i = 0; i + 12 <= buf.size(); ++i) {
        if (std::memcmp(buf.data() + i, kIend, 12) == 0) return true;
    }
    return false;
}

// Return offset *past* the IEND chunk so callers can trim precisely.
std::optional<std::size_t> find_iend_end(ByteView buf) noexcept {
    static const unsigned char kIend[12] = {
        0,0,0,0, 'I','E','N','D', 0xAE,0x42,0x60,0x82};
    if (buf.size() < 12) return std::nullopt;
    for (std::size_t i = 0; i + 12 <= buf.size(); ++i) {
        if (std::memcmp(buf.data() + i, kIend, 12) == 0) {
            return i + 12;
        }
    }
    return std::nullopt;
}

bool looks_chunk_shaped(ByteView buf) noexcept {
    // Look for a *known* PNG chunk type at any 4-byte offset. Random data
    // has only ~1.7e-7 chance of matching one of these at a given offset,
    // so this practically never false-fires inside non-PNG data.
    static constexpr const char* kKnown[] = {
        "IHDR","IDAT","IEND","PLTE","tRNS","gAMA","cHRM","sRGB",
        "iCCP","tEXt","zTXt","iTXt","bKGD","pHYs","sBIT","sPLT",
        "hIST","tIME","fcTL","acTL","fdAT","iDOT","oFFs","pCAL",
        "sCAL","gIFg","gIFx","STER","eXIf","cICP","mDCv","cLLi",
    };
    if (buf.size() < 8) return false;
    const auto* p = reinterpret_cast<const unsigned char*>(buf.data());
    for (std::size_t i = 4; i + 4 <= buf.size(); ++i) {
        for (auto k : kKnown) {
            if (p[i] == static_cast<unsigned char>(k[0])
             && p[i+1] == static_cast<unsigned char>(k[1])
             && p[i+2] == static_cast<unsigned char>(k[2])
             && p[i+3] == static_cast<unsigned char>(k[3])) {
                return true;
            }
        }
    }
    return false;
}

// IHDR-based minimum-compressed-size estimate. The IHDR chunk is mandatory
// and always lives immediately after the 8-byte magic, so we can always
// parse it from the first block (4 KB >> 33 bytes). The estimate is a
// LOWER bound on the compressed file size, used to filter out stray IEND
// chunks belonging to other PNG files that the proximity search reads.
struct PngDimensions {
    std::uint32_t width      = 0;
    std::uint32_t height     = 0;
    std::uint8_t  bit_depth  = 0;
    std::uint8_t  color_type = 0;
    bool          valid      = false;
};

PngDimensions parse_ihdr_from_header(ByteView buf) noexcept {
    PngDimensions d;
    if (buf.size() < 33) return d;
    const auto* p = reinterpret_cast<const unsigned char*>(buf.data());
    // Magic at +0..+7
    static const unsigned char kMagic[8] = {0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A};
    if (std::memcmp(p, kMagic, 8) != 0) return d;
    // IHDR chunk at +8: 4 bytes length (=13), 4 bytes "IHDR", 13 bytes data, 4 bytes CRC.
    if (p[12] != 'I' || p[13] != 'H' || p[14] != 'D' || p[15] != 'R') return d;
    auto be32 = [](const unsigned char* q) {
        return (std::uint32_t(q[0]) << 24) | (std::uint32_t(q[1]) << 16)
             | (std::uint32_t(q[2]) <<  8) |  std::uint32_t(q[3]);
    };
    d.width      = be32(p + 16);
    d.height     = be32(p + 20);
    d.bit_depth  = p[24];
    d.color_type = p[25];
    if (d.width  == 0 || d.width  > 100000) return d;     // sanity
    if (d.height == 0 || d.height > 100000) return d;
    d.valid = true;
    return d;
}

std::uint64_t min_compressed_estimate(const PngDimensions& d) noexcept {
    if (!d.valid) return 0;
    std::uint32_t channels = 1;
    switch (d.color_type) {
        case 0: channels = 1; break;     // grayscale
        case 2: channels = 3; break;     // RGB
        case 3: channels = 1; break;     // palette index
        case 4: channels = 2; break;     // grayscale + alpha
        case 6: channels = 4; break;     // RGB + alpha
        default: channels = 1; break;
    }
    std::uint64_t bpp = std::max<std::uint64_t>(
        1, (std::uint64_t(d.bit_depth) * channels + 7) / 8);
    std::uint64_t uncompressed_row = std::uint64_t(d.width) * bpp + 1;     // +1 filter byte
    std::uint64_t uncompressed     = uncompressed_row * d.height;
    // Realistic PNG compression bottoms out around 5-10% of raw for typical
    // photos and around 30-70% for synthetic content. Use 5% as a generous
    // floor: anything below that is almost certainly a stray IEND from
    // another PNG file that the proximity search read by accident.
    std::uint64_t lower = uncompressed / 20;     // 5%
    return std::max<std::uint64_t>(8 * 1024, lower);
}

} // namespace

class PngContext final : public ParserContext {
public:
    bool          iend_seen        = false;
    std::uint64_t min_expected     = 0;     // lower bound from IHDR estimate
    ZlibStreamValidator zlib;                // tracks IDAT zlib stream across fragments
    bool          zlib_active      = false;  // true once we've seeded the zlib decoder

    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
    void set_expected(std::uint64_t s) noexcept { expected_size_ = s; }
};

// Locate the first IDAT chunk's data offset within the buffer (bytes after
// the "IDAT" type field). Returns nullopt if no IDAT found.
std::optional<std::size_t> find_first_idat_data_offset(ByteView buf) noexcept {
    if (buf.size() < 16) return std::nullopt;
    const auto* p = reinterpret_cast<const unsigned char*>(buf.data());
    // Skip the 8-byte magic; chunk type names appear at +4 of each chunk
    // header. Search starting at offset 8 for the literal "IDAT".
    for (std::size_t i = 8; i + 8 <= buf.size(); ++i) {
        if (p[i] == 'I' && p[i+1] == 'D' && p[i+2] == 'A' && p[i+3] == 'T') {
            return i + 4;   // data begins right after the 4-byte type field
        }
    }
    return std::nullopt;
}

class PngCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 8; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "png";
        if (!starts_with_magic(buf)) return r;
        r.hit = true; r.confidence = 0.97; r.consumed = 8;
        return r;
    }
};

class PngParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<PngContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        if (!starts_with_magic(hdr)) return Status::InvalidArgument;
        auto& c = static_cast<PngContext&>(base);
        c.add_accepted(hdr.size());

        const auto dims = parse_ihdr_from_header(hdr);
        const std::uint64_t min_size = min_compressed_estimate(dims);
        c.min_expected = min_size;
        c.set_expected(min_size);

        // Initialize the zlib stream validator from the first IDAT chunk's
        // data. This lets Stage 2 prove which candidate fragments are the
        // genuine continuation of THIS file's compressed stream (vs. random
        // unused space or another PNG's IDAT).
        if (auto idat_off = find_first_idat_data_offset(hdr)) {
            if (*idat_off < hdr.size()) {
                ByteView idat_data(hdr.data() + *idat_off,
                                   hdr.size() - *idat_off);
                const auto st = c.zlib.feed(idat_data);
                c.zlib_active = (st != ZlibStreamValidator::Status::Error);
            }
        }

        if (contains_iend_chunk(hdr)) { c.iend_seen = true; c.mark_complete(); }
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t abs_offset) override {
        auto& c = static_cast<PngContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();

        // First and most important check: IEND chunk = file end. Do this
        // BEFORE the zlib path because the zlib decoder might error out
        // on PNG-specific structural bytes (chunk CRCs, IEND chunk header)
        // that aren't part of the deflate stream.
        if (auto iend = find_iend_end(buf)) {
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.97;
            v.consumed   = *iend;
            v.reason     = "IEND @ +" + std::to_string(*iend - 12);
            c.iend_seen  = true;
            c.add_accepted(*iend);
            c.mark_complete();
            DATARECOVERY_LOG_DEBUG("PNG validate@" << abs_offset
                << " IEND found at " << (*iend - 12) << ", marking complete");
            return v;
        }

        // Strong path: zlib stream validation. If we have an active zlib
        // decoder, the only candidate fragments that continue the IDAT
        // stream are the genuine ones. Anything else triggers a Z_DATA_ERROR
        // and we cleanly reject.
        if (c.zlib_active) {
            auto snap = c.zlib.save();
            const auto st = c.zlib.feed(buf);
            if (st == ZlibStreamValidator::Status::Error) {
                c.zlib.restore(snap);
                v.status     = ValidationStatus::Reject;
                v.confidence = 0.0;
                v.reason     = "zlib stream error - candidate doesn't continue IDAT";
                DATARECOVERY_LOG_DEBUG("PNG validate@" << abs_offset
                    << " zlib REJECT bytes_in=" << c.zlib.bytes_in());
                return v;
            }
            // Look for IEND in this block. With an active zlib validator the
            // stream itself tells us when the file ends - any IEND we find
            // after the stream finishes is the real one. We do NOT need the
            // min-compressed-size filter; that was too aggressive and
            // dropped highly-compressible PNGs.
            if (auto iend = find_iend_end(buf)) {
                v.status     = ValidationStatus::Accept;
                v.confidence = 0.97;
                v.consumed   = *iend;
                v.reason     = "zlib OK + IEND @ +" + std::to_string(*iend - 12);
                c.iend_seen  = true;
                c.add_accepted(*iend);
                c.mark_complete();
                return v;
            }
            // Stream still in progress - this block is genuine PNG body.
            v.status     = ValidationStatus::Accept;
            v.confidence = 0.92;
            v.reason     = (st == ZlibStreamValidator::Status::Complete)
                ? "zlib stream complete (IEND not yet seen)"
                : "zlib continuation OK";
            c.add_accepted(buf.size());
            return v;
        }

        // Fallback path: zlib decoder couldn't be initialised (malformed
        // IDAT in header block, etc.). Use the old structural heuristics.
        if (auto iend = find_iend_end(buf)) {
            v.status   = ValidationStatus::Accept; v.confidence = 0.97;
            v.consumed = *iend;
            v.reason   = "IEND @ +" + std::to_string(*iend - 12);
            c.iend_seen = true; c.add_accepted(*iend); c.mark_complete();
            return v;
        }
        if (looks_chunk_shaped(buf)) {
            v.status = ValidationStatus::Accept; v.confidence = 0.78;
            v.reason = "PNG chunk type detected"; c.add_accepted(buf.size());
            return v;
        }
        v.status = ValidationStatus::Maybe; v.confidence = 0.40;
        v.reason = "opaque IDAT-like payload (no zlib validator)";
        return v;
    }
    bool is_complete(const ParserContext& base) noexcept override { return base.marked_complete(); }
};

const Signatures& PngPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h; h.pattern = str_to_bytes("\x89PNG\r\n\x1A\n"); h.label = "PNG-magic";
        sig.headers.push_back(std::move(h));
        Signature f; f.pattern = str_to_bytes("IEND\xAE\x42\x60\x82"); f.label = "IEND+CRC";
        sig.footers.push_back(std::move(f));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> PngPlugin::make_carver() { return std::make_unique<PngCarver>(); }
std::unique_ptr<IFileParser> PngPlugin::make_parser() { return std::make_unique<PngParser>(); }

} // namespace DataRecovery::plugins::png

namespace DataRecovery::plugins::png {
DATARECOVERY_REGISTER_PLUGIN(PngPlugin)
} // namespace
