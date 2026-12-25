cmake_minimum_required(VERSION 3.16)
project(dinerdash4_host C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(DD2_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../dd2")
set(DD4_GENERATED "${CMAKE_CURRENT_SOURCE_DIR}/generated" CACHE PATH "Directory containing lifted DD4 C files")
set(DD4_ASSETS "" CACHE PATH "Path to Diner Dash 4 assets directory")

file(GLOB DD4_EXE_TUS CONFIGURE_DEPENDS "${DD4_GENERATED}/exe/recomp_*.c")

add_executable(dd4_host
    tests/host.c
    runtime/dispatch.c
    runtime/fibers.c
    runtime/pg50_win32.c
    runtime/d3d9.c
    ${DD2_DIR}/runtime/startup.c
    ${DD2_DIR}/runtime/files.c
    ${DD2_DIR}/runtime/window.c
    ${DD2_DIR}/runtime/display.c
    ${DD2_DIR}/runtime/audio.c
    ${DD4_EXE_TUS}
)

target_include_directories(dd4_host PRIVATE
    "${DD2_DIR}/runtime"
    "${CMAKE_CURRENT_SOURCE_DIR}/runtime"
    "${DD4_GENERATED}"
    "${DD4_GENERATED}/exe"
)
target_link_libraries(dd4_host PRIVATE m pthread)
target_compile_options(dd4_host PRIVATE -Wno-unused-label -Wno-unused-function -Wno-unused-variable)

enable_testing()
if(DD4_ASSETS)
    set(DD4_TEST_SAVES "${CMAKE_CURRENT_BINARY_DIR}/test_saves")
    add_test(NAME dd4_boot
        COMMAND dd4_host --boot "${DD4_ASSETS}"
        WORKING_DIRECTORY "${DD4_GENERATED}")
    add_test(NAME dd4_display
        COMMAND dd4_host --display "${DD4_ASSETS}"
        WORKING_DIRECTORY "${DD4_GENERATED}")
    add_test(NAME dd4_playtest
        COMMAND sh -c "rm -rf '${DD4_TEST_SAVES}' && mkdir -p '${DD4_TEST_SAVES}' && '$<TARGET_FILE:dd4_host>' --playtest '${DD4_ASSETS}' '${DD4_TEST_SAVES}' && test -s '${DD4_TEST_SAVES}/playfirst/dinerdashhometownhero/prefsdb.dat'"
        WORKING_DIRECTORY "${DD4_GENERATED}")
    add_test(NAME dd4_save_persistence
        COMMAND sh -c "'$<TARGET_FILE:dd4_host>' --audit2 '${DD4_ASSETS}' '${DD4_TEST_SAVES}' && test -s '${DD4_TEST_SAVES}/playfirst/dinerdashhometownhero/prefsdb.dat'"
        WORKING_DIRECTORY "${DD4_GENERATED}")
    set_tests_properties(dd4_save_persistence PROPERTIES DEPENDS dd4_playtest)
    add_test(NAME dd4_audio
        COMMAND dd4_host --audio "${DD4_ASSETS}"
        WORKING_DIRECTORY "${DD4_GENERATED}")
    add_test(NAME dd4_cheats
        COMMAND sh -c "rm -rf '${DD4_TEST_SAVES}_cheats' && mkdir -p '${DD4_TEST_SAVES}_cheats' && '$<TARGET_FILE:dd4_host>' --cheats '${DD4_ASSETS}' '${DD4_TEST_SAVES}_cheats'"
        WORKING_DIRECTORY "${DD4_GENERATED}")
endif()
