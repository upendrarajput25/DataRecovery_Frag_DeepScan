// =============================================================================
//  DataRecovery/plugins/mp3/Mp3Plugin.cpp
//
//  MP3 entry points:
//    1) ID3v2 tag: "ID3" + version + flags. Tag size is a 4-byte syncsafe
//       integer at offset 6.
//    2) Bare MPEG audio frame: 11-bit sync (FF Fx where (x & 0xE0) == 0xE0).
//
//  Validation heuristic: count well-formed frame syncs in a fragment; many
//  syncs => high confidence, zero syncs => MAYBE (could be ID3v2 payload).
// =============================================================================
#include "DataRecovery/plugins/mp3/Mp3Plugin.h"
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

namespace DataRecovery::plugins::mp3 {

namespace {

std::vector<byte> str_to_bytes(std::string_view s) {
    std::vector<byte> r; r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<byte>(static_cast<unsigned char>(c)));
    return r;
}

bool starts_with_id3(ByteView buf) noexcept {
    return buf.size() >= 3
        && buf[0] == byte{'I'} && buf[1] == byte{'D'} && buf[2] == byte{'3'};
}

bool is_mpeg_frame_sync(ByteView buf, std::size_t off) noexcept {
    if (buf.size() < off + 2) return false;
    const auto a = static_cast<unsigned char>(buf[off + 0]);
    const auto b = static_cast<unsigned char>(buf[off + 1]);
    return a == 0xFF && (b & 0xE0) == 0xE0;
}

std::size_t count_frame_syncs(ByteView buf) noexcept {
    std::size_t n = 0;
    if (buf.size() < 2) return 0;
    for (std::size_t i = 0; i + 1 < buf.size(); ++i) {
        if (is_mpeg_frame_sync(buf, i)) ++n;
    }
    return n;
}

// ID3v2 syncsafe integer (4 bytes, MSB of each byte zero, lower 7 bits used).
std::uint32_t parse_syncsafe(const byte* p) noexcept {
    return  (static_cast<std::uint32_t>(static_cast<unsigned char>(p[0])) << 21) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(p[1])) << 14) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(p[2])) <<  7) |
             static_cast<std::uint32_t>(static_cast<unsigned char>(p[3]));
}

} // namespace

class Mp3Context final : public ParserContext {
public:
    bool          has_id3      = false;
    std::uint64_t frames_seen  = 0;
    void add_accepted(std::uint64_t b) noexcept { accepted_bytes_ += b; }
    void mark_complete() noexcept { complete_ = true; }
};

class Mp3Carver final : public IFileCarver {
public:
    std::size_t header_min_size() const noexcept override { return 4; }
    DetectResult detect(ByteView buf, std::uint64_t /*off*/) noexcept override {
        DetectResult r; r.type_id = "mp3";
        if (starts_with_id3(buf) && buf.size() >= 10) {
            r.hit = true; r.confidence = 0.93; r.consumed = 10;
            r.detected_subtype = "mp3:id3v2";
            // Predicted size of the tag itself (NOT the whole file - audio
            // frames follow the tag in unknown-size).
            const std::uint32_t tag_size = parse_syncsafe(buf.data() + 6);
            (void)tag_size;
            return r;
        }
        if (is_mpeg_frame_sync(buf, 0)) {
            r.hit = true; r.confidence = 0.65; r.consumed = 4;
            r.detected_subtype = "mp3:bare-frame";
            return r;
        }
        return r;
    }
};

class Mp3Parser final : public IFileParser {
public:
    std::unique_ptr<ParserContext> make_context() override { return std::make_unique<Mp3Context>(); }
    Status seed_with_header(ParserContext& base, ByteView hdr, std::uint64_t) override {
        auto& c = static_cast<Mp3Context&>(base);
        if (starts_with_id3(hdr)) {
            c.has_id3 = true;
        } else if (!is_mpeg_frame_sync(hdr, 0)) {
            return Status::InvalidArgument;
        }
        c.add_accepted(hdr.size());
        c.frames_seen += count_frame_syncs(hdr);
        return Status::Ok;
    }
    Validation validate_fragment(ParserContext& base, ByteView buf, std::uint64_t) override {
        auto& c = static_cast<Mp3Context&>(base);
        Validation v; v.consumed = buf.size(); v.logical_offset = c.accepted_bytes();
        const std::size_t syncs = count_frame_syncs(buf);
        // A 4 KiB block of real MP3 body holds ~8-15 frames at typical
        // bitrates (128-256 kbps). Random data produces ~2 spurious FF F?
        // matches per 4 KiB by chance. Use 8 as the strong-evidence
        // threshold; anything less REJECTS so MP3 doesn't extend into
        // non-MP3 data.
        if (syncs >= 8) {
            v.status = ValidationStatus::Accept; v.confidence = 0.90;
            v.reason = "multi-frame MPEG fragment"; c.frames_seen += syncs;
            c.add_accepted(buf.size()); return v;
        }
        if (syncs >= 4) {
            v.status = ValidationStatus::Accept; v.confidence = 0.70;
            v.reason = "frame syncs present"; c.frames_seen += syncs;
            c.add_accepted(buf.size()); return v;
        }
        // No / few syncs - this block isn't MP3 body. REJECT so the run
        // ends here. Stage 1 will then finalise the file (since MP3 has
        // no terminator).
        v.status = ValidationStatus::Reject; v.confidence = 0.0;
        v.reason = "too few MPEG frame syncs (" + std::to_string(syncs) + ")";
        return v;
    }
    // MP3 has no terminator; Stage 2 finalises when proximity exhausts.
    bool is_complete(const ParserContext& base) noexcept override { return base.marked_complete(); }
};

const Signatures& Mp3Plugin::signatures() const noexcept {
    static const Signatures s = []{ Signatures sig;
        Signature h1; h1.pattern = str_to_bytes("ID3"); h1.label = "ID3v2";
        sig.headers.push_back(std::move(h1));
        // NOTE: the FF F? frame-sync pattern is intentionally omitted. It
        // false-matches JPEG marker bytes (FF E0..FF EF, FF FE) and any
        // random FF Fx pair in compressed/encrypted payloads, producing
        // huge numbers of phantom MP3 enrolments. ID3v2 is the only
        // reliable Stage-1 entry point; bare-frame MP3s without ID3v2 are
        // rare in real-world data and fall to Stage 2 if at all.
        return sig;
    }(); return s;
}
std::unique_ptr<IFileCarver> Mp3Plugin::make_carver() { return std::make_unique<Mp3Carver>(); }
std::unique_ptr<IFileParser> Mp3Plugin::make_parser() { return std::make_unique<Mp3Parser>(); }

} // namespace DataRecovery::plugins::mp3

namespace DataRecovery::plugins::mp3 {
DATARECOVERY_REGISTER_PLUGIN(Mp3Plugin)
} // namespace
