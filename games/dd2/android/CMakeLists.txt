cmake_minimum_required(VERSION 3.18)
project(dinerdash2_android C CXX)

set(DD2_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(DD2_GENERATED "${DD2_ROOT}/generated" CACHE PATH "Output of games/dd2/tools/lift.py")
set(DD1_THIRD_PARTY "${DD2_ROOT}/../dd1/third_party")

if(NOT EXISTS "${DD2_GENERATED}/dd2_images.h")
    message(FATAL_ERROR "Run games/dd2/tools/lift.py before building libdinerdash2.so")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

foreach(module exe dll)
    file(GLOB dd2_${module}_chunks CONFIGURE_DEPENDS "${DD2_GENERATED}/${module}/recomp_*.c")
    list(SORT dd2_${module}_chunks)
    add_library(dd2_android_${module} OBJECT ${dd2_${module}_chunks})
    target_include_directories(dd2_android_${module} PRIVATE "${DD2_ROOT}/runtime")
    target_compile_options(dd2_android_${module} PRIVATE
        -O2 -Wno-unused-label -Wno-unused-function -Wno-unused-variable)
endforeach()

add_library(dinerdash2 SHARED
    "${CMAKE_CURRENT_SOURCE_DIR}/dd2_android_jni.cpp"
    "${DD2_ROOT}/runtime/dispatch.c"
    "${DD2_ROOT}/runtime/startup.c"
    "${DD2_ROOT}/runtime/files.c"
    "${DD2_ROOT}/runtime/window.c"
    "${DD2_ROOT}/runtime/display.c"
    "${DD2_ROOT}/runtime/audio.c"
)

target_include_directories(dinerdash2 PRIVATE
    "${DD2_ROOT}/runtime"
    "${DD2_GENERATED}"
    "${DD1_THIRD_PARTY}"
)

target_compile_options(dinerdash2 PRIVATE -O2)
target_link_options(dinerdash2 PRIVATE -Wl,-z,max-page-size=16384)
target_link_libraries(dinerdash2 PRIVATE
    dd2_android_exe
    dd2_android_dll
    GLESv2
    EGL
    android
    log
    m
    dl
    OpenSLES
)
