cmake_minimum_required(VERSION 3.18)
project(dinerdash6_android C CXX)

set(DD6_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(DD6_GENERATED "${DD6_ROOT}/generated" CACHE PATH "Output of games/dd6/tools/lift.py")
set(PFLIB_RUNTIME "${DD6_ROOT}/../dd2/runtime")
set(PG50_RUNTIME "${DD6_ROOT}/../dd4/runtime")
set(DD1_THIRD_PARTY "${DD6_ROOT}/../dd1/third_party")

if(NOT EXISTS "${DD6_GENERATED}/dd6_images.h")
    message(FATAL_ERROR "Run games/dd6/tools/lift.py before building libdinerdash6.so")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

file(GLOB dd6_exe_chunks CONFIGURE_DEPENDS "${DD6_GENERATED}/exe/recomp_*.c")
list(SORT dd6_exe_chunks)
add_library(dd6_android_exe OBJECT ${dd6_exe_chunks})
target_include_directories(dd6_android_exe PRIVATE "${PFLIB_RUNTIME}")
target_compile_options(dd6_android_exe PRIVATE
    -O2 -Wno-unused-label -Wno-unused-function -Wno-unused-variable)

add_library(dinerdash6 SHARED
    "${CMAKE_CURRENT_SOURCE_DIR}/dd6_android_jni.cpp"
    "${DD6_ROOT}/runtime/dispatch.c"
    "${PG50_RUNTIME}/fibers.c"
    "${PG50_RUNTIME}/pg50_win32.c"
    "${PG50_RUNTIME}/d3d9.c"
    "${PFLIB_RUNTIME}/startup.c"
    "${PFLIB_RUNTIME}/files.c"
    "${PFLIB_RUNTIME}/window.c"
    "${PFLIB_RUNTIME}/display.c"
    "${PFLIB_RUNTIME}/audio.c"
)

target_include_directories(dinerdash6 PRIVATE
    "${PFLIB_RUNTIME}"
    "${PG50_RUNTIME}"
    "${DD6_GENERATED}"
    "${DD1_THIRD_PARTY}"
)

target_compile_options(dinerdash6 PRIVATE -O2)
target_compile_definitions(dinerdash6 PRIVATE PG50_ANDROID_LOG)
target_link_options(dinerdash6 PRIVATE -Wl,-z,max-page-size=16384)
target_link_libraries(dinerdash6 PRIVATE
    dd6_android_exe
    GLESv2
    EGL
    android
    log
    m
    dl
    OpenSLES
)
