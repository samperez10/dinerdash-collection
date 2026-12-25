cmake_minimum_required(VERSION 3.18)
project(dinerdash5_android C CXX)

set(DD5_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(DD5_GENERATED "${DD5_ROOT}/generated" CACHE PATH "Output of games/dd5/tools/lift.py")
set(PFLIB_RUNTIME "${DD5_ROOT}/../dd2/runtime")
set(PG50_RUNTIME "${DD5_ROOT}/../dd4/runtime")
set(DD1_THIRD_PARTY "${DD5_ROOT}/../dd1/third_party")

if(NOT EXISTS "${DD5_GENERATED}/dd5_images.h")
    message(FATAL_ERROR "Run games/dd5/tools/lift.py before building libdinerdash5.so")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

file(GLOB dd5_exe_chunks CONFIGURE_DEPENDS "${DD5_GENERATED}/exe/recomp_*.c")
list(SORT dd5_exe_chunks)
add_library(dd5_android_exe OBJECT ${dd5_exe_chunks})
target_include_directories(dd5_android_exe PRIVATE "${PFLIB_RUNTIME}")
target_compile_options(dd5_android_exe PRIVATE
    -O2 -Wno-unused-label -Wno-unused-function -Wno-unused-variable)

add_library(dinerdash5 SHARED
    "${CMAKE_CURRENT_SOURCE_DIR}/dd5_android_jni.cpp"
    "${DD5_ROOT}/runtime/dispatch.c"
    "${PG50_RUNTIME}/fibers.c"
    "${PG50_RUNTIME}/pg50_win32.c"
    "${PG50_RUNTIME}/d3d9.c"
    "${PFLIB_RUNTIME}/startup.c"
    "${PFLIB_RUNTIME}/files.c"
    "${PFLIB_RUNTIME}/window.c"
    "${PFLIB_RUNTIME}/display.c"
    "${PFLIB_RUNTIME}/audio.c"
)

target_include_directories(dinerdash5 PRIVATE
    "${PFLIB_RUNTIME}"
    "${PG50_RUNTIME}"
    "${DD5_GENERATED}"
    "${DD1_THIRD_PARTY}"
)

target_compile_options(dinerdash5 PRIVATE -O2)
target_compile_definitions(dinerdash5 PRIVATE PG50_ANDROID_LOG)
target_link_options(dinerdash5 PRIVATE -Wl,-z,max-page-size=16384)
target_link_libraries(dinerdash5 PRIVATE
    dd5_android_exe
    GLESv2
    EGL
    android
    log
    m
    dl
    OpenSLES
)
