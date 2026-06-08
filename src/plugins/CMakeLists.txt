# =============================================================================
#  src/plugins/CMakeLists.txt
#
#  Built-in plugins for the 25 supported file types. Phase 2 ships two
#  reference implementations (pdf, mp4); the remaining 23 are added in
#  Phase 4 by appending to DR_BUILTIN_PLUGIN_SOURCES below.
#
#  Build modes
#  ===========
#  DATARECOVERY_BUILD_PLUGINS_AS_DLL=OFF (default):
#       All plugins compile into a single static library called
#       DataRecovery_plugins_static. The top-level CMakeLists links it into
#       the executable with /WHOLEARCHIVE so the static-init registrations
#       are not stripped by the linker.
#
#  DATARECOVERY_BUILD_PLUGINS_AS_DLL=ON (deferred to Phase 4):
#       One SHARED library per plugin, loaded at runtime via the
#       DataRecoveryCreatePlugin DLL ABI. Requires a tiny per-plugin export
#       shim (TODO: add when Phase 4 lands). Configuring with this option
#       in Phase 2 is allowed but no DLL targets will be produced yet.
# =============================================================================

# -----------------------------------------------------------------------------
#  Phase 2 plugin sources (reference implementations).
# -----------------------------------------------------------------------------
set(DR_PLUGIN_PDF_SOURCES pdf/PdfPlugin.cpp)
set(DR_PLUGIN_MP4_SOURCES mp4/Mp4Plugin.cpp)

# Shared format walkers used by multiple plugins.
set(DR_SHARED_SOURCES
    _shared/ZipWalker.cpp
    _shared/RiffWalker.cpp
    _shared/IsoBmffWalker.cpp
    _shared/TiffWalker.cpp
    _shared/OleWalker.cpp
)

# Phase 4: the remaining 23 plugins.
set(DR_PHASE4_PLUGIN_SOURCES
    # Documents & data
    docx/DocxPlugin.cpp
    xlsx/XlsxPlugin.cpp
    pptx/PptxPlugin.cpp
    csv/CsvPlugin.cpp
    # Images
    jpg/JpgPlugin.cpp
    png/PngPlugin.cpp
    gif/GifPlugin.cpp
    webp/WebpPlugin.cpp
    svg/SvgPlugin.cpp
    tif/TifPlugin.cpp
    # Video & audio
    mov/MovPlugin.cpp
    avi/AviPlugin.cpp
    mp3/Mp3Plugin.cpp
    wav/WavPlugin.cpp
    # Web & code
    html/HtmlPlugin.cpp
    css/CssPlugin.cpp
    js/JsPlugin.cpp
    json/JsonPlugin.cpp
    py/PyPlugin.cpp
    # Archives & system
    zip/ZipPlugin.cpp
    rar/RarPlugin.cpp
    exe/ExePlugin.cpp
    iso/IsoPlugin.cpp
    msi/MsiPlugin.cpp
)

# Extended catalog: families added to grow coverage from 25 to ~150 types.
# Each block is one container family; many share a walker in _shared/.
set(DR_EXTENDED_PLUGIN_SOURCES
    # F1: ISO-BMFF (ftyp-based images, audio, video)
    heic/HeicPlugin.cpp
    heif/HeifPlugin.cpp
    avif/AvifPlugin.cpp
    m4a/M4aPlugin.cpp
    m4b/M4bPlugin.cpp
    m4v/M4vPlugin.cpp
    f4v/F4vPlugin.cpp
    threegp/ThreegpPlugin.cpp
    threeg2/Threeg2Plugin.cpp
    cr3/Cr3Plugin.cpp
    jp2/Jp2Plugin.cpp
    jpx/JpxPlugin.cpp

    # F2: TIFF / Exif-IFD (plain TIFF + camera RAW long tail; share _shared/TiffWalker)
    tif/TifPlugin.cpp
    dng/DngPlugin.cpp
    cr2/Cr2Plugin.cpp
    nef/NefPlugin.cpp
    nrw/NrwPlugin.cpp
    arw/ArwPlugin.cpp
    sr2/Sr2Plugin.cpp
    orf/OrfPlugin.cpp
    rw2/Rw2Plugin.cpp
    pef/PefPlugin.cpp
    srw/SrwPlugin.cpp
    raf/RafPlugin.cpp
    x3f/X3fPlugin.cpp
    iiq/IiqPlugin.cpp
)

