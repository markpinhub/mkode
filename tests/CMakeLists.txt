# Unit tests for the MarkK front-end (lexer, parser, semantics, codegen).

# MKOD 1.0.6: building the test suite always rebuilds the runtime library and the
# runtime DLL together (they share one object library). The native backend
# imports runtime helpers from mkod_rt.dll, so a stale DLL next to the compiler
# made the tests run an old runtime while mkod_rtlib.lib was already fresh.
add_custom_target(mkod_test_runtime ALL DEPENDS mkod_rtlib mkod_rt)

add_executable(mkod_tests
    test_main.cpp
    test_lexer.cpp
    test_parser.cpp
    test_sema.cpp
    test_codegen.cpp
)

target_link_libraries(mkod_tests PRIVATE mkod_compiler)

add_test(NAME mkod_unit COMMAND mkod_tests)

add_test(NAME repo_layout
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_SOURCE_DIR}/scripts/check_repo_layout.ps1
        -Root ${CMAKE_SOURCE_DIR})

# MKOD 1.0.7: the committed shader header must still be exactly what the shipped
# translators build from tools/shader/scene.hlsl, and the script must find its
# shader, its tools and the header on its own - that is what makes the installed
# copy in <MKOD>\tools\shader work without the source tree or the Windows SDK.
add_test(NAME mkod_shader_translate_check
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_SOURCE_DIR}/tools/shader/translate_shaders.ps1
        -Check)
set_tests_properties(mkod_shader_translate_check PROPERTIES TIMEOUT 120)
# Integration tests: drive the real markk driver over fixture files.
add_test(NAME mkod_cli_check_hello
    COMMAND $<TARGET_FILE:markk> check -q ${CMAKE_CURRENT_SOURCE_DIR}/integration/hello.mkod)

add_test(NAME mkod_cli_check_program
    COMMAND $<TARGET_FILE:markk> check -q ${CMAKE_CURRENT_SOURCE_DIR}/integration/program.mkod)

add_test(NAME mkod_cli_check_type_error
    COMMAND $<TARGET_FILE:markk> check -q ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/type_error.mkod)
set_tests_properties(mkod_cli_check_type_error PROPERTIES WILL_FAIL TRUE)

add_test(NAME mkod_cli_tokens_hello
    COMMAND $<TARGET_FILE:markk> tokens -q ${CMAKE_CURRENT_SOURCE_DIR}/integration/hello.mkod)

add_test(NAME mkod_cli_ast_hello
    COMMAND $<TARGET_FILE:markk> ast -q ${CMAKE_CURRENT_SOURCE_DIR}/integration/hello.mkod)

add_test(NAME mkod_cli_emit_cpp
    COMMAND $<TARGET_FILE:markk> emit-cpp ${CMAKE_CURRENT_SOURCE_DIR}/integration/hello.mkod
            --cache-dir ${CMAKE_BINARY_DIR}/emit-cpp)
set_tests_properties(mkod_cli_emit_cpp PROPERTIES
    PASS_REGULAR_EXPRESSION "hello\\.gen\\.cpp")

add_test(NAME mkod_cli_missing_module
    COMMAND $<TARGET_FILE:markk> check -q ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/missing_module.mkod)
set_tests_properties(mkod_cli_missing_module PROPERTIES WILL_FAIL TRUE)

add_test(NAME mkod_cli_bad_syntax_fails
    COMMAND $<TARGET_FILE:markk> check -q ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/bad_syntax.mkod)
set_tests_properties(mkod_cli_bad_syntax_fails PROPERTIES WILL_FAIL TRUE)

# Driver contract: help/version succeed, misuse fails with a non-zero status.
add_test(NAME mkod_cli_help
    COMMAND $<TARGET_FILE:markk> --help)

add_test(NAME mkod_cli_version
    COMMAND $<TARGET_FILE:markk> --version)

add_test(NAME mkod_cli_no_args
    COMMAND $<TARGET_FILE:markk>)
set_tests_properties(mkod_cli_no_args PROPERTIES WILL_FAIL TRUE)

add_test(NAME mkod_cli_unknown_command
    COMMAND $<TARGET_FILE:markk> frobnicate ${CMAKE_CURRENT_SOURCE_DIR}/integration/hello.mkod)
set_tests_properties(mkod_cli_unknown_command PROPERTIES WILL_FAIL TRUE)

add_test(NAME mkod_cli_missing_file
    COMMAND $<TARGET_FILE:markk> check ${CMAKE_CURRENT_SOURCE_DIR}/integration/does_not_exist.mkod)
