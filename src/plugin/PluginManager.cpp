// =============================================================================
//  DataRecovery/plugin/PluginManager.cpp
// =============================================================================
#include "DataRecovery/plugin/PluginManager.h"
#include "DataRecovery/utils/Logger.h"

#include <Windows.h>

#include <algorithm>
#include <cstring>

namespace DataRecovery {

// -----------------------------------------------------------------------------
//  Singleton
// -----------------------------------------------------------------------------
PluginManager& PluginManager::instance() noexcept {
    static PluginManager mgr;
    return mgr;
}

PluginManager::~PluginManager() {
    // Plugins must be destroyed *before* their owning DLLs are unloaded,
    // otherwise virtual-table addresses dangle.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        by_type_.clear();
        plugins_.clear();
        for (auto& d : dlls_) {
            if (d.module) {
                FreeLibrary(static_cast<HMODULE>(d.module));
            }
        }
        dlls_.clear();
    }
}

// -----------------------------------------------------------------------------
//  register_plugin
// -----------------------------------------------------------------------------
Status PluginManager::register_plugin(std::unique_ptr<IFilePlugin> plugin) {
    if (!plugin) return Status::InvalidArgument;

    std::lock_guard<std::mutex> lock(mutex_);
    const std::string id(plugin->type_id());
    if (by_type_.count(id)) {
        DATARECOVERY_LOG_WARN("PluginManager: type '" << id << "' already registered; ignoring duplicate");
        return Status::PluginAlreadyRegistered;
    }

    DATARECOVERY_LOG_INFO("PluginManager: registered '" << id
        << "' (" << plugin->display_name() << ")");

    IFilePlugin* raw = plugin.get();
    plugins_.push_back(std::move(plugin));
    by_type_.emplace(id, raw);
    return Status::Ok;
}

// -----------------------------------------------------------------------------
//  Lookups
// -----------------------------------------------------------------------------
IFilePlugin* PluginManager::plugin_by_type(std::string_view type_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = by_type_.find(std::string(type_id));
    return (it == by_type_.end()) ? nullptr : it->second;
}

std::vector<IFilePlugin*> PluginManager::all_plugins() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<IFilePlugin*> out;
    out.reserve(plugins_.size());
    for (const auto& up : plugins_) out.push_back(up.get());
    return out;
}

std::size_t PluginManager::size() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return plugins_.size();
}

void PluginManager::clear() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    by_type_.clear();
    plugins_.clear();
}

// -----------------------------------------------------------------------------
//  Signature matching
// -----------------------------------------------------------------------------
bool PluginManager::signature_matches(const Signature& sig, ByteView buf) noexcept {
    if (sig.pattern.empty()) return false;

    const std::int64_t off = sig.offset_from_start;
    if (off < 0) return false;          // Phase 2: ignore retro signatures
    const std::size_t start = static_cast<std::size_t>(off);
    if (start + sig.pattern.size() > buf.size()) return false;

    const byte* p = buf.data() + start;
    if (sig.mask.empty()) {
        return std::memcmp(p, sig.pattern.data(), sig.pattern.size()) == 0;
    }
    if (sig.mask.size() != sig.pattern.size()) return false;
    for (std::size_t i = 0; i < sig.pattern.size(); ++i) {
        const auto pb = static_cast<unsigned char>(p[i]);
        const auto vb = static_cast<unsigned char>(sig.pattern[i]);
        const auto mb = static_cast<unsigned char>(sig.mask[i]);
        if ((pb & mb) != (vb & mb)) return false;
    }
    return true;
}

std::vector<IFilePlugin*>
PluginManager::plugins_for_signature(ByteView buf) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<IFilePlugin*> out;
    for (const auto& up : plugins_) {
        const Signatures& sigs = up->signatures();
        for (const auto& s : sigs.headers) {
            if (signature_matches(s, buf)) {
                out.push_back(up.get());
                break;
            }
        }
    }
    return out;
}

// -----------------------------------------------------------------------------
//  DLL loading
// -----------------------------------------------------------------------------
Status PluginManager::load_dll(const std::filesystem::path& path) {
    HMODULE mod = LoadLibraryW(path.wstring().c_str());
    if (!mod) {
        const DWORD err = GetLastError();
        DATARECOVERY_LOG_ERROR("LoadLibraryW failed for '" << path.string() << "' err=" << err);
        return Status::PluginLoadFailed;
    }

    auto raw = reinterpret_cast<DataRecoveryCreatePlugin_fn>(
        GetProcAddress(mod, "DataRecoveryCreatePlugin"));
    if (!raw) {
        DATARECOVERY_LOG_ERROR("DLL '" << path.string()
            << "' does not export DataRecoveryCreatePlugin");
        FreeLibrary(mod);
        return Status::PluginLoadFailed;
    }

    IFilePlugin* p = raw(kPluginAbiVersion);
    if (!p) {
        DATARECOVERY_LOG_ERROR("DLL '" << path.string()
            << "' returned null (likely ABI mismatch; expected version "
            << kPluginAbiVersion << ")");
        FreeLibrary(mod);
        return Status::PluginAbiMismatch;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        dlls_.push_back(LoadedDll{ mod, path });
    }

    std::unique_ptr<IFilePlugin> owner(p);
    const Status s = register_plugin(std::move(owner));
    if (s != Status::Ok) {
        // Already-registered: keep the DLL loaded so its code stays mapped
        // for the running plugin; just log.
        DATARECOVERY_LOG_WARN("Plugin from '" << path.string()
            << "' could not be registered: " << to_string(s));
    }
    return s;
}

std::size_t PluginManager::load_dlls_from_directory(const std::filesystem::path& dir) {
    std::size_t count = 0;
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec)) {
        return 0;
    }
    for (auto& e : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!e.is_regular_file(ec)) continue;
        if (e.path().extension() != ".dll" && e.path().extension() != ".DLL") continue;
        if (load_dll(e.path()) == Status::Ok) ++count;
    }
    DATARECOVERY_LOG_INFO("PluginManager: loaded " << count
        << " plugin DLL(s) from '" << dir.string() << "'");
    return count;
}

// -----------------------------------------------------------------------------
//  StaticPluginRegistration - constructor body for the macro
// -----------------------------------------------------------------------------
namespace detail {

StaticPluginRegistration::StaticPluginRegistration(std::unique_ptr<IFilePlugin> plugin) noexcept {
    if (plugin) {
        // Best-effort: ignore the return code at static-init time; logger may
        // not even be initialised yet. PluginManager::register_plugin logs
        // duplicate-id warnings on its own once the logger is online.
        PluginManager::instance().register_plugin(std::move(plugin));
    }
}

} // namespace detail

} // namespace DataRecovery
