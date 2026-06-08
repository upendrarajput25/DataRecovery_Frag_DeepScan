# =============================================================================
#  DataRecovery Forensic Deep Scan & Data Recovery
#  CMake build configuration
#
#  Target IDE       : Visual Studio 2019 (MSVC v142, _MSC_VER >= 1920)
#  Default standard : C++17  (opt-in C++20 via -DDATARECOVERY_CXX20=ON)
#  Platform         : Windows only (x64). Uses Win32 API for raw disk I/O.
#  Generator hint   : cmake -S . -B build -G "Visual Studio 16 2019" -A x64
# =============================================================================

cmake_minimum_required(VERSION 3.20)

# -----------------------------------------------------------------------------
#  Project metadata
# -----------------------------------------------------------------------------
project(DataRecoveryDeepScan
    VERSION     0.1.0
    DESCRIPTION "Advanced Forensic Deep Scan & Data Recovery (continuous + fragmented)"
    LANGUAGES   C CXX
)

# -----------------------------------------------------------------------------
#  Hard platform guard - this project is Windows-only by design
# -----------------------------------------------------------------------------
if(NOT WIN32)
    message(FATAL_ERROR
        "DataRecoveryDeepScan targets Windows exclusively (uses CreateFileW, "
        "\\\\.\\PhysicalDriveN, OVERLAPPED I/O, etc.). "
        "Detected platform: ${CMAKE_SYSTEM_NAME}")
endif()

# -----------------------------------------------------------------------------
#  User-facing build options
# -----------------------------------------------------------------------------
option(DATARECOVERY_CXX20            "Build against C++20 instead of C++17"            OFF)
option(DATARECOVERY_ENABLE_AVX2      "Enable AVX2 intrinsics for SIMD scanning"        ON)
option(DATARECOVERY_ENABLE_LTO       "Enable Link-Time Optimization in Release"        ON)
option(DATARECOVERY_BUILD_PLUGINS_AS_DLL
       "Build each file-type plugin as an external DLL (vs. static link)"      OFF)
option(DATARECOVERY_BUILD_TESTS      "Build unit tests"                                ON)
option(DATARECOVERY_WARNINGS_AS_ERRORS "Treat compiler warnings as errors"             OFF)

# -----------------------------------------------------------------------------
#  C++ standard
# -----------------------------------------------------------------------------
if(DATARECOVERY_CXX20)
    set(CMAKE_CXX_STANDARD 20)
else()
    set(CMAKE_CXX_STANDARD 17)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS        OFF)

message(STATUS "DataRecovery: using C++${CMAKE_CXX_STANDARD}")

# -----------------------------------------------------------------------------
#  MSVC-specific configuration (VS2019 = MSVC 1920+)
# -----------------------------------------------------------------------------
if(MSVC)
    if(MSVC_VERSION LESS 1920)
        message(WARNING
            "MSVC ${MSVC_VERSION} detected. VS2019 (MSVC 1920+) is the "
            "supported toolchain. Older versions are untested.")
    endif()

    # Multi-processor compilation, sane defaults, UTF-8 sources
    add_compile_options(/MP /utf-8 /permissive- /Zc:__cplusplus /Zc:preprocessor)

    # Warning level (high but not pedantic enough to drown the build)
    add_compile_options(/W4 /w14242 /w14254 /w14263 /w14265 /w14287
                        /we4289 /w14296 /w14311 /w14545 /w14546
                        /w14547 /w14549 /w14555 /w14619 /w14640
                        /w14826 /w14905 /w14906 /w14928)

    if(DATARECOVERY_WARNINGS_AS_ERRORS)
        add_compile_options(/WX)
    endif()

    # Release-only optimisations
    add_compile_options(
        $<$<CONFIG:Release>:/O2>
        $<$<CONFIG:Release>:/Oi>
        $<$<CONFIG:Release>:/Ot>
        $<$<CONFIG:Release>:/GL>
        $<$<CONFIG:Release>:/Gy>
        $<$<CONFIG:Release>:/DNDEBUG>
    )
    add_link_options(
        $<$<CONFIG:Release>:/OPT:REF>
        $<$<CONFIG:Release>:/OPT:ICF>
    )
    if(DATARECOVERY_ENABLE_LTO)
        add_link_options($<$<CONFIG:Release>:/LTCG>)
    endif()

    # Debug-friendly Debug
    add_compile_options(
        $<$<CONFIG:Debug>:/Od>
        $<$<CONFIG:Debug>:/Zi>
        $<$<CONFIG:Debug>:/RTC1>
    )
    add_link_options($<$<CONFIG:Debug>:/DEBUG:FULL>)

    # SIMD - AVX2 covers Haswell (2013+), broadly safe on modern Windows hosts.
    # Plugins / scanners that need it will gate features behind runtime CPUID
    # checks; the compile flag merely permits the intrinsics to be emitted.
    if(DATARECOVERY_ENABLE_AVX2)
        add_compile_options(/arch:AVX2)
        add_compile_definitions(DATARECOVERY_HAS_AVX2=1)
    endif()

    # Win32 hygiene
    add_compile_definitions(
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
        _CRT_SECURE_NO_WARNINGS
        _SCL_SECURE_NO_WARNINGS
        _WIN32_WINNT=0x0A00     # Windows 10
    )
