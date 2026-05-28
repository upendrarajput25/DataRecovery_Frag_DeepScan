// =============================================================================
//  DataRecovery/plugins/jpg/JpgPlugin.cpp
//
//  JPEG: starts with SOI = FF D8, ends with EOI = FF D9.
//  Markers: every marker begins with FF, immediately followed by a non-zero
//  byte that names the marker. Some markers (RST0..7, SOI, EOI, TEM) are
//  stand-alone; the rest carry a 2-byte big-endian length that includes the
//  length field but excludes the marker bytes themselves. 0xFF 0x00 inside
//  entropy-coded data is a "stuffed byte" - ignore.
// =============================================================================
#include "DataRecovery/plugins/jpg/JpgPlugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <cstring>

namespace DataRecovery::plugins::jpg {

namespace {

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

// SOI = FF D8, then APP0/APP1/APP2 (FF E0/E1/E2 typically).
bool looks_like_jpeg_start(ByteView buf) noexcept {
    if (buf.size() < 4) return false;
    if (static_cast<unsigned char>(buf[0]) != 0xFF) return false;
    if (static_cast<unsigned char>(buf[1]) != 0xD8) return false;
    if (static_cast<unsigned char>(buf[2]) != 0xFF) return false;
    const unsigned char m = static_cast<unsigned char>(buf[3]);
    // Allow APPn (E0..EF) and DQT/DHT/DRI/SOF (DB/C4/DD/C0..C3) right after SOI.
    if (m >= 0xE0 && m <= 0xEF) return true;
    if (m == 0xDB || m == 0xC4 || m == 0xDD || m == 0xFE) return true;
    if (m >= 0xC0 && m <= 0xCF) return true;
    return false;
}

bool contains_eoi(ByteView buf) noexcept {
    if (buf.size() < 2) return false;
    for (std::size_t i = 0; i + 1 < buf.size(); ++i) {
        if (static_cast<unsigned char>(buf[i])     == 0xFF
         && static_cast<unsigned char>(buf[i + 1]) == 0xD9) {
            return true;
        }
    }
    return false;
}

// Returns the offset *past* the EOI (so consume[0..return) gives a complete
// JPEG ending exactly at FF D9). std::nullopt if no EOI found.
std::optional<std::size_t> find_eoi_end(ByteView buf) noexcept {
    if (buf.size() < 2) return std::nullopt;
    for (std::size_t i = 0; i + 1 < buf.size(); ++i) {
        if (static_cast<unsigned char>(buf[i])     == 0xFF
         && static_cast<unsigned char>(buf[i + 1]) == 0xD9) {
            return i + 2;
        }
    }
    return std::nullopt;
}

// Count marker-pair occurrences (FF non-00 non-FF) - a healthy JPEG block has
// several. Used as a "looks JPEG-y" signal for fragment validation.
std::size_t count_marker_starts(ByteView buf) noexcept {
    std::size_t n = 0;
    if (buf.size() < 2) return 0;
    for (std::size_t i = 0; i + 1 < buf.size(); ++i) {
        const unsigned char a = static_cast<unsigned char>(buf[i]);
        const unsigned char b = static_cast<unsigned char>(buf[i + 1]);
        if (a == 0xFF && b != 0x00 && b != 0xFF) ++n;
    }
    return n;
}

} // namespace

class JpgContext final : public ParserContext {
public:
    bool eoi_seen = false;
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class JpgCarver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 4; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "jpg";
        if (!looks_like_jpeg_start(buf)) return r;
        r.hit = true; r.confidence = 0.93; r.consumed = 4;
        // Distinguish JFIF vs EXIF by the APP marker.
        if (buf.size() >= 4 && static_cast<unsigned char>(buf[3]) == 0xE1)
            r.detected_subtype = "jpg:exif";
        else
            r.detected_subtype = "jpg:jfif";
        return r;
    }
};

class JpgParser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<JpgContext>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        if (!looks_like_jpeg_start(hdr)) return Status::InvalidArgument;
        auto& c = static_cast<JpgContext&>(base);
        c.add_accepted(hdr.size());
        if (contains_eoi(hdr)) { c.eoi_seen = true; c.mark_complete(); }
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<JpgContext&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        if (auto eoi = find_eoi_end(buf)) {
            v.status = ValidationStatus::Accept; v.confidence = 0.95;
            v.consumed = *eoi;                  // truncate at FF D9 inclusive
            v.reason = "EOI tail @ +" + std::to_string(*eoi - 2);
            c.eoi_seen = true; c.add_accepted(*eoi); c.mark_complete();
            return v;
        }
        const std::size_t markers = count_marker_starts(buf);
        if (markers >= 2) {
            v.status = ValidationStatus::Accept; v.confidence = 0.78;
            v.reason = "multi-marker JPEG fragment"; c.add_accepted(buf.size());
            return v;
        }
        // Entropy-coded scan data is opaque to a structural parser.
        // Returning MAYBE lets Stage 1's PhotoRec-style continuation include
        // these blocks until we hit the EOI or another file's header.
        v.status = ValidationStatus::Maybe; v.confidence = 0.40;
        v.reason = "entropy-coded JPEG payload";
        return v;
    }
    bool is_complete(const ParserContext& base) noexcept override { return base.marked_complete(); }
};

const Signatures& JpgPlugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        // FF D8 FF E0
        Signature h; h.pattern = str_to_bytes("\xFF\xD8\xFF\xE0"); h.label = "JFIF";
        sig.headers.push_back(std::move(h));
        // FF D8 FF E1 (EXIF)
        Signature h2; h2.pattern = str_to_bytes("\xFF\xD8\xFF\xE1"); h2.label = "EXIF";
        sig.headers.push_back(std::move(h2));
        // FF D8 FF E2 (Canon CIFF / Adobe colorspace)
        Signature h3; h3.pattern = str_to_bytes("\xFF\xD8\xFF\xE2"); h3.label = "APP2";
        sig.headers.push_back(std::move(h3));
        Signature f; f.pattern = str_to_bytes("\xFF\xD9"); f.label = "EOI";
        sig.footers.push_back(std::move(f));
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> JpgPlugin::make_carver() { return std::make_unique<JpgCarver>(); }
std::unique_ptr<IFileParser> JpgPlugin::make_parser() { return std::make_unique<JpgParser>(); }

} // namespace DataRecovery::plugins::jpg

namespace DataRecovery::plugins::jpg {
DATARECOVERY_REGISTER_PLUGIN(JpgPlugin)
} // namespace
