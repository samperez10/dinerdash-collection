cmake_minimum_required(VERSION 3.18)
project(dinerdash_recomp LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
find_package(PkgConfig QUIET)

set(DD_FT_LIBS "")
set(DD_FT_INCS "")
set(DD_FT_DEFS "")
if(PkgConfig_FOUND)
    pkg_check_modules(FREETYPE2 QUIET freetype2)
    if(FREETYPE2_FOUND)
        set(DD_FT_LIBS ${FREETYPE2_LINK_LIBRARIES})
        set(DD_FT_INCS ${FREETYPE2_INCLUDE_DIRS})
        set(DD_FT_DEFS DD_HAS_FREETYPE=1)
    endif()
endif()

add_library(dd_runtime STATIC
    runtime/lingo/lval.cpp
    runtime/lingo/lingo_vm.cpp
    runtime/director/afterburner_loader.cpp
    runtime/director/audio_mixer.cpp
    runtime/director/score_stage.cpp
    runtime/render/soft_renderer.cpp
)
target_include_directories(dd_runtime PUBLIC
    runtime/lingo
    runtime/director
    runtime/render
    third_party
    generated
    ${DD_FT_INCS}
)
target_compile_definitions(dd_runtime PUBLIC ${DD_FT_DEFS})
target_link_libraries(dd_runtime PUBLIC Threads::Threads ZLIB::ZLIB ${DD_FT_LIBS} m dl)

add_executable(runtime_unit_tests tests/runtime_unit_tests.cpp tests/stub_dispatch.cpp)
target_link_libraries(runtime_unit_tests PRIVATE dd_runtime)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/generated/lingo_dispatch.cpp")
    file(GLOB LINGO_TU_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/generated/lingo_[0-9][0-9].cpp")
    list(SORT LINGO_TU_SRCS)

    add_library(dd_lifted STATIC
        ${LINGO_TU_SRCS}
        generated/lingo_dispatch.cpp
    )
    target_include_directories(dd_lifted PUBLIC
        runtime/lingo
        runtime/director
        generated
    )
    target_compile_options(dd_lifted PRIVATE -O2 -Wno-unused-label -Wno-unused-variable -Wno-unused-function)

    add_executable(dd_host_test tests/dd_host_test.cpp)
    target_include_directories(dd_host_test PRIVATE runtime/lingo runtime/director runtime/render generated)
    target_link_libraries(dd_host_test PRIVATE dd_runtime dd_lifted dd_runtime)
endif()