endif()

# -----------------------------------------------------------------------------
#  Output layout
#       build/bin/<Config>/   - executables and DLL plugins
#       build/lib/<Config>/   - static libs / import libs
# -----------------------------------------------------------------------------
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin/$<CONFIG>)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin/$<CONFIG>)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib/$<CONFIG>)

# Per-config output to keep VS multi-config builds tidy
foreach(_cfg ${CMAKE_CONFIGURATION_TYPES})
    string(TOUPPER ${_cfg} _CFG)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${_CFG} ${CMAKE_BINARY_DIR}/bin/${_cfg})
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_${_CFG} ${CMAKE_BINARY_DIR}/bin/${_cfg})
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY_${_CFG} ${CMAKE_BINARY_DIR}/lib/${_cfg})
endforeach()

# -----------------------------------------------------------------------------
#  Required system packages
# -----------------------------------------------------------------------------
find_package(Threads REQUIRED)

# -----------------------------------------------------------------------------
#  Public include tree
#       include/DataRecovery/<module>/*.h
# -----------------------------------------------------------------------------
set(DATARECOVERY_INCLUDE_DIR ${CMAKE_SOURCE_DIR}/include)

# =============================================================================
#  third_party: miniz - zlib-compatible inflate decoder used by Stage 2's
#  fragment validator (and by ZIP-based plugins for archive entry validation).
# =============================================================================
add_subdirectory(third_party/miniz)

# =============================================================================
#  TARGET: DataRecovery_core (static library)
#
#  Holds Logger, DiskReader, LRUCache, BlockTracker, PluginManager, the
#  DeepScanEngine, and other engine internals that have no plugin-specific
#  knowledge. Sources are added in Phases 2-4. The list is intentionally
#  defined now so that the target tree is visible in Visual Studio from the
#  first generation.
# =============================================================================
set(DATARECOVERY_CORE_SOURCES
    # ------ Phase 2 (utilities + plugin interface) -----------------------
    src/utils/Logger.cpp
    src/io/DiskReader.cpp
    src/plugin/PluginManager.cpp
    src/plugin/SignatureScanner.cpp
    src/utils/ZlibStreamValidator.cpp
    #
    # ------ Phase 3 (Stage 1) --------------------------------------------
    src/utils/CpuId.cpp
    src/io/BlockSizeDetector.cpp
    src/recovery/BlockTracker.cpp
    src/recovery/FragmentedFilesList.cpp
    src/recovery/ZeroBlockDetector.cpp
    src/recovery/ProgressReporter.cpp
    src/recovery/OutputWriter.cpp
    src/recovery/CarverStage1.cpp
    # src/plugin/SignatureScanner.cpp                   # Phase 4 (general pattern search)
    #
    # ------ Phase 4 (Stage 2) --------------------------------------------
    src/utils/ThreadPool.cpp
    src/recovery/FragmentAssemblerStage2.cpp
    src/core/DeepScanEngine.cpp
)

