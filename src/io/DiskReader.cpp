// =============================================================================
//  DataRecovery/io/DiskReader.cpp
// =============================================================================
#include "DataRecovery/io/DiskReader.h"
#include "DataRecovery/utils/Logger.h"

#include <Windows.h>
#include <winioctl.h>

#include <cstring>
#include <malloc.h>     // _aligned_malloc / _aligned_free

namespace DataRecovery {

// -----------------------------------------------------------------------------
//  Helpers (TU-local)
// -----------------------------------------------------------------------------
namespace {

// Best-effort: try to enable SeBackupPrivilege / SeManageVolumePrivilege on
// the calling thread. If the user is not Administrator this will silently
// fail and the subsequent CreateFileW will report ERROR_ACCESS_DENIED.
void try_enable_backup_privileges() noexcept {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        return;
    }
    static const wchar_t* kPrivs[] = {
        SE_BACKUP_NAME,           // bypass file ACL checks for read
        SE_MANAGE_VOLUME_NAME,    // volume management operations
    };
    for (const wchar_t* priv : kPrivs) {
        TOKEN_PRIVILEGES tp{};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        if (!LookupPrivilegeValueW(nullptr, priv, &tp.Privileges[0].Luid)) continue;
        AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    }
    CloseHandle(token);
}

bool is_physical_drive_path(const std::wstring& p) {
    // \\.\PhysicalDriveN
    return p.size() >= 17
        && p.compare(0, 17, L"\\\\.\\PhysicalDrive") == 0;
}

bool is_logical_volume_path(const std::wstring& p) {
    // \\.\X: (six chars exactly: backslashes + dot + drive letter + colon)
    if (p.size() != 6) return false;
    if (p[0] != L'\\' || p[1] != L'\\' || p[2] != L'.' || p[3] != L'\\') return false;
    const wchar_t c = p[4];
    const bool is_letter = (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
    return is_letter && p[5] == L':';
}

std::uint64_t to_uint64(const LARGE_INTEGER& li) noexcept {
    return static_cast<std::uint64_t>(li.QuadPart);
}

} // namespace

// -----------------------------------------------------------------------------
//  ctor / dtor / move
// -----------------------------------------------------------------------------
DiskReader::DiskReader() noexcept = default;

DiskReader::~DiskReader() {
    close();
}

DiskReader::DiskReader(DiskReader&& o) noexcept
    : handle_(o.handle_), path_(std::move(o.path_)), geom_(o.geom_) {
    o.handle_ = nullptr;
    o.geom_   = {};
}

DiskReader& DiskReader::operator=(DiskReader&& o) noexcept {
    if (this != &o) {
        close();
        handle_   = o.handle_;
        path_     = std::move(o.path_);
        geom_     = o.geom_;
        o.handle_ = nullptr;
        o.geom_   = {};
    }
    return *this;
}

// -----------------------------------------------------------------------------
//  open / close
// -----------------------------------------------------------------------------
Status DiskReader::open(const std::filesystem::path& path) {
    std::lock_guard<std::mutex> lock(io_mutex_);

    if (handle_) {
        DATARECOVERY_LOG_WARN("DiskReader::open called while a handle is already open; closing first.");
        close();
    }

    path_ = path;
    return open_path_locked(path);
}

void DiskReader::close() noexcept {
    if (handle_) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
    geom_ = {};
}

// -----------------------------------------------------------------------------
//  open_path_locked - selects the right CreateFileW flags per input form
// -----------------------------------------------------------------------------
Status DiskReader::open_path_locked(const std::filesystem::path& path) noexcept {
    const std::wstring wpath = path.wstring();

    const bool is_physical = is_physical_drive_path(wpath);
    const bool is_volume   = is_logical_volume_path(wpath);
    const bool is_raw      = is_physical || is_volume;

    if (is_raw) {
        try_enable_backup_privileges();
    }

    DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE;
    DWORD flags = FILE_FLAG_RANDOM_ACCESS;
    if (is_raw) {
        // Raw devices: use NO_BUFFERING for predictable, sector-aligned reads.
        // (Image files keep the OS cache for ergonomic small reads.)
        flags |= FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN;
    }

    HANDLE h = CreateFileW(
        wpath.c_str(),
        GENERIC_READ,
        share,
        nullptr,
        OPEN_EXISTING,
        flags,
        nullptr);

    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        DATARECOVERY_LOG_ERROR("CreateFileW failed for '" << path.string()
                               << "' err=" << err);
        return Status::IoOpenFailed;
    }

    handle_ = h;
    geom_.is_physical_drive = is_physical;
    geom_.is_logical_volume = is_volume;
    geom_.is_image_file     = !is_raw;

    const Status gs = query_geometry_locked();
    if (gs != Status::Ok) {
        DATARECOVERY_LOG_ERROR("query_geometry failed: " << to_string(gs));
        close();
        return gs;
    }

    DATARECOVERY_LOG_INFO("DiskReader opened '" << path.string()
        << "' size=" << geom_.total_size_bytes
        << " sector=" << geom_.bytes_per_sector
        << (geom_.is_physical_drive ? " [physical]"
            : geom_.is_logical_volume ? " [volume]" : " [image]"));
    return Status::Ok;
}

