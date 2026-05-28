// =============================================================================
//  DataRecovery/io/DiskReader.h
//
//  Win32 raw-disk reader. Accepts three input flavours:
//      \\.\PhysicalDriveN     (raw physical drive)
//      \\.\X:                 (logical volume)
//      X:\path\to\image.dd    (regular image file)
//
//  Reads are sector-aligned. The cache layer above is responsible for serving
//  unaligned, sub-block requests from cached blocks.
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

namespace DataRecovery {

struct DiskGeometry {
    std::uint64_t total_size_bytes  = 0;
    std::uint32_t bytes_per_sector  = 512;
    std::uint32_t physical_sector   = 512;     // physical (vs. logical) sector size
    std::uint32_t sectors_per_track = 0;       // 0 if not applicable (e.g. image file)
    std::uint32_t tracks_per_cyl    = 0;       // 0 if not applicable
    bool          is_physical_drive = false;
    bool          is_logical_volume = false;
    bool          is_image_file     = false;
};

class DiskReader {
public:
    DiskReader() noexcept;
    ~DiskReader();

    DiskReader(const DiskReader&)            = delete;
    DiskReader& operator=(const DiskReader&) = delete;
    DiskReader(DiskReader&&) noexcept;
    DiskReader& operator=(DiskReader&&) noexcept;

    // Opens the device/file. Acquires SE_BACKUP_NAME / SE_MANAGE_VOLUME if
    // possible to allow opening physical drives without a UAC re-elevation
    // prompt mid-run; if the user did not launch elevated, opening a raw
    // \\.\PhysicalDriveN will simply fail and we report IoOpenFailed.
    Status open(const std::filesystem::path& path);

    void close() noexcept;

    [[nodiscard]] bool is_open() const noexcept { return handle_ != nullptr; }

    [[nodiscard]] const DiskGeometry& geometry() const noexcept { return geom_; }
    [[nodiscard]] std::uint64_t       total_size() const noexcept { return geom_.total_size_bytes; }
    [[nodiscard]] std::uint32_t       sector_size() const noexcept { return geom_.bytes_per_sector; }
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

    // Synchronous read. The caller is responsible for sector alignment of
    // both `offset` and `dst.size()`. The buffer must also be sector-aligned
    // when the underlying handle was opened with FILE_FLAG_NO_BUFFERING.
    //
    // On success, sets bytes_read to the number of bytes actually read and
    // returns Status::Ok. Reading past the end of the device is reported as
    // IoEndOfDevice with bytes_read possibly less than requested.
    Status read_at(std::uint64_t offset, ByteSpan dst, std::size_t& bytes_read) noexcept;

    // Convenience overload for callers that don't care about partial reads.
    [[nodiscard]] Result<std::size_t> read_at(std::uint64_t offset, ByteSpan dst) noexcept {
        std::size_t n = 0;
        const Status ec = read_at(offset, dst, n);
        return Result<std::size_t>{ec, n};
    }

    // Allocates a buffer aligned to the sector size. The returned pointer
    // must be released via aligned_free().
    static void* aligned_alloc(std::size_t bytes, std::size_t alignment) noexcept;
    static void  aligned_free(void* p) noexcept;

private:
    Status query_geometry_locked() noexcept;
    Status open_path_locked(const std::filesystem::path& path) noexcept;

    // Win32 HANDLE stored as void* to keep <Windows.h> out of the public header.
    void*                 handle_{nullptr};
    std::filesystem::path path_;
    DiskGeometry          geom_{};
    mutable std::mutex    io_mutex_;
};

} // namespace DataRecovery