set(DATARECOVERY_CORE_HEADERS
    # ------ Phase 2 ------------------------------------------------------
    include/DataRecovery/utils/Common.h
    include/DataRecovery/utils/Logger.h
    include/DataRecovery/io/DiskReader.h
    include/DataRecovery/io/LRUCache.h
    include/DataRecovery/plugin/Common.h
    include/DataRecovery/plugin/IFileCarver.h
    include/DataRecovery/plugin/IFileParser.h
    include/DataRecovery/plugin/IFilePlugin.h
    include/DataRecovery/plugin/PluginManager.h
    include/DataRecovery/plugin/SignatureScanner.h
    #
    # ------ Phase 3 ------------------------------------------------------
    include/DataRecovery/utils/CpuId.h
    include/DataRecovery/io/BlockSizeDetector.h
    include/DataRecovery/recovery/BlockTracker.h
    include/DataRecovery/recovery/FragmentedFilesList.h
    include/DataRecovery/recovery/ZeroBlockDetector.h
    include/DataRecovery/recovery/ProgressReporter.h
    include/DataRecovery/recovery/OutputWriter.h
    include/DataRecovery/recovery/CarverStage1.h
    #
    # ------ Phase 4 ------------------------------------------------------
    include/DataRecovery/utils/ThreadPool.h
    include/DataRecovery/recovery/FragmentAssemblerStage2.h
    include/DataRecovery/core/DeepScanEngine.h
)

# Sentinel so `add_library` can be created before any sources exist.
# Will be removed once Phase 2 contributes the first .cpp file.
if(NOT DATARECOVERY_CORE_SOURCES)
    set(_DataRecovery_core_placeholder "${CMAKE_BINARY_DIR}/DataRecovery_core_placeholder.cpp")
    if(NOT EXISTS "${_DataRecovery_core_placeholder}")
        file(WRITE "${_DataRecovery_core_placeholder}"
             "// Auto-generated placeholder. Will be deleted once real sources land.\n"
             "namespace DataRecovery { void _core_placeholder() {} }\n")
    endif()
    list(APPEND DATARECOVERY_CORE_SOURCES "${_DataRecovery_core_placeholder}")
endif()

add_library(DataRecovery_core STATIC ${DATARECOVERY_CORE_SOURCES} ${DATARECOVERY_CORE_HEADERS})

target_include_directories(DataRecovery_core
    PUBLIC
        $<BUILD_INTERFACE:${DATARECOVERY_INCLUDE_DIR}>
)

target_link_libraries(DataRecovery_core
    PUBLIC
        Threads::Threads
    PRIVATE
        miniz
)

# Win32 system libraries this project will need:
#   Kernel32 - CreateFileW, ReadFile, DeviceIoControl, GetSystemTimeAsFileTime
#   Advapi32 - SetThreadToken / privilege adjustments for raw-disk access
#   Shlwapi  - PathCanonicalize / path utilities
#   Version  - reading PE resource info during EXE plugin validation
target_link_libraries(DataRecovery_core PUBLIC kernel32 advapi32 shlwapi version)

set_target_properties(DataRecovery_core PROPERTIES FOLDER "DataRecovery")

# =============================================================================
#  TARGET: DataRecovery_plugins  (the 25 built-in file-type plugins)
#
#  Two build modes, controlled by DATARECOVERY_BUILD_PLUGINS_AS_DLL:
#
#   OFF (default): all 25 plugins compile into a single static library and are
#   registered with the PluginManager via a generated registration table at
#   startup. Simplest deployment.
#
#   ON: each plugin compiles into its own DLL (DataRecovery_plugin_<type>.dll). The
#   PluginManager scans a "plugins/" directory next to the EXE at startup and
#   loads every DLL it finds, calling the exported `DataRecoveryCreatePlugin` factory.
#   This is the path used by third-party / hot-swappable plugins.
# =============================================================================
set(DATARECOVERY_PLUGIN_NAMES
    # Documents & data
    pdf  docx xlsx pptx csv
    # Images
    jpg  png  gif  webp svg
    # Video & audio
    mp4  mov  avi  mp3  wav
    # Web & code
    html css  js   json py
    # Archives & system
    zip  rar  exe  iso  msi
    # --- Extended catalog (growing coverage toward ~150 types) ---
    # F1: ISO-BMFF family
    heic heif avif m4a m4b m4v f4v threegp threeg2 cr3 jp2 jpx
)