set(DR_BUILTIN_PLUGIN_SOURCES
    ${DR_SHARED_SOURCES}
    ${DR_PLUGIN_PDF_SOURCES}
    ${DR_PLUGIN_MP4_SOURCES}
    ${DR_PHASE4_PLUGIN_SOURCES}
    ${DR_EXTENDED_PLUGIN_SOURCES}
)

set(DR_BUILTIN_PLUGIN_HEADERS
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/pdf/PdfPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/mp4/Mp4Plugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/_shared/ZipWalker.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/_shared/RiffWalker.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/_shared/IsoBmffWalker.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/_shared/TiffWalker.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/_shared/OleWalker.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/docx/DocxPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/xlsx/XlsxPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/pptx/PptxPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/csv/CsvPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/jpg/JpgPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/png/PngPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/gif/GifPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/webp/WebpPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/svg/SvgPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/mov/MovPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/avi/AviPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/mp3/Mp3Plugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/wav/WavPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/html/HtmlPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/css/CssPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/js/JsPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/json/JsonPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/py/PyPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/zip/ZipPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/rar/RarPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/exe/ExePlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/iso/IsoPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/msi/MsiPlugin.h"
    # Extended catalog headers
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/heic/HeicPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/heif/HeifPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/avif/AvifPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/m4a/M4aPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/m4b/M4bPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/m4v/M4vPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/f4v/F4vPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/threegp/ThreegpPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/threeg2/Threeg2Plugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/cr3/Cr3Plugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/jp2/Jp2Plugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/jpx/JpxPlugin.h"
    # F2: TIFF / Exif-IFD headers
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/tif/TifPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/dng/DngPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/cr2/Cr2Plugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/nef/NefPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/nrw/NrwPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/arw/ArwPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/sr2/Sr2Plugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/orf/OrfPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/rw2/Rw2Plugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/pef/PefPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/srw/SrwPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/raf/RafPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/x3f/X3fPlugin.h"
    "${CMAKE_SOURCE_DIR}/include/DataRecovery/plugins/iiq/IiqPlugin.h"
)

# -----------------------------------------------------------------------------
#  Static plugin library
# -----------------------------------------------------------------------------
if(NOT DATARECOVERY_BUILD_PLUGINS_AS_DLL)
    add_library(DataRecovery_plugins_static STATIC
        ${DR_BUILTIN_PLUGIN_SOURCES}
        ${DR_BUILTIN_PLUGIN_HEADERS}
    )

    target_link_libraries(DataRecovery_plugins_static
        PUBLIC
            DataRecovery_core
    )

    set_target_properties(DataRecovery_plugins_static PROPERTIES
        FOLDER       "DataRecovery/plugins"
        OUTPUT_NAME  "DataRecovery_plugins"
    )

    # Group sources by file type in Visual Studio Solution Explorer.
    foreach(_src IN LISTS DR_BUILTIN_PLUGIN_SOURCES)
        get_filename_component(_dir "${_src}" DIRECTORY)
        source_group("plugins\\${_dir}" FILES "${_src}")
    endforeach()
    foreach(_hdr IN LISTS DR_BUILTIN_PLUGIN_HEADERS)
        get_filename_component(_name "${_hdr}" NAME)
        get_filename_component(_dir  "${_hdr}" DIRECTORY)
        get_filename_component(_dir  "${_dir}"   NAME)
        source_group("plugins\\${_dir}\\headers" FILES "${_hdr}")
    endforeach()

    message(STATUS "DataRecovery: building plugins as STATIC -> DataRecovery_plugins_static")

else()
    # Phase 4 will populate this branch with one add_library(... SHARED) per
    # plugin and the DataRecoveryCreatePlugin export shim. Configuring with
    # the option ON in Phase 2 just emits a notice; nothing is built.
    message(STATUS "DataRecovery: DLL-per-plugin mode requested - Phase 4 feature, no plugin DLLs will be built yet.")
endif()