// -----------------------------------------------------------------------------
//  query_geometry_locked - fills geom_ for the currently open handle
// -----------------------------------------------------------------------------
Status DiskReader::query_geometry_locked() noexcept {
    const HANDLE h = static_cast<HANDLE>(handle_);
    DWORD bytes_returned = 0;

    if (geom_.is_physical_drive || geom_.is_logical_volume) {
        DISK_GEOMETRY_EX dg_ex{};
        if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX,
                            nullptr, 0, &dg_ex, sizeof(dg_ex),
                            &bytes_returned, nullptr)) {
            geom_.total_size_bytes  = to_uint64(dg_ex.DiskSize);
            geom_.bytes_per_sector  = dg_ex.Geometry.BytesPerSector
                                      ? dg_ex.Geometry.BytesPerSector : 512u;
            geom_.physical_sector   = geom_.bytes_per_sector;
            geom_.sectors_per_track = dg_ex.Geometry.SectorsPerTrack;
            geom_.tracks_per_cyl    = dg_ex.Geometry.TracksPerCylinder;
        } else {
            // Volumes sometimes refuse DRIVE_GEOMETRY_EX; fall back.
            DISK_GEOMETRY dg{};
            if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY,
                                nullptr, 0, &dg, sizeof(dg),
                                &bytes_returned, nullptr)) {
                geom_.bytes_per_sector  = dg.BytesPerSector ? dg.BytesPerSector : 512u;
                geom_.physical_sector   = geom_.bytes_per_sector;
                geom_.sectors_per_track = dg.SectorsPerTrack;
                geom_.tracks_per_cyl    = dg.TracksPerCylinder;
                geom_.total_size_bytes  =
                    static_cast<std::uint64_t>(dg.Cylinders.QuadPart)
                    * dg.TracksPerCylinder
                    * dg.SectorsPerTrack
                    * dg.BytesPerSector;
            }
        }

        // For volumes, GET_LENGTH_INFO gives the actual partition size.
        if (geom_.is_logical_volume) {
            GET_LENGTH_INFORMATION len{};
            if (DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO,
                                nullptr, 0, &len, sizeof(len),
                                &bytes_returned, nullptr)) {
                geom_.total_size_bytes = to_uint64(len.Length);
            }
        }
    } else {
        // Image file
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(h, &size)) {
            return Status::IoSeekFailed;
        }
        geom_.total_size_bytes = to_uint64(size);
        geom_.bytes_per_sector = 512u;
        geom_.physical_sector  = 512u;
    }

    if (geom_.bytes_per_sector == 0) geom_.bytes_per_sector = 512u;
    return Status::Ok;
}

// -----------------------------------------------------------------------------
//  read_at - synchronous, sector-aligned
// -----------------------------------------------------------------------------
Status DiskReader::read_at(std::uint64_t offset, ByteSpan dst, std::size_t& bytes_read) noexcept {
    bytes_read = 0;
    if (!handle_) return Status::IoNotOpen;
    if (dst.empty()) return Status::Ok;

    if (geom_.is_physical_drive || geom_.is_logical_volume) {
        // Hard requirement when NO_BUFFERING is set.
        const std::uint32_t sec = geom_.bytes_per_sector;
        if ((offset % sec) != 0 || (dst.size() % sec) != 0) {
            return Status::IoUnaligned;
        }
    }

    if (offset >= geom_.total_size_bytes) {
        return Status::IoEndOfDevice;
    }

    std::lock_guard<std::mutex> lock(io_mutex_);

    OVERLAPPED ov{};
    ov.Offset     = static_cast<DWORD>(offset & 0xFFFFFFFFu);
    ov.OffsetHigh = static_cast<DWORD>(offset >> 32);

    const DWORD to_read = static_cast<DWORD>(
        dst.size() > 0xFFFFFFFFu ? 0xFFFFFFFFu : dst.size());
    DWORD got = 0;

    const BOOL ok = ReadFile(static_cast<HANDLE>(handle_),
                             dst.data(), to_read, &got, &ov);

    if (!ok) {
        const DWORD err = GetLastError();
        if (err == ERROR_HANDLE_EOF) {
            bytes_read = got;
            return Status::IoEndOfDevice;
        }
        DATARECOVERY_LOG_ERROR("ReadFile failed at offset=" << offset
            << " req=" << to_read << " err=" << err);
        bytes_read = got;
        return Status::IoReadFailed;
    }

    bytes_read = got;
    if (got < to_read) return Status::IoEndOfDevice;
    return Status::Ok;
}

// -----------------------------------------------------------------------------
//  Sector-aligned allocation (for FILE_FLAG_NO_BUFFERING buffers)
// -----------------------------------------------------------------------------
void* DiskReader::aligned_alloc(std::size_t bytes, std::size_t alignment) noexcept {
    if (alignment == 0) alignment = 512;
    return _aligned_malloc(bytes, alignment);
}

void DiskReader::aligned_free(void* p) noexcept {
    if (p) _aligned_free(p);
}

} // namespace DataRecovery
