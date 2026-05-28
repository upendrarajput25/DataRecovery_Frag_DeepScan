// =============================================================================
//  DataRecovery/recovery/FragmentedFilesList.h
//
//  The output of Stage 1 and the input to Stage 2. One entry per file whose
//  header was found but which could not be recovered as a single contiguous
//  run. The list owns the per-file parser, the per-file ParserContext, and a
//  handle to the streaming `.partial` output file.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"
#include "DataRecovery/utils/Common.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace DataRecovery {

// One accepted fragment that was streamed to the .partial file.
struct AcceptedFragment {
    std::uint64_t source_block;     // disk block where this fragment came from
    std::uint64_t bytes;
    std::uint64_t logical_offset;   // where in the reconstructed file these bytes live
};

struct FragmentedFile {
    enum class State : std::uint8_t {
        InProgress         = 0,
        Complete           = 1,
        OverwrittenPartial = 2,   // proximity search exhausted with no more fragments
    };

    std::uint64_t                  id            = 0;
    std::string                    type_id;
    IFilePlugin*                   plugin        = nullptr;     // not owned
    std::unique_ptr<IFileParser>   parser;                       // owned, fresh per file
    std::unique_ptr<ParserContext> context;                      // owned

    std::uint64_t                  first_block   = 0;            // already marked USED by Stage 1
    std::uint64_t                  header_size   = 0;
    std::optional<std::uint64_t>   declared_total_size;
    std::optional<std::string>     subtype;

    std::filesystem::path          partial_path;                  // current on-disk path
    std::uint64_t                  output_id     = 0;             // OutputWriter::FileId
    std::uint64_t                  bytes_streamed = 0;            // = sum of fragments.bytes

    std::vector<AcceptedFragment>  fragments;                     // append-only

    State                          state         = State::InProgress;
};

class FragmentedFilesList {
public:
    FragmentedFilesList()  = default;
    ~FragmentedFilesList() = default;
    FragmentedFilesList(const FragmentedFilesList&)            = delete;
    FragmentedFilesList& operator=(const FragmentedFilesList&) = delete;

    // Takes ownership; assigns and returns the new id. The caller's `f.id`
    // is overwritten.
    std::uint64_t add(std::unique_ptr<FragmentedFile> f);

    // Mutable access. Caller must not retain the pointer past their critical
    // section; the list owns the lifetime.
    [[nodiscard]] FragmentedFile* get(std::uint64_t id) const;

    // Snapshot of all files in a particular state (default: InProgress).
    [[nodiscard]] std::vector<FragmentedFile*>
    snapshot(FragmentedFile::State state = FragmentedFile::State::InProgress) const;

    void mark_state(std::uint64_t id, FragmentedFile::State s);

    [[nodiscard]] std::size_t   size()             const;
    [[nodiscard]] std::uint64_t in_progress_count() const;
    [[nodiscard]] std::uint64_t complete_count()    const;
    [[nodiscard]] std::uint64_t partial_count()     const;

    // Used to allocate the next id without inserting (e.g. when the engine
    // wants to know what id a future entry will receive).
    std::uint64_t peek_next_id() const noexcept;

private:
    mutable std::mutex                                            mutex_;
    std::vector<std::unique_ptr<FragmentedFile>>                  files_;
    std::unordered_map<std::uint64_t, FragmentedFile*>            by_id_;
    std::uint64_t                                                 next_id_{1};
};

} // namespace DataRecovery
