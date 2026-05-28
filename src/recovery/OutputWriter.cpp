// =============================================================================
//  DataRecovery/recovery/OutputWriter.cpp
// =============================================================================
#include "DataRecovery/recovery/OutputWriter.h"
#include "DataRecovery/utils/Logger.h"

#include <Windows.h>

#include <cstdio>
#include <sstream>
#include <iomanip>

namespace DataRecovery {

namespace {

std::string sanitize_type(std::string_view t) {
    std::string out;
    out.reserve(t.size());
    for (char c : t) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    if (out.empty()) out = "unknown";
    return out;
}

// "<n>_<type>_0xHHHHHHHHHHHHHHHH"
std::string build_basename(OutputWriter::FileId id,
                           std::string_view    type_id,
                           std::uint64_t       offset) {
    std::ostringstream oss;
    oss << std::setw(8) << std::setfill('0') << id
        << '_' << sanitize_type(type_id)
        << "_0x" << std::hex << std::uppercase << std::setw(16)
        << std::setfill('0') << offset;
    return oss.str();
}

} // namespace

// -----------------------------------------------------------------------------
//  ctor / dtor
// -----------------------------------------------------------------------------
OutputWriter::OutputWriter(std::filesystem::path output_dir)
    : output_dir_(std::move(output_dir)) {}

OutputWriter::~OutputWriter() {
    shutdown();
}

Status OutputWriter::init() {
    std::error_code ec;
    std::filesystem::create_directories(output_dir_, ec);
    if (ec) {
        DATARECOVERY_LOG_ERROR("OutputWriter: failed to create '"
            << output_dir_.string() << "': " << ec.message());
        return Status::IoOpenFailed;
    }
    DATARECOVERY_LOG_INFO("OutputWriter: ready, dir='"
        << output_dir_.string() << "'");
    return Status::Ok;
}

// -----------------------------------------------------------------------------
//  begin_file
// -----------------------------------------------------------------------------
Result<OutputWriter::FileId>
OutputWriter::begin_file(std::string_view type_id,
                         std::string_view extension,
                         std::uint64_t    source_offset) {
    Result<FileId> r;

    std::lock_guard<std::mutex> lk(mutex_);

    const FileId id = next_id_++;
    const std::string base = build_basename(id, type_id, source_offset);

    std::string ext_str(extension);
    if (!ext_str.empty() && ext_str.front() != '.') ext_str = "." + ext_str;

    auto of = std::make_unique<OpenFile>();
    of->id            = id;
    of->final_path    = output_dir_ / (base + ext_str);
    of->partial_path  = output_dir_ / (base + ext_str + ".partial");

    HANDLE h = CreateFileW(
        of->partial_path.wstring().c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);

    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        DATARECOVERY_LOG_ERROR("OutputWriter::begin_file: CreateFileW failed for '"
            << of->partial_path.string() << "' err=" << err);
        r.ec = Status::IoOpenFailed;
        return r;
    }

    of->handle = h;
    open_.emplace(id, std::move(of));

    r.ec    = Status::Ok;
    r.value = id;
    return r;
}

// -----------------------------------------------------------------------------
//  append
// -----------------------------------------------------------------------------
Status OutputWriter::append(FileId id, ByteView data) {
    if (data.empty()) return Status::Ok;

    std::lock_guard<std::mutex> lk(mutex_);
    OpenFile* of = find_locked(id);
    if (!of || !of->handle) return Status::IoNotOpen;

    const auto* p = data.data();
    std::size_t left = data.size();
    while (left > 0) {
        const DWORD chunk = static_cast<DWORD>(
            (left > 0xFFFF'FFFFu) ? 0xFFFF'FFFFu : left);
        DWORD written = 0;
        if (!WriteFile(static_cast<HANDLE>(of->handle), p, chunk, &written, nullptr)) {
            const DWORD err = GetLastError();
            DATARECOVERY_LOG_ERROR("OutputWriter::append: WriteFile failed id="
                << id << " err=" << err);
            return Status::IoReadFailed;   // closest existing status code
        }
        p              += written;
        left           -= written;
        of->bytes_written += written;
        if (written == 0) break;           // pathological: infinite loop guard
    }
    return Status::Ok;
}

// -----------------------------------------------------------------------------
//  finalize_complete / finalize_partial / abort_file
// -----------------------------------------------------------------------------
Status OutputWriter::finalize_complete(FileId id) {
    std::lock_guard<std::mutex> lk(mutex_);
    OpenFile* of = find_locked(id);
    if (!of) return Status::PluginNotFound;        // no per-file id

    Status cs = close_handle_locked(*of);
    if (cs != Status::Ok) return cs;

    // Rename .partial → final
    std::error_code ec;
    if (std::filesystem::exists(of->final_path, ec)) {
        std::filesystem::remove(of->final_path, ec);
    }
    std::filesystem::rename(of->partial_path, of->final_path, ec);
    if (ec) {
        DATARECOVERY_LOG_WARN("OutputWriter::finalize_complete rename failed: "
            << ec.message() << "; leaving .partial in place for id=" << id);
    } else {
        DATARECOVERY_LOG_INFO("OutputWriter: finalized id=" << id
            << " bytes=" << of->bytes_written
            << " path='" << of->final_path.string() << "'");
    }
    open_.erase(id);
    return Status::Ok;
}

Status OutputWriter::finalize_partial(FileId id) {
    std::lock_guard<std::mutex> lk(mutex_);
    OpenFile* of = find_locked(id);
    if (!of) return Status::PluginNotFound;
    Status cs = close_handle_locked(*of);
    DATARECOVERY_LOG_INFO("OutputWriter: kept partial id=" << id
        << " bytes=" << of->bytes_written
        << " path='" << of->partial_path.string() << "'");
    open_.erase(id);
    return cs;
}

Status OutputWriter::abort_file(FileId id) {
    std::lock_guard<std::mutex> lk(mutex_);
    OpenFile* of = find_locked(id);
    if (!of) return Status::PluginNotFound;
    close_handle_locked(*of);
    std::error_code ec;
    std::filesystem::remove(of->partial_path, ec);
    DATARECOVERY_LOG_DEBUG("OutputWriter: aborted id=" << id
        << " removed='" << of->partial_path.string() << "'");
    open_.erase(id);
    return Status::Ok;
}

// -----------------------------------------------------------------------------
//  diagnostics
// -----------------------------------------------------------------------------
std::uint64_t OutputWriter::bytes_written(FileId id) const {
    std::lock_guard<std::mutex> lk(mutex_);
    const OpenFile* of = find_locked(id);
    return of ? of->bytes_written : 0;
}

std::size_t OutputWriter::open_count() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return open_.size();
}

void OutputWriter::shutdown() {
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto& kv : open_) {
        if (kv.second && kv.second->handle) {
            close_handle_locked(*kv.second);
        }
    }
    open_.clear();
}

// -----------------------------------------------------------------------------
//  internal helpers (must hold mutex_)
// -----------------------------------------------------------------------------
OutputWriter::OpenFile* OutputWriter::find_locked(FileId id) const {
    const auto it = open_.find(id);
    return (it == open_.end()) ? nullptr : it->second.get();
}

Status OutputWriter::close_handle_locked(OpenFile& of) noexcept {
    if (of.handle) {
        FlushFileBuffers(static_cast<HANDLE>(of.handle));
        CloseHandle(static_cast<HANDLE>(of.handle));
        of.handle = nullptr;
    }
    return Status::Ok;
}

} // namespace DataRecovery
