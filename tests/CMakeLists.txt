# Unit tests for the MarkK front-end (lexer, parser, semantics, codegen).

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

set(MKOD_VSIX ${CMAKE_SOURCE_DIR}/dist/mkod-1.0.3/extensions/vscode/mkod-1.0.3.vsix)
if(EXISTS "${MKOD_VSIX}")
    add_test(NAME mkod_extension_vsix_check
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/versioning/run_vscode_tests.ps1
            -Test ${CMAKE_SOURCE_DIR}/extensions/vscode/scripts/check-package.js
            -Vsix "${MKOD_VSIX}")
    set_tests_properties(mkod_extension_vsix_check PROPERTIES SKIP_RETURN_CODE 77)
endif()

set(MKOD_SETUP_EXE ${CMAKE_SOURCE_DIR}/dist/MKOD-1.0.3-Setup.exe)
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
    set_tests_properties(mkod_parity_all PROPERTIES TIMEOUT 900)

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
    mkod_add_e2e_test(mkod_e2e_std_audit
        ${CMAKE_CURRENT_SOURCE_DIR}/std/std_audit_test.mkod "std_audit_ok=true")
    add_test(NAME mkod_zip_interop
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_zip_interop.ps1
            -Markk $<TARGET_FILE:markk>
            -WorkDir ${CMAKE_BINARY_DIR}/zip-interop)
else()
    message(STATUS "MKOD: VsDevCmd not found; skipping end-to-end build tests")
endif()
