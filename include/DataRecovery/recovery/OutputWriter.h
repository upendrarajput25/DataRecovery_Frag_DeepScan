// =============================================================================
//  DataRecovery/recovery/OutputWriter.h
//
//  Streams recovered bytes to disk one block at a time. Files are created
//  with a `.partial` suffix; on successful completion they're renamed to
//  their final name. Aborted recoveries delete the .partial. Crashes leave
//  .partial files in place so the user can decide what to do with them.
//
//  Memory budget: O(open files). File bodies are NEVER buffered in memory.
// =============================================================================
#pragma once

#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace DataRecovery {

class OutputWriter {
public:
    using FileId = std::uint64_t;

    explicit OutputWriter(std::filesystem::path output_dir);
    ~OutputWriter();

    OutputWriter(const OutputWriter&)            = delete;
    OutputWriter& operator=(const OutputWriter&) = delete;

    // Creates `output_dir` if it doesn't exist. Returns Status::Ok on success.
    Status init();

    // Open a fresh recovery file. Returns the FileId used by subsequent
    // append/finalize calls. The on-disk path is `<output>/N_<type>_<offset>.partial`.
    Result<FileId> begin_file(std::string_view type_id,
                              std::string_view extension,
                              std::uint64_t   source_offset = 0);

    // Append bytes. Streamed straight to the OS via WriteFile.
    Status append(FileId id, ByteView data);

    // Close the file and rename it from `*.partial` to its final name.
    Status finalize_complete(FileId id);

    // Close the file but leave the `.partial` extension in place. Used when
    // Stage 2 declares a fragmented file overwritten/unrecoverable.
    Status finalize_partial(FileId id);

    // Close the file and delete it. Used when the carver/parser determines
    // the candidate was a false positive.
    Status abort_file(FileId id);

    // Number of bytes streamed to a particular file so far.
    [[nodiscard]] std::uint64_t bytes_written(FileId id) const;

    // Number of files currently open (begun but not finalized).
    [[nodiscard]] std::size_t open_count() const;

    // Force-close everything still open. Anything not finalized is left as
    // `.partial` on disk. Idempotent.
    void shutdown();

    [[nodiscard]] const std::filesystem::path& output_dir() const noexcept {
        return output_dir_;
    }

private:
    struct OpenFile {
        FileId                   id;
        std::filesystem::path    partial_path;
        std::filesystem::path    final_path;
        void*                    handle{nullptr};   // Win32 HANDLE
        std::uint64_t            bytes_written{0};
    };

    OpenFile* find_locked(FileId id) const;
    Status    close_handle_locked(OpenFile& of) noexcept;

    mutable std::mutex                                              mutex_;
    std::filesystem::path                                           output_dir_;
    FileId                                                          next_id_{1};
    std::unordered_map<FileId, std::unique_ptr<OpenFile>>           open_;
};

} // namespace DataRecovery
