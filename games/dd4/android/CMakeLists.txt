cmake_minimum_required(VERSION 3.18)
project(dinerdash4_android C CXX)

set(DD4_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(DD4_GENERATED "${DD4_ROOT}/generated" CACHE PATH "Output of games/dd4/tools/lift.py")
set(PFLIB_RUNTIME "${DD4_ROOT}/../dd2/runtime")
set(DD1_THIRD_PARTY "${DD4_ROOT}/../dd1/third_party")

if(NOT EXISTS "${DD4_GENERATED}/dd4_images.h")
    message(FATAL_ERROR "Run games/dd4/tools/lift.py before building libdinerdash4.so")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

file(GLOB dd4_exe_chunks CONFIGURE_DEPENDS "${DD4_GENERATED}/exe/recomp_*.c")
list(SORT dd4_exe_chunks)
add_library(dd4_android_exe OBJECT ${dd4_exe_chunks})
target_include_directories(dd4_android_exe PRIVATE "${PFLIB_RUNTIME}")
target_compile_options(dd4_android_exe PRIVATE
    -O2 -Wno-unused-label -Wno-unused-function -Wno-unused-variable)

add_library(dinerdash4 SHARED
    "${CMAKE_CURRENT_SOURCE_DIR}/dd4_android_jni.cpp"
    "${DD4_ROOT}/runtime/dispatch.c"
    "${DD4_ROOT}/runtime/fibers.c"
    "${DD4_ROOT}/runtime/pg50_win32.c"
    "${DD4_ROOT}/runtime/d3d9.c"
    "${PFLIB_RUNTIME}/startup.c"
    "${PFLIB_RUNTIME}/files.c"
    "${PFLIB_RUNTIME}/window.c"
    "${PFLIB_RUNTIME}/display.c"
    "${PFLIB_RUNTIME}/audio.c"
)

target_include_directories(dinerdash4 PRIVATE
    "${PFLIB_RUNTIME}"
    "${DD4_ROOT}/runtime"
    "${DD4_GENERATED}"
    "${DD1_THIRD_PARTY}"
)

target_compile_options(dinerdash4 PRIVATE -O2)
target_compile_definitions(dinerdash4 PRIVATE PG50_ANDROID_LOG)
target_link_options(dinerdash4 PRIVATE -Wl,-z,max-page-size=16384)
target_link_libraries(dinerdash4 PRIVATE
    dd4_android_exe
    GLESv2
    EGL
    android
    log
    m
    dl
    OpenSLES
)