set_tests_properties(mkod_cli_missing_file PROPERTIES WILL_FAIL TRUE)

add_test(NAME mkod_cli_fmt_check
    COMMAND $<TARGET_FILE:markk> fmt --check ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/formatted.mkod)

add_test(NAME mkod_cli_fmt_dir
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_fmt_dir.ps1
        -Markk $<TARGET_FILE:markk>
        -Examples ${CMAKE_SOURCE_DIR}/examples
        -Tests ${CMAKE_CURRENT_SOURCE_DIR}
        -WorkDir ${CMAKE_BINARY_DIR}/fmt-dir-tests)

add_test(NAME mkod_cli_lsp_initialize
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_lsp.ps1
        -Markk $<TARGET_FILE:markk>)

add_test(NAME mkod_cli_test_single_file
    COMMAND $<TARGET_FILE:markk> test ${CMAKE_CURRENT_SOURCE_DIR}/integration/hello.mkod
        --cache-dir ${CMAKE_BINARY_DIR}/single-test-cache
        --report ${CMAKE_BINARY_DIR}/single-test-report.md)

add_test(NAME mkod_cli_clean
    COMMAND $<TARGET_FILE:markk> clean --cache-dir ${CMAKE_BINARY_DIR}/clean-test-cache -q)

add_test(NAME mkod_cli_warnings
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_warnings.ps1
        -Markk $<TARGET_FILE:markk>
        -Fixtures ${CMAKE_CURRENT_SOURCE_DIR}/integration)

add_test(NAME mkod_cli_suggestions
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_suggestions.ps1
        -Markk $<TARGET_FILE:markk>
        -Fixtures ${CMAKE_CURRENT_SOURCE_DIR}/integration)

# MKOD 1.0.6: `include_text("path")` - MK2042 / MK2043 and a valid include.
add_test(NAME mkod_cli_include_text
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_include_text.ps1
        -Markk $<TARGET_FILE:markk>
        -Fixtures ${CMAKE_CURRENT_SOURCE_DIR}/integration)
set_tests_properties(mkod_cli_include_text PROPERTIES
    PASS_REGULAR_EXPRESSION "include_text OK")

# MKOD 1.0.6: `ref T` parameters - a temporary is MK3012, a `ref` binding MK3017.
add_test(NAME mkod_cli_ref_params
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_ref_params.ps1
        -Markk $<TARGET_FILE:markk>
        -WorkDir ${CMAKE_BINARY_DIR}/ref-params)
set_tests_properties(mkod_cli_ref_params PROPERTIES
    PASS_REGULAR_EXPRESSION "ref_params OK")

# MKOD 1.0.6 stage 5: `markk editors list|install|remove` on fake editor folders.
add_test(NAME mkod_cli_editors
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_editors.ps1
        -Markk $<TARGET_FILE:markk>
        -RepoRoot ${CMAKE_SOURCE_DIR}
        -WorkDir ${CMAKE_BINARY_DIR}/editors-test)
set_tests_properties(mkod_cli_editors PROPERTIES
    PASS_REGULAR_EXPRESSION "editors OK")

add_test(NAME mkod_cli_templates
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_templates.ps1
        -Markk $<TARGET_FILE:markk>
        -WorkDir ${CMAKE_BINARY_DIR}/template-tests)

add_test(NAME mkod_cli_unicode_path
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_unicode_path.ps1
        -Markk $<TARGET_FILE:markk>
        -Source ${CMAKE_SOURCE_DIR}/examples/hello.mkod
        -WorkDir ${CMAKE_BINARY_DIR}/unicode-path
        -Std ${CMAKE_SOURCE_DIR}/std)

# ---------------------------------------------------------------------------
# Version switching: the mkod dispatcher, the installer and the extension's
# version-selection logic. mkod_probe.exe is a test double for markk.exe that
# prints its version and arguments.
# ---------------------------------------------------------------------------
add_executable(mkod_probe ${CMAKE_CURRENT_SOURCE_DIR}/versioning/probe.cpp)
set_target_properties(mkod_probe PROPERTIES CXX_STANDARD 17)

add_test(NAME mkod_versions_dispatch
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/versioning/test_versioning.ps1
        -Shim $<TARGET_FILE:mkod_shim> -Probe $<TARGET_FILE:mkod_probe>)

add_test(NAME mkod_versions_extension
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/versioning/run_vscode_tests.ps1
        -Test ${CMAKE_SOURCE_DIR}/extensions/vscode/test/versioning.test.js)
