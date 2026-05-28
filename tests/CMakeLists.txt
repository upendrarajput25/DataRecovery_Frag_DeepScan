# =============================================================================
#  tests/CMakeLists.txt
#
#  Phase 6 unit tests. Built only when DATARECOVERY_BUILD_TESTS=ON.
# =============================================================================

add_executable(DataRecoveryTests
    test_main.cpp
)

target_link_libraries(DataRecoveryTests
    PRIVATE
        DataRecovery_core
)

# The plugin static lib is linked with /WHOLEARCHIVE so the static
# initialisers register all 25 plugins before main() runs.
if(NOT DATARECOVERY_BUILD_PLUGINS_AS_DLL AND TARGET DataRecovery_plugins_static)
    target_link_libraries(DataRecoveryTests PRIVATE DataRecovery_plugins_static)
    if(MSVC)
        target_link_options(DataRecoveryTests PRIVATE
            "/WHOLEARCHIVE:$<TARGET_FILE_NAME:DataRecovery_plugins_static>")
    endif()
endif()

set_target_properties(DataRecoveryTests PROPERTIES
    FOLDER "DataRecovery"
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>"
)

add_test(NAME DataRecoveryTests COMMAND DataRecoveryTests)
