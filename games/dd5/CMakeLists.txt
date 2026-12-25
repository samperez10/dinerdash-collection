cmake_minimum_required(VERSION 3.16)
project(dinerdash5_host C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(DD2_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../dd2")
set(DD4_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../dd4")
set(DD5_GENERATED "${CMAKE_CURRENT_SOURCE_DIR}/generated" CACHE PATH "Directory containing lifted DD5 C files")
set(DD5_ASSETS "" CACHE PATH "Path to Diner Dash 5 assets directory")

file(GLOB DD5_EXE_TUS CONFIGURE_DEPENDS "${DD5_GENERATED}/exe/recomp_*.c")

add_executable(dd5_host
    tests/host.c
    runtime/dispatch.c
    ${DD4_DIR}/runtime/fibers.c
    ${DD4_DIR}/runtime/pg50_win32.c
    ${DD4_DIR}/runtime/d3d9.c
    ${DD2_DIR}/runtime/startup.c
    ${DD2_DIR}/runtime/files.c
    ${DD2_DIR}/runtime/window.c
    ${DD2_DIR}/runtime/display.c
    ${DD2_DIR}/runtime/audio.c
    ${DD5_EXE_TUS}
)

target_include_directories(dd5_host PRIVATE
    "${DD2_DIR}/runtime"
    "${DD4_DIR}/runtime"
    "${DD5_GENERATED}"
    "${DD5_GENERATED}/exe"
)
target_link_libraries(dd5_host PRIVATE m pthread)
target_compile_options(dd5_host PRIVATE -Wno-unused-label -Wno-unused-function -Wno-unused-variable)

enable_testing()
if(DD5_ASSETS)
    set(DD5_TEST_SAVES "${CMAKE_CURRENT_BINARY_DIR}/test_saves")
    add_test(NAME dd5_boot
        COMMAND dd5_host --boot "${DD5_ASSETS}"
        WORKING_DIRECTORY "${DD5_GENERATED}")
    add_test(NAME dd5_display
        COMMAND dd5_host --display "${DD5_ASSETS}"
        WORKING_DIRECTORY "${DD5_GENERATED}")
    add_test(NAME dd5_playtest
        COMMAND dd5_host --playtest "${DD5_ASSETS}" "${DD5_TEST_SAVES}"
        WORKING_DIRECTORY "${DD5_GENERATED}")
    add_test(NAME dd5_save_persistence
        COMMAND dd5_host --audit2 "${DD5_ASSETS}" "${DD5_TEST_SAVES}"
        WORKING_DIRECTORY "${DD5_GENERATED}")
    set_tests_properties(dd5_save_persistence PROPERTIES DEPENDS dd5_playtest)
    add_test(NAME dd5_audio
        COMMAND dd5_host --audio "${DD5_ASSETS}"
        WORKING_DIRECTORY "${DD5_GENERATED}")
    add_test(NAME dd5_cheats
        COMMAND sh -c "rm -rf '${DD5_TEST_SAVES}_cheats' && mkdir -p '${DD5_TEST_SAVES}_cheats' && '$<TARGET_FILE:dd5_host>' --cheats '${DD5_ASSETS}' '${DD5_TEST_SAVES}_cheats'"
        WORKING_DIRECTORY "${DD5_GENERATED}")
endif()