set_tests_properties(mkod_versions_extension PROPERTIES SKIP_RETURN_CODE 77)

add_test(NAME mkod_extension_package_check
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/versioning/run_vscode_tests.ps1
        -Test ${CMAKE_SOURCE_DIR}/extensions/vscode/scripts/check-package.js)
set_tests_properties(mkod_extension_package_check PROPERTIES SKIP_RETURN_CODE 77)

add_test(NAME mkod_extension_activation
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/versioning/run_vscode_tests.ps1
        -Test ${CMAKE_SOURCE_DIR}/extensions/vscode/test/activation.test.js)
set_tests_properties(mkod_extension_activation PROPERTIES SKIP_RETURN_CODE 77)

set(MKOD_VSIX ${CMAKE_SOURCE_DIR}/dist/mkod-${PROJECT_VERSION}/extensions/vscode/mkod-${PROJECT_VERSION}.vsix)
if(EXISTS "${MKOD_VSIX}")
    add_test(NAME mkod_extension_vsix_check
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/versioning/run_vscode_tests.ps1
            -Test ${CMAKE_SOURCE_DIR}/extensions/vscode/scripts/check-package.js
            -Vsix "${MKOD_VSIX}")
    set_tests_properties(mkod_extension_vsix_check PROPERTIES SKIP_RETURN_CODE 77)
endif()

# The installer under test follows the project version (MKOD 1.0.6).
set(MKOD_SETUP_EXE ${CMAKE_SOURCE_DIR}/dist/MKOD-${PROJECT_VERSION}-Setup.exe)
if(EXISTS "${MKOD_SETUP_EXE}")
    add_test(NAME mkod_versions_installer
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/versioning/test_installer_versions.ps1
            -Setup ${MKOD_SETUP_EXE}
            -Shim $<TARGET_FILE:mkod_shim> -Probe $<TARGET_FILE:mkod_probe>)
    add_test(NAME mkod_extension_installer_cleanup
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/versioning/test_installer_extension_cleanup.ps1
            -Setup ${MKOD_SETUP_EXE})
    add_test(NAME mkod_installer_unicode_path
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/versioning/test_installer_unicode_path.ps1
            -Setup ${MKOD_SETUP_EXE}
            -Source ${CMAKE_SOURCE_DIR}/examples/hello.mkod)
    # MKOD 1.0.6: component selection (--components) and editor selection
    # (--editors) of the installer.
    add_test(NAME mkod_installer_selection
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/versioning/test_installer_selection.ps1
            -Setup ${MKOD_SETUP_EXE})
endif()

add_test(NAME mkod_versions_real
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_CURRENT_SOURCE_DIR}/versioning/test_real_versions.ps1
        -Shim $<TARGET_FILE:mkod_shim>
        -Source ${CMAKE_SOURCE_DIR}/examples/hello.mkod)
set_tests_properties(mkod_versions_real PROPERTIES SKIP_RETURN_CODE 77)

