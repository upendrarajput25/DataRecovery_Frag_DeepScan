// =============================================================================
//  DataRecovery/plugin/PluginManager.h
//
//  Owns every loaded IFilePlugin. Two registration paths:
//
//    1) Static (built-in): DATARECOVERY_REGISTER_PLUGIN(MyPlugin) in the
//       plugin's TU declares a global initialiser that calls
//       PluginManager::instance().register_plugin(make_unique<MyPlugin>())
//       at process start.
//
//    2) Dynamic (external DLLs): load_dll(path) loads the DLL, looks up
//       DataRecoveryCreatePlugin, validates ABI, and registers the result.
// =============================================================================
#pragma once

#include "DataRecovery/plugin/IFilePlugin.h"
#include "DataRecovery/utils/Common.h"

#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace DataRecovery {

class PluginManager {
public:
    static PluginManager& instance() noexcept;

    // Register a plugin. Returns Status::PluginAlreadyRegistered if a plugin
    // with the same type_id is already present.
    Status register_plugin(std::unique_ptr<IFilePlugin> plugin);

    // Load every *.dll in `dir` that exports DataRecoveryCreatePlugin.
    // Returns the number of plugins successfully registered.
    std::size_t load_dlls_from_directory(const std::filesystem::path& dir);

    // Load one DLL by path.
    Status load_dll(const std::filesystem::path& path);

    // Lookup
    [[nodiscard]] IFilePlugin* plugin_by_type(std::string_view type_id) const;

    // Returns every plugin whose header signatures plausibly match `buf`
    // at offset 0 (taking each signature's offset_from_start into account).
    // The returned pointers are owned by the manager and live for the
    // duration of the process.
    [[nodiscard]] std::vector<IFilePlugin*>
    plugins_for_signature(ByteView buf) const;

    // All registered plugins, in registration order.
    [[nodiscard]] std::vector<IFilePlugin*> all_plugins() const;

    [[nodiscard]] std::size_t size() const noexcept;

    // Removes every registered plugin. Primarily for tests.
    void clear() noexcept;

private:
    PluginManager()                                = default;
    ~PluginManager();
    PluginManager(const PluginManager&)            = delete;
    PluginManager& operator=(const PluginManager&) = delete;

    static bool signature_matches(const Signature& sig, ByteView buf) noexcept;

    struct LoadedDll {
        void* module = nullptr;     // HMODULE
        std::filesystem::path path;
    };

    mutable std::mutex                                    mutex_;
    std::vector<std::unique_ptr<IFilePlugin>>             plugins_;     // owns
    std::unordered_map<std::string, IFilePlugin*>         by_type_;     // observer
    std::vector<LoadedDll>                                dlls_;        // for FreeLibrary at shutdown
};

// -----------------------------------------------------------------------------
//  DATARECOVERY_REGISTER_PLUGIN(Type)
//
//  Place at file scope inside a plugin's .cpp. Constructs a global object
//  whose constructor registers an instance of `Type` with the manager. The
//  symbol is unnamed-namespace-local so two TUs cannot collide.
// -----------------------------------------------------------------------------
namespace detail {

class StaticPluginRegistration {
public:
    explicit StaticPluginRegistration(std::unique_ptr<IFilePlugin> plugin) noexcept;
};

} // namespace detail
} // namespace DataRecovery

#define DATARECOVERY_REGISTER_PLUGIN(PluginType)                                               \
    namespace {                                                                                \
        const ::DataRecovery::detail::StaticPluginRegistration                                 \
            _datarecovery_static_reg_##PluginType{ std::make_unique<PluginType>() };           \
    }

// Use this when the macro lives inside a namespace and the name above would
// produce a duplicate symbol if multiple translation units exist.
#define DATARECOVERY_REGISTER_PLUGIN_NAMED(PluginType, UniqueName)                             \
    namespace {                                                                                \
        const ::DataRecovery::detail::StaticPluginRegistration                                 \
            _datarecovery_static_reg_##UniqueName{ std::make_unique<PluginType>() };           \
    }
