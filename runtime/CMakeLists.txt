# MKOD runtime support library.
#
# `mkod_runtime` is the header-only part that the generated C++ includes
# (<mkod/runtime.hpp>).  `mkod_rtlib` is the prebuilt static library that
# implements the platform services (files, threads, sockets, HTTP, GUI,
# graphics) behind a flat C ABI; the .mkod standard library declares those
# functions with `extern "C"` blocks.

add_library(mkod_runtime INTERFACE)
target_include_directories(mkod_runtime INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_library(mkod_rtlib STATIC
    src/rt_core.cpp
    src/rt_time.cpp
    src/rt_fs.cpp
    src/rt_sys.cpp
    src/rt_thread.cpp
    src/rt_net.cpp
    src/rt_http.cpp
    src/rt_json.cpp
    src/rt_gui.cpp
    src/rt_graphics.cpp
    src/rt_browser.cpp
    src/rt_compress.cpp
    src/rt_media.cpp
)
target_link_libraries(mkod_rtlib PRIVATE mkod_runtime)
# MarkK links programs against the static CRT (/MT), so the runtime library must
# use the same runtime flavour or the linker rejects the mismatch (LNK2038).
set_property(TARGET mkod_rtlib PROPERTY MSVC_RUNTIME_LIBRARY
    "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_include_directories(mkod_rtlib PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(mkod_rtlib PRIVATE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mkod_rtlib PRIVATE
    user32 gdi32 ws2_32 winhttp bcrypt advapi32 shell32 ole32 oleaut32
    comctl32 shlwapi psapi opengl32 d3d11 d3d12 dxgi windowscodecs uuid
    Cabinet winmm)

# Keep a copy next to the staged standard library so that a build tree and an
# installed tree both let the driver find the runtime library.
add_custom_command(TARGET mkod_rtlib POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/runtime/lib
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:mkod_rtlib> ${CMAKE_BINARY_DIR}/runtime/lib/
    COMMENT "Staging MKOD runtime library")

add_custom_target(mkod_runtime_headers ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/include"
            "${CMAKE_BINARY_DIR}/runtime/include"
    COMMENT "Staging MKOD runtime headers")

install(TARGETS mkod_rtlib ARCHIVE DESTINATION runtime/lib)