list(LENGTH DATARECOVERY_PLUGIN_NAMES _DataRecovery_plugin_count)
message(STATUS "DataRecovery: ${_DataRecovery_plugin_count} built-in file-type plugins planned")

# Plugin source files are added in Phases 2-4. The CMakeLists for the plugin
# subtree is included unconditionally so the directory shows up in VS, but it
# is allowed to be empty until sources are written.
if(EXISTS ${CMAKE_SOURCE_DIR}/src/plugins/CMakeLists.txt)
    add_subdirectory(src/plugins)
endif()

# =============================================================================
#  TARGET: DataRecoveryDeepScan (console executable)
# =============================================================================
set(DATARECOVERY_APP_SOURCES
    # ------ Phase 5 ------------------------------------------------------
    src/app/main.cpp
    src/app/ConsoleUI.cpp
    src/app/ArgParser.cpp
)

if(DATARECOVERY_APP_SOURCES)
    add_executable(DataRecoveryDeepScan ${DATARECOVERY_APP_SOURCES})
    target_link_libraries(DataRecoveryDeepScan PRIVATE DataRecovery_core)
    if(NOT DATARECOVERY_BUILD_PLUGINS_AS_DLL AND TARGET DataRecovery_plugins_static)
        target_link_libraries(DataRecoveryDeepScan PRIVATE DataRecovery_plugins_static)
        # Force the linker to keep the static-init globals that register
        # built-in plugins with the PluginManager. Without /WHOLEARCHIVE,
        # MSVC's /OPT:REF will discard them because nothing in main.cpp
        # references the plugin TUs directly.
        if(MSVC)
            target_link_options(DataRecoveryDeepScan PRIVATE
                "/WHOLEARCHIVE:$<TARGET_FILE_NAME:DataRecovery_plugins_static>")
        endif()
    endif()
    set_target_properties(DataRecoveryDeepScan PROPERTIES
        FOLDER "DataRecovery"
        VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>"
    )
    # Make this the default startup project in Visual Studio
    set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT DataRecoveryDeepScan)
endif()

# =============================================================================
#  Optional: tests
# =============================================================================
if(DATARECOVERY_BUILD_TESTS)
    enable_testing()
    if(EXISTS ${CMAKE_SOURCE_DIR}/tests/CMakeLists.txt)
        add_subdirectory(tests)
    endif()
endif()

# -----------------------------------------------------------------------------
#  Visual Studio: enable solution folders
# -----------------------------------------------------------------------------
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# -----------------------------------------------------------------------------
#  Configuration summary
# -----------------------------------------------------------------------------
message(STATUS "")
message(STATUS "================ DataRecovery Deep Scan - Build Summary ================")
message(STATUS "  Version          : ${PROJECT_VERSION}")
message(STATUS "  C++ standard     : C++${CMAKE_CXX_STANDARD}")
message(STATUS "  Generator        : ${CMAKE_GENERATOR}")
message(STATUS "  Architecture     : ${CMAKE_GENERATOR_PLATFORM}")
message(STATUS "  Compiler         : ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "  AVX2 enabled     : ${DATARECOVERY_ENABLE_AVX2}")
message(STATUS "  LTO (Release)    : ${DATARECOVERY_ENABLE_LTO}")
message(STATUS "  Plugins as DLL   : ${DATARECOVERY_BUILD_PLUGINS_AS_DLL}")
message(STATUS "  Build tests      : ${DATARECOVERY_BUILD_TESTS}")
message(STATUS "  Built-in plugins : ${_DataRecovery_plugin_count} file types")
message(STATUS "================================================================")
message(STATUS "")
