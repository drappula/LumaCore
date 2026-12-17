include(FetchContent)
FetchContent_Declare(lc_miniz
    GIT_REPOSITORY https://github.com/richgel999/miniz.git
    GIT_TAG 3.0.2
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR lumacore-unused)
FetchContent_Declare(lc_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.11.3
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR lumacore-unused)
FetchContent_MakeAvailable(lc_miniz lc_json)
file(WRITE "${lc_miniz_BINARY_DIR}/miniz_export.h" "#pragma once\n#define MINIZ_EXPORT\n")
add_library(lc_manifest_zip STATIC
    "${lc_miniz_SOURCE_DIR}/miniz.c"
    "${lc_miniz_SOURCE_DIR}/miniz_tinfl.c"
    "${lc_miniz_SOURCE_DIR}/miniz_zip.c")
target_include_directories(lc_manifest_zip PUBLIC "${lc_miniz_SOURCE_DIR}" "${lc_miniz_BINARY_DIR}")
target_compile_definitions(lc_manifest_zip PUBLIC MINIZ_NO_DEFLATE_APIS MINIZ_NO_STDIO MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
add_library(lc_manifest_json INTERFACE)
target_include_directories(lc_manifest_json INTERFACE "${lc_json_SOURCE_DIR}/single_include")
