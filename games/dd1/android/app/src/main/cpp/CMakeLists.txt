cmake_minimum_required(VERSION 3.18)
project(dinerdash_android C CXX)

include(FetchContent)

set(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../..")
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_compile_definitions(DD_ANDROID_APP=1)
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,-z,max-page-size=16384")

# Fetch FreeType 2 (for native Bitstream PFR1 font rasterization)
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    freetype
    URL https://github.com/freetype/freetype/archive/refs/tags/VER-2-13-3.tar.gz
)
FetchContent_MakeAvailable(freetype)

file(GLOB DD_GEN_SRCS "${REPO_ROOT}/generated/lingo_[0-9][0-9].cpp")
list(SORT DD_GEN_SRCS)

add_library(dd_gen STATIC
    ${DD_GEN_SRCS}
    "${REPO_ROOT}/generated/lingo_dispatch.cpp"
)
target_include_directories(dd_gen PRIVATE
    "${REPO_ROOT}/runtime/lingo"
    "${REPO_ROOT}/runtime/director"
    "${REPO_ROOT}/generated"
)
target_compile_options(dd_gen PRIVATE -O2 -Wno-unused-label -Wno-unused-function -Wno-unused-variable)

add_library(dd_runtime STATIC
    "${REPO_ROOT}/runtime/lingo/lval.cpp"
    "${REPO_ROOT}/runtime/lingo/lingo_vm.cpp"
    "${REPO_ROOT}/runtime/director/afterburner_loader.cpp"
    "${REPO_ROOT}/runtime/director/audio_mixer.cpp"
    "${REPO_ROOT}/runtime/director/score_stage.cpp"
    "${REPO_ROOT}/runtime/render/soft_renderer.cpp"
    "${REPO_ROOT}/runtime/render/gles2_renderer.cpp"
)
target_include_directories(dd_runtime PUBLIC
    "${REPO_ROOT}/runtime/lingo"
    "${REPO_ROOT}/runtime/director"
    "${REPO_ROOT}/runtime/render"
    "${REPO_ROOT}/third_party"
    "${REPO_ROOT}/generated"
)
target_compile_definitions(dd_runtime PUBLIC DD_HAS_FREETYPE=1)
target_link_libraries(dd_runtime PUBLIC freetype z android log m dl OpenSLES)

add_library(dinerdash SHARED
    "${REPO_ROOT}/runtime/dd_android_jni.cpp"
)
target_include_directories(dinerdash PRIVATE
    "${REPO_ROOT}/runtime/lingo"
    "${REPO_ROOT}/runtime/director"
    "${REPO_ROOT}/runtime/render"
    "${REPO_ROOT}/generated"
)
target_link_libraries(dinerdash PRIVATE dd_runtime dd_gen dd_runtime GLESv2 EGL android log)
