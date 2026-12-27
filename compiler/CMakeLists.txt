# MarkK 1.0 - the MKOD compiler front-end and driver.

# ---------------------------------------------------------------------------
# Front-end library (diagnostics, lexer, parser, semantics, codegen)
# ---------------------------------------------------------------------------
add_library(mkod_compiler STATIC
    diagnostics/diagnostics.cpp
    lexer/lexer.cpp
    parser/parser.cpp
    modules/module_loader.cpp
    modules/module_graph.cpp
    sema/types.cpp
    sema/sema.cpp
    sema/sema_types.cpp
    sema/sema_check.cpp
    sema/sema_expr.cpp
sema/sema_generics.cpp
    sema/sema_builtins.cpp
    sema/sema_ownership.cpp
    codegen/codegen.cpp
    backend/toolchain.cpp
    backend/native.cpp
)

target_include_directories(mkod_compiler PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(mkod_compiler PUBLIC cxx_std_20)
target_link_libraries(mkod_compiler PUBLIC mkod_runtime)

# The backend shells out to VsDevCmd.bat and needs the runtime headers; bake
# their locations in at configure time (both can be overridden with the
# MKOD_VSDEVCMD / MKOD_RUNTIME_INCLUDE environment variables).
target_compile_definitions(mkod_compiler PRIVATE
    MKOD_VERSION="${PROJECT_VERSION}"
    MKOD_VSDEVCMD_PATH="${MKOD_VSDEVCMD}"
    MKOD_RUNTIME_INCLUDE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../runtime/include"
    MKOD_STD_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../std"
)

# ---------------------------------------------------------------------------
# markk : the command line driver
# ---------------------------------------------------------------------------
add_executable(markk
    driver/main.cpp
    driver/format.cpp
    driver/lsp.cpp
    driver/project.cpp
)

target_link_libraries(markk PRIVATE mkod_compiler)

target_compile_definitions(markk PRIVATE
    MKOD_VERSION="${PROJECT_VERSION}"
    MKOD_VSDEVCMD_PATH="${MKOD_VSDEVCMD}"
    MKOD_STD_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../std"
)

if(MSVC)
    set_target_properties(markk PROPERTIES
        LINK_FLAGS "/INCREMENTAL:NO")
endif()