# ---------------------------------------------------------------------------
# End-to-end: emit C++, compile with MSVC and run the result. Only registered
# when the Visual Studio developer environment was found at configure time.
# ---------------------------------------------------------------------------
if(MKOD_VSDEVCMD)
    function(mkod_add_e2e_test name source expected)
        add_test(NAME ${name}
            COMMAND ${CMAKE_COMMAND}
                -DMARKK=$<TARGET_FILE:markk>
                -DSOURCE=${source}
                -DWORK=${CMAKE_BINARY_DIR}/e2e/${name}
                -DEXPECT_OUTPUT=${expected}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/build_and_run.cmake)
        set_tests_properties(${name} PROPERTIES
            PASS_REGULAR_EXPRESSION "end-to-end build")
    endfunction()

    # Build and run the same program with the native AND the MSVC backend and
    # require identical output (plus an expected marker). MKOD 1.0.5.
    # Optional: 4th argument = file used as stdin, 5th = "pipe" to feed stdin
    # through a pipe instead of a file redirection.
    function(mkod_add_both_test name source expected)
        set(extra_args "")
        if(ARGC GREATER 3 AND NOT "${ARGV3}" STREQUAL "")
            list(APPEND extra_args -InputFile "${ARGV3}")
        endif()
        if(ARGC GREATER 4 AND "${ARGV4}" STREQUAL "pipe")
            list(APPEND extra_args -PipeInput)
        endif()
        add_test(NAME ${name}
            COMMAND powershell -NoProfile -ExecutionPolicy Bypass
                -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/both_backends.ps1
                -Markk $<TARGET_FILE:markk>
                -Source ${source}
                -WorkDir ${CMAKE_BINARY_DIR}/both/${name}
                -Expect "${expected}"
                ${extra_args})
        set_tests_properties(${name} PROPERTIES
            PASS_REGULAR_EXPRESSION "both-backends OK")
    endfunction()

    mkod_add_both_test(mkod_both_import_all
        ${CMAKE_CURRENT_SOURCE_DIR}/std/import_all_test.mkod "all_import_ok=true")
    mkod_add_both_test(mkod_both_name_shadow
        ${CMAKE_CURRENT_SOURCE_DIR}/std/name_shadow_test.mkod "name_shadow_ok=true")
    mkod_add_both_test(mkod_both_name_shadow_math
        ${CMAKE_CURRENT_SOURCE_DIR}/std/name_shadow_math_test.mkod "name_shadow_math_ok=true")
    mkod_add_both_test(mkod_both_generics
        ${CMAKE_CURRENT_SOURCE_DIR}/std/generics_test.mkod "generics_ok=true")
    mkod_add_both_test(mkod_both_interfaces
        ${CMAKE_CURRENT_SOURCE_DIR}/std/interface_test.mkod "interface_ok=true")
    mkod_add_both_test(mkod_both_match_expr
        ${CMAKE_CURRENT_SOURCE_DIR}/std/match_expr_test.mkod "match_expr_ok=true")
    mkod_add_both_test(mkod_both_defer
        ${CMAKE_CURRENT_SOURCE_DIR}/std/defer_test.mkod "defer_ok=true")
    mkod_add_both_test(mkod_both_closure
        ${CMAKE_CURRENT_SOURCE_DIR}/std/closure_test.mkod "closure_ok=true")
    mkod_add_both_test(mkod_both_ptr_local
        ${CMAKE_CURRENT_SOURCE_DIR}/std/ptr_local_test.mkod "ptr_local_ok=true")
    mkod_add_both_test(mkod_both_ptr_index
        ${CMAKE_CURRENT_SOURCE_DIR}/std/ptr_index_test.mkod "ptr_index_ok=true")
    mkod_add_both_test(mkod_both_ptr_struct
        ${CMAKE_CURRENT_SOURCE_DIR}/std/ptr_struct_test.mkod "ptr_struct_ok=true")
    mkod_add_both_test(mkod_both_option_result
        ${CMAKE_CURRENT_SOURCE_DIR}/std/option_result_test.mkod "option_result_ok=true")
    mkod_add_both_test(mkod_both_async
        ${CMAKE_CURRENT_SOURCE_DIR}/std/async_test.mkod "async_ok=true")
    # MKOD 1.0.6 stage 3: std.webview - a hidden WebView2 window, the bridge
    # script, the page messages and the window events.
    mkod_add_both_test(mkod_both_webview
        ${CMAKE_CURRENT_SOURCE_DIR}/std/webview_test.mkod "webview_ok=true")
    mkod_add_both_test(mkod_both_io_input
        ${CMAKE_CURRENT_SOURCE_DIR}/std/io_input_test.mkod "io_input_ok=true"
        ${CMAKE_CURRENT_SOURCE_DIR}/std/data/io_input.txt)
    mkod_add_both_test(mkod_both_io_input_pipe
        ${CMAKE_CURRENT_SOURCE_DIR}/std/io_input_test.mkod "io_input_ok=true"
        ${CMAKE_CURRENT_SOURCE_DIR}/std/data/io_input.txt pipe)
    mkod_add_both_test(mkod_both_io_key
        ${CMAKE_CURRENT_SOURCE_DIR}/std/io_key_test.mkod "io_key_ok=true"
        ${CMAKE_CURRENT_SOURCE_DIR}/std/data/key_input.txt)
    mkod_add_both_test(mkod_both_term_poll
        ${CMAKE_CURRENT_SOURCE_DIR}/std/term_poll_test.mkod "term_poll_ok=true")
    mkod_add_both_test(mkod_both_term_progress
        ${CMAKE_CURRENT_SOURCE_DIR}/std/term_progress_test.mkod "term_progress_ok=true")
    mkod_add_both_test(mkod_both_p2_desktop
        ${CMAKE_CURRENT_SOURCE_DIR}/std/p2_desktop_test.mkod "p2_desktop_ok=true")
    mkod_add_both_test(mkod_both_zip_folder
        ${CMAKE_CURRENT_SOURCE_DIR}/system/zip_folder_test.mkod "zip_folder_ok=true")
    mkod_add_both_test(mkod_both_ws_headers
        ${CMAKE_CURRENT_SOURCE_DIR}/web/websocket_headers_test.mkod "ws_headers_ok=true")
    mkod_add_both_test(mkod_both_devices
        ${CMAKE_CURRENT_SOURCE_DIR}/std/devices_test.mkod "devices_ok=true")
    mkod_add_both_test(mkod_both_math
        ${CMAKE_CURRENT_SOURCE_DIR}/std/math_test.mkod "math_ok=true")
    mkod_add_both_test(mkod_both_print_line
        ${CMAKE_CURRENT_SOURCE_DIR}/std/print_line_test.mkod "print_line_ok=true")
    mkod_add_both_test(mkod_both_enum_cast
        ${CMAKE_CURRENT_SOURCE_DIR}/std/enum_cast_test.mkod "enum_cast_ok=true")
    mkod_add_both_test(mkod_both_enum_payload
        ${CMAKE_CURRENT_SOURCE_DIR}/std/enum_payload_test.mkod "enum_payload_ok=true")
    mkod_add_both_test(mkod_both_file
        ${CMAKE_CURRENT_SOURCE_DIR}/std/file_test.mkod "file_ok=true")
    mkod_add_both_test(mkod_both_str_escape
        ${CMAKE_CURRENT_SOURCE_DIR}/std/str_escape_test.mkod "str_escape_ok=true")
    mkod_add_both_test(mkod_both_memory
        ${CMAKE_CURRENT_SOURCE_DIR}/std/memory_test.mkod "memory_ok=true")
    # MKOD 1.0.6 stage 2: `move(x)` hands a value over and empties the source.
    mkod_add_both_test(mkod_both_move
        ${CMAKE_CURRENT_SOURCE_DIR}/std/move_test.mkod "move_ok=true")
    # MKOD 1.0.6: `ref T` parameters write through to the caller's variable.
    mkod_add_both_test(mkod_both_ref
        ${CMAKE_CURRENT_SOURCE_DIR}/std/ref_test.mkod "ref_ok=true")
    # MKOD 1.0.6: `include_text("path")` - the text of a file read at compile time.
    mkod_add_both_test(mkod_both_include_text
        ${CMAKE_CURRENT_SOURCE_DIR}/std/include_text_test.mkod "include_text_ok=true")
    # MKOD 1.0.6 stage 3: `Box<T>`, `Rc<T>` and `Weak<T>`.
    mkod_add_both_test(mkod_both_box_rc
        ${CMAKE_CURRENT_SOURCE_DIR}/std/box_rc_test.mkod "box_rc_ok=true")
    # MKOD 1.0.6: interpolation parts and call arguments evaluate left to right
    # on both backends (function, method, constructor, closure, operator).
    mkod_add_both_test(mkod_both_eval_order
        ${CMAKE_CURRENT_SOURCE_DIR}/std/eval_order_test.mkod "eval_order_ok=true")

    # MKOD 1.0.6: a loop that builds and drops values must keep the number of
    # live heap objects flat (see `markk run --memory-report`).
    add_test(NAME mkod_memory_report
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/memory_report.ps1
            -Markk $<TARGET_FILE:markk>
            -Source ${CMAKE_CURRENT_SOURCE_DIR}/integration/memory_report.mkod
            -WorkDir ${CMAKE_BINARY_DIR}/memory-report)
    set_tests_properties(mkod_memory_report PROPERTIES
        PASS_REGULAR_EXPRESSION "memory-report OK")

    # MKOD 1.0.7: `&local` handed to an extern "C" call is a borrow, so the
    # binding is still released (1000 calls, native `--memory-report`) and the
    # MSVC backend prints the same result without a double free.
    add_test(NAME mkod_extern_out_arg
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/extern_out_arg.ps1
            -Markk $<TARGET_FILE:markk>
            -Source ${CMAKE_CURRENT_SOURCE_DIR}/integration/extern_out_arg.mkod
            -WorkDir ${CMAKE_BINARY_DIR}/extern-out-arg)
    set_tests_properties(mkod_extern_out_arg PROPERTIES
        PASS_REGULAR_EXPRESSION "extern-out-arg OK")

    mkod_add_e2e_test(mkod_e2e_hello
        ${CMAKE_SOURCE_DIR}/examples/hello.mkod "Hello, MKOD!")
    mkod_add_e2e_test(mkod_e2e_fibonacci
        ${CMAKE_SOURCE_DIR}/examples/fibonacci.mkod "55")
    mkod_add_e2e_test(mkod_e2e_program
        ${CMAKE_CURRENT_SOURCE_DIR}/integration/program.mkod "sum=10")
    mkod_add_e2e_test(mkod_e2e_math
        ${CMAKE_CURRENT_SOURCE_DIR}/integration/math_demo.mkod "pi=3.141593")

    add_test(NAME mkod_dll_dependencies_static
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/check_dll_dependencies.ps1
            -Markk $<TARGET_FILE:markk>
            -Source ${CMAKE_SOURCE_DIR}/examples/hello.mkod
            -WorkDir ${CMAKE_BINARY_DIR}/dllcheck-static
            -LinkMode static)
    add_test(NAME mkod_dll_dependencies_dll
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/check_dll_dependencies.ps1
            -Markk $<TARGET_FILE:markk>
            -Source ${CMAKE_SOURCE_DIR}/examples/hello.mkod
            -WorkDir ${CMAKE_BINARY_DIR}/dllcheck-dll
            -LinkMode dll -AllowRuntimeDll)

    add_test(NAME mkod_native_matches_msvc_hello
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/native_compare.ps1
            -Markk $<TARGET_FILE:markk>
            -Source ${CMAKE_CURRENT_SOURCE_DIR}/native/hello.mkod
            -WorkDir ${CMAKE_BINARY_DIR}/native-compare-hello)
    add_test(NAME mkod_native_matches_msvc_basic
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/native_compare.ps1
            -Markk $<TARGET_FILE:markk>
            -Source ${CMAKE_CURRENT_SOURCE_DIR}/native/basic.mkod
            -WorkDir ${CMAKE_BINARY_DIR}/native-compare-basic)
    add_test(NAME mkod_native_matches_msvc_extern_dll
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/native_compare.ps1
            -Markk $<TARGET_FILE:markk>
            -Source ${CMAKE_CURRENT_SOURCE_DIR}/native/extern_dll.mkod
            -WorkDir ${CMAKE_BINARY_DIR}/native-compare-extern)
    add_test(NAME mkod_native_matches_msvc_program
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/native_compare.ps1
            -Markk $<TARGET_FILE:markk>
            -Source ${CMAKE_CURRENT_SOURCE_DIR}/integration/program.mkod
            -WorkDir ${CMAKE_BINARY_DIR}/native-compare-program)
    # MKOD 1.0.7: a `return` of an element of a local array (or a field of a
    # local struct) must hand the caller a copy, not a pointer into the binding
    # the function releases on exit.
    mkod_add_both_test(mkod_both_return_view_of_local
        ${CMAKE_CURRENT_SOURCE_DIR}/native/string_view.mkod "view-of-local-ok")
    add_test(NAME mkod_dependencies
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_SOURCE_DIR}/scripts/check_dependencies.ps1
            -Markk $<TARGET_FILE:markk>
            -Shim $<TARGET_FILE:mkod_shim>
            -RuntimeDll ${CMAKE_BINARY_DIR}/runtime/mkod_rt.dll
            -Source ${CMAKE_SOURCE_DIR}/examples/hello.mkod
            -WorkDir ${CMAKE_BINARY_DIR}/dependencies)

    add_test(NAME mkod_pe_resources
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_pe_resources.ps1
            -Markk $<TARGET_FILE:markk>
            -Source ${CMAKE_SOURCE_DIR}/examples/hello.mkod
            -WorkDir ${CMAKE_BINARY_DIR}/pe-resources)
    add_test(NAME mkod_native_cache
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_native_cache.ps1
            -Markk $<TARGET_FILE:markk>
            -Source ${CMAKE_SOURCE_DIR}/examples/hello.mkod
            -WorkDir ${CMAKE_BINARY_DIR}/native-cache)
    add_test(NAME mkod_panic_location
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_panic_location.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/panic-location)
    add_test(NAME mkod_strict_ownership
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_strict_ownership.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/strict-ownership)
    add_test(NAME mkod_incremental
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_incremental.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/incremental)
    add_test(NAME mkod_debug_map
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_debug_map.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/debug-map)

    add_test(NAME mkod_parity_all
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_SOURCE_DIR}/scripts/parity.ps1
            -Markk $<TARGET_FILE:markk>
            -TestsDir ${CMAKE_CURRENT_SOURCE_DIR}
            -WorkDir ${CMAKE_BINARY_DIR}/parity)
    # 88 test programs, each built twice (native + MSVC) and run: on a laptop
    # the whole pass takes about 15 minutes, so the timeout leaves room for a
    # busy machine (MKOD 1.0.7 grew the suite from 62 to 88 programs).
    set_tests_properties(mkod_parity_all PROPERTIES TIMEOUT 1800)

    mkod_add_e2e_test(mkod_e2e_p2_text
        ${CMAKE_CURRENT_SOURCE_DIR}/std/p2_text_test.mkod "p2_text_ok=true")
    mkod_add_e2e_test(mkod_e2e_p2_crypto
        ${CMAKE_CURRENT_SOURCE_DIR}/std/p2_crypto_test.mkod "p2_crypto_ok=true")
    mkod_add_e2e_test(mkod_e2e_p2_system
        ${CMAKE_CURRENT_SOURCE_DIR}/std/p2_system_test.mkod "p2_system_ok=true")
    mkod_add_e2e_test(mkod_e2e_compress
        ${CMAKE_CURRENT_SOURCE_DIR}/std/compress_test.mkod "compress_ok=true")
    mkod_add_e2e_test(mkod_e2e_regex
        ${CMAKE_CURRENT_SOURCE_DIR}/std/regex_test.mkod "regex_ok=true")
    mkod_add_e2e_test(mkod_e2e_websocket
        ${CMAKE_CURRENT_SOURCE_DIR}/web/websocket_test.mkod "websocket_ok=true")
    mkod_add_e2e_test(mkod_e2e_websocket_server
        ${CMAKE_CURRENT_SOURCE_DIR}/web/websocket_server_test.mkod "websocket_server_ok=true")
    mkod_add_e2e_test(mkod_e2e_zip
        ${CMAKE_CURRENT_SOURCE_DIR}/system/zip_test.mkod "zip_ok=true")
    # MKOD 1.0.6 stage 4: std.webview in a real WebView2 window of the program's
    # own - visible window, own title and icon, DevTools, the bridge script and
    # the round trip. The program skips itself (exit code 0) on a machine
    # without the WebView2 runtime; a failure is a non-zero exit code.
    mkod_add_e2e_test(mkod_e2e_webview_window
        ${CMAKE_CURRENT_SOURCE_DIR}/system/webview_window_test.mkod "")
    mkod_add_e2e_test(mkod_e2e_std_audit
        ${CMAKE_CURRENT_SOURCE_DIR}/std/std_audit_test.mkod "std_audit_ok=true")
    # MKOD 1.0.7 stage 4: std.app in a real WebView2 window - the page calls
    # commands, the program answers, refuses a command it never allowed, serves
    # an embedded resource, sends an event back and reads its settings file.
    mkod_add_e2e_test(mkod_e2e_app_framework
        ${CMAKE_CURRENT_SOURCE_DIR}/system/app_framework_test.mkod "app_ok=true")
    # MKOD 1.0.7: a page message that arrives while App.run drains the window's
    # informative events must be served, not dropped - the page invokes 25 times
    # in a chain, so one lost message breaks it.
    mkod_add_e2e_test(mkod_e2e_app_bridge_chain
        ${CMAKE_CURRENT_SOURCE_DIR}/system/app_bridge_chain_test.mkod "app_chain_ok=true")
    # MKOD 1.0.7: std.tray - the single-instance lock (a second copy of the
    # program must report busy), autostart through the Run key, the tray icon.
    mkod_add_e2e_test(mkod_e2e_tray
        ${CMAKE_CURRENT_SOURCE_DIR}/system/tray_test.mkod "tray_ok=true")
    add_test(NAME mkod_zip_interop
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_zip_interop.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/zip-interop)
    # MKOD 1.0.7: std.gfx3d renders the same scene with every backend that can
    # start (Direct3D 11, Direct3D 12, Vulkan, OpenGL) and compares the pixels
    # read back from the target - clear colour, camera and model matrix, depth,
    # texture, cube/plane, an OBJ file, a custom buffer and a shader pack.
    add_test(NAME mkod_gfx3d
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_gfx3d.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/gfx3d)
    set_tests_properties(mkod_gfx3d PROPERTIES TIMEOUT 300)
    # MKOD 1.0.7: std.imgui - Dear ImGui on an invisible std.gfx3d device with
    # every backend that can start, every kind of widget, the pixels read back
    # and the values passed by reference, plus a thousand frames through
    # `markk run --memory-report` that must leave the counters flat.
    add_test(NAME mkod_imgui
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_imgui.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/imgui)
    set_tests_properties(mkod_imgui PROPERTIES TIMEOUT 600)
    # MKOD 1.0.7: std.assets - PNG/JPEG images through stb_image and glTF 2.0
    # models through cgltf, the asynchronous load jobs, and a glTF primitive
    # drawn with the image of the file on every backend that can start. Built
    # with the native backend, the MSVC backend (static runtime) and the MSVC
    # backend (runtime DLL).
    add_test(NAME mkod_assets
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_assets.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/assets)
    set_tests_properties(mkod_assets PROPERTIES TIMEOUT 900)
    # MKOD 1.0.7: the lighting additions of std.gfx3d - the physically based
    # path (GGX direct lighting, metallic-roughness, emissive), the point
    # lights of both paths, frustum culling, gfx3d.Batch and gfx3d.Particles,
    # on every backend that can start, built by the native and the MSVC backend.
    add_test(NAME mkod_gfx3d_pbr
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_gfx3d_pbr.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/gfx3d-pbr)
    set_tests_properties(mkod_gfx3d_pbr PROPERTIES TIMEOUT 600)
    # MKOD 1.0.7: the graphics stage - shadows, the skybox, GPU skinning and the
    # HDR post-processing chain (tonemap, bloom, FXAA) on every backend that can
    # start: the pixels are read back and checked against the expected values.
    add_test(NAME mkod_gfx3d_stage
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_gfx3d_stage.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/gfx3d-stage)
    set_tests_properties(mkod_gfx3d_stage PROPERTIES TIMEOUT 300)
    # MKOD 1.0.7: the real window of every backend - a green skybox with a red
    # quad captured from the screen, so an empty (black or blank) window fails.
    add_test(NAME mkod_gfx3d_window
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_gfx3d_window.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/gfx3d-window)
    set_tests_properties(mkod_gfx3d_window PROPERTIES TIMEOUT 300)
    # MKOD 1.0.7: std.audio - the miniaudio engine: WAV decoding and the length
    # of the clip, the mixer (a clip overlapping with itself), the loop, the 3D
    # position and the errors of a missing file and of a file that is not audio.
    # Built with the native backend, the MSVC backend (static) and the MSVC
    # backend (runtime DLL).
    add_test(NAME mkod_audio
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_audio.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/audio)
    set_tests_properties(mkod_audio PROPERTIES TIMEOUT 600)
    # MKOD 1.0.7: std.physics - the in-house rigid-body solver: bodies falling
    # and resting on a floor, a stack, raycasts, a trigger volume and the
    # character move against a wall, built by the native backend, the MSVC
    # backend (static) and the MSVC backend (runtime DLL).
    add_test(NAME mkod_physics
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_physics.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/physics)
    set_tests_properties(mkod_physics PROPERTIES TIMEOUT 600)
    # MKOD 1.0.7: std.engine - the game-facing layer over gfx3d, physics, json
    # and devices: Transform drawn on every backend with the pixels read back,
    # Scene draw and JSON save/load, Camera, InputMap and FixedStep, built by
    # the native backend, the MSVC backend (static) and the MSVC backend
    # (runtime DLL).
    add_test(NAME mkod_engine
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_engine.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/engine)
    set_tests_properties(mkod_engine PROPERTIES TIMEOUT 600)
    # MKOD 1.0.7: std.multiplayer - ENet hosts, the wire format and its
    # validation, replication, prediction, interpolation and RPCs in one
    # process, then a dedicated server, a relay with 15 % packet loss and 40 ms
    # delay, two clients behind it and garbage at the port.
    add_test(NAME mkod_multiplayer
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_multiplayer.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/multiplayer)
    set_tests_properties(mkod_multiplayer PROPERTIES TIMEOUT 600)
    # MKOD 1.0.7: the editor - std.editor's document (selection, transforms,
    # components, parenting, deleting, model import, play mode, save/load,
    # prefab export) on native, MSVC static and MSVC DLL, and examples\editor.mkod
    # opening its Dear ImGui window and drawing a few frames.
    add_test(NAME mkod_editor
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_editor.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/editor)
    set_tests_properties(mkod_editor PROPERTIES TIMEOUT 600)
    # MKOD 1.0.7: the two-player 3D game - a host (server and player 1 in one
    # window) and a join (player 2 over ENet) playing the same arena: the
    # inputs of the join reach the host, the snapshots come back.
    add_test(NAME mkod_game
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_game.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/game)
    set_tests_properties(mkod_game PROPERTIES TIMEOUT 600)
else()
    message(STATUS "MKOD: VsDevCmd not found; skipping end-to-end build tests")
endif()
