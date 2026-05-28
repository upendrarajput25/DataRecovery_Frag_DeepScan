# =============================================================================
#  third_party/miniz/CMakeLists.txt
#
#  Minimal CMake glue for miniz 3.1.1. We use ONLY the inflate (decompression)
#  side - DataRecovery never compresses anything. The deflate/ZIP/stdio/time
#  APIs are disabled via macros so the unused code paths shrink to no-ops.
# =============================================================================

add_library(miniz STATIC
    miniz.c
    miniz_tdef.c
    miniz_tinfl.c
    miniz_zip.c
)

target_include_directories(miniz
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
)

target_compile_definitions(miniz PRIVATE
    MINIZ_NO_STDIO=1
    MINIZ_NO_TIME=1
    # Note: we cannot fully strip ZIP / DEFLATE without the source heavily
    # cross-referencing them. The unused TUs link in but the .text segments
    # are tiny.
)

if (MSVC)
    # miniz is third-party C code - silence unrelated warnings.
    target_compile_options(miniz PRIVATE
        /W0 /wd4244 /wd4267 /wd4146 /wd4456 /wd4267 /wd4127 /wd4459)
    target_compile_definitions(miniz PRIVATE _CRT_SECURE_NO_WARNINGS=1)
endif()

set_target_properties(miniz PROPERTIES
    FOLDER "DataRecovery/third_party"
)
