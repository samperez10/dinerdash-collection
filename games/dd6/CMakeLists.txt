cmake_minimum_required(VERSION 3.16)
project(dinerdash6_host C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(DD2_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../dd2")
set(DD4_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../dd4")
set(DD6_GENERATED "${CMAKE_CURRENT_SOURCE_DIR}/generated" CACHE PATH "Directory containing lifted DD6 C files")
set(DD6_ASSETS "" CACHE PATH "Path to Diner Dash: Flo Through Time assets directory")

file(GLOB DD6_EXE_TUS CONFIGURE_DEPENDS "${DD6_GENERATED}/exe/recomp_*.c")

add_executable(dd6_host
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
    ${DD6_EXE_TUS}
)

target_include_directories(dd6_host PRIVATE
    "${DD2_DIR}/runtime"
    "${DD4_DIR}/runtime"
    "${DD6_GENERATED}"
    "${DD6_GENERATED}/exe"
)
target_link_libraries(dd6_host PRIVATE m pthread)
target_compile_options(dd6_host PRIVATE -Wno-unused-label -Wno-unused-function -Wno-unused-variable)

enable_testing()
if(DD6_ASSETS)
    set(DD6_TEST_SAVES "${CMAKE_CURRENT_BINARY_DIR}/test_saves")
    add_test(NAME dd6_boot
        COMMAND dd6_host --boot "${DD6_ASSETS}"
        WORKING_DIRECTORY "${DD6_GENERATED}")
    add_test(NAME dd6_display
        COMMAND dd6_host --display "${DD6_ASSETS}"
        WORKING_DIRECTORY "${DD6_GENERATED}")
    add_test(NAME dd6_playtest
        COMMAND dd6_host --playtest "${DD6_ASSETS}" "${DD6_TEST_SAVES}"
        WORKING_DIRECTORY "${DD6_GENERATED}")
    add_test(NAME dd6_save_persistence
        COMMAND dd6_host --audit2 "${DD6_ASSETS}" "${DD6_TEST_SAVES}"
        WORKING_DIRECTORY "${DD6_GENERATED}")
    set_tests_properties(dd6_save_persistence PROPERTIES DEPENDS dd6_playtest)
    add_test(NAME dd6_audio
        COMMAND dd6_host --audio "${DD6_ASSETS}"
        WORKING_DIRECTORY "${DD6_GENERATED}")
    add_test(NAME dd6_cheats
        COMMAND sh -c "rm -rf '${DD6_TEST_SAVES}_cheats' && mkdir -p '${DD6_TEST_SAVES}_cheats' && '$<TARGET_FILE:dd6_host>' --cheats '${DD6_ASSETS}' '${DD6_TEST_SAVES}_cheats'"
        WORKING_DIRECTORY "${DD6_GENERATED}")
endif()
