cmake_minimum_required(VERSION 3.18)
project(dinerdash3_android C CXX)

set(DD3_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(DD3_GENERATED "${DD3_ROOT}/generated" CACHE PATH "Output of games/dd3/tools/lift.py")
set(PFLIB_RUNTIME "${DD3_ROOT}/../dd2/runtime")
set(DD1_THIRD_PARTY "${DD3_ROOT}/../dd1/third_party")

if(NOT EXISTS "${DD3_GENERATED}/dd3_images.h")
    message(FATAL_ERROR "Run games/dd3/tools/lift.py before building libdinerdash3.so")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

file(GLOB dd3_exe_chunks CONFIGURE_DEPENDS "${DD3_GENERATED}/exe/recomp_*.c")
list(SORT dd3_exe_chunks)
add_library(dd3_android_exe OBJECT ${dd3_exe_chunks})
target_include_directories(dd3_android_exe PRIVATE "${PFLIB_RUNTIME}")
target_compile_options(dd3_android_exe PRIVATE
    -O2 -Wno-unused-label -Wno-unused-function -Wno-unused-variable)

add_library(dinerdash3 SHARED
    "${CMAKE_CURRENT_SOURCE_DIR}/dd3_android_jni.cpp"
    "${DD3_ROOT}/runtime/dispatch.c"
    "${PFLIB_RUNTIME}/startup.c"
    "${PFLIB_RUNTIME}/files.c"
    "${PFLIB_RUNTIME}/window.c"
    "${PFLIB_RUNTIME}/display.c"
    "${PFLIB_RUNTIME}/audio.c"
)

target_include_directories(dinerdash3 PRIVATE
    "${PFLIB_RUNTIME}"
    "${DD3_GENERATED}"
    "${DD1_THIRD_PARTY}"
)

target_compile_options(dinerdash3 PRIVATE -O2)
target_link_options(dinerdash3 PRIVATE -Wl,-z,max-page-size=16384)
target_link_libraries(dinerdash3 PRIVATE
    dd3_android_exe
    GLESv2
    EGL
    android
    log
    m
    dl
    OpenSLES
)
