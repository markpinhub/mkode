add_executable(mkod_shim main.cpp)
set_target_properties(mkod_shim PROPERTIES OUTPUT_NAME mkod)

target_compile_features(mkod_shim PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(mkod_shim PRIVATE /W4 /permissive- /utf-8 /EHsc)
    target_link_libraries(mkod_shim PRIVATE advapi32 user32)
endif()
