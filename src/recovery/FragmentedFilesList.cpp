// =============================================================================
//  DataRecovery/recovery/FragmentedFilesList.cpp
// =============================================================================
#include "DataRecovery/recovery/FragmentedFilesList.h"

namespace DataRecovery {

std::uint64_t FragmentedFilesList::add(std::unique_ptr<FragmentedFile> f) {
    if (!f) return 0;
    std::lock_guard<std::mutex> lk(mutex_);
    f->id = next_id_++;
    const std::uint64_t id = f->id;
    FragmentedFile* raw = f.get();
    files_.push_back(std::move(f));
    by_id_.emplace(id, raw);
    return id;
}

FragmentedFile* FragmentedFilesList::get(std::uint64_t id) const {
    std::lock_guard<std::mutex> lk(mutex_);
    const auto it = by_id_.find(id);
    return (it == by_id_.end()) ? nullptr : it->second;
}

std::vector<FragmentedFile*>
FragmentedFilesList::snapshot(FragmentedFile::State state) const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<FragmentedFile*> out;
    out.reserve(files_.size());
    for (const auto& up : files_) {
        if (up->state == state) out.push_back(up.get());
    }
    return out;
}

void FragmentedFilesList::mark_state(std::uint64_t id, FragmentedFile::State s) {
    std::lock_guard<std::mutex> lk(mutex_);
    const auto it = by_id_.find(id);
    if (it != by_id_.end() && it->second) {
        it->second->state = s;
    }
}

std::size_t FragmentedFilesList::size() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return files_.size();
}

std::uint64_t FragmentedFilesList::in_progress_count() const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::uint64_t n = 0;
    for (const auto& up : files_) {
        if (up->state == FragmentedFile::State::InProgress) ++n;
    }
    return n;
}

std::uint64_t FragmentedFilesList::complete_count() const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::uint64_t n = 0;
    for (const auto& up : files_) {
        if (up->state == FragmentedFile::State::Complete) ++n;
    }
    return n;
}

std::uint64_t FragmentedFilesList::partial_count() const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::uint64_t n = 0;
    for (const auto& up : files_) {
        if (up->state == FragmentedFile::State::OverwrittenPartial) ++n;
    }
    return n;
}

std::uint64_t FragmentedFilesList::peek_next_id() const noexcept {
    std::lock_guard<std::mutex> lk(mutex_);
    return next_id_;
}

} // namespace DataRecovery
