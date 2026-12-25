cmake_minimum_required(VERSION 3.18)
project(dd3_host C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(DD3_GENERATED "${CMAKE_CURRENT_SOURCE_DIR}/generated" CACHE PATH "Output of games/dd3/tools/lift.py")
set(PFLIB_RUNTIME "${CMAKE_CURRENT_SOURCE_DIR}/../dd2/runtime")
if(NOT EXISTS "${DD3_GENERATED}/dd3_images.h")
    message(FATAL_ERROR "Run games/dd3/tools/lift.py before configuring DD3")
endif()

file(GLOB DD3_CHUNKS CONFIGURE_DEPENDS "${DD3_GENERATED}/exe/recomp_*.c")
add_library(dd3_exe OBJECT ${DD3_CHUNKS})
target_include_directories(dd3_exe PRIVATE "${PFLIB_RUNTIME}")
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(dd3_exe PRIVATE "$<$<CONFIG:Debug>:-O1>")
endif()

add_executable(dd3_host
    tests/host.c
    runtime/dispatch.c
    "${PFLIB_RUNTIME}/startup.c"
    "${PFLIB_RUNTIME}/files.c"
    "${PFLIB_RUNTIME}/window.c"
    "${PFLIB_RUNTIME}/display.c"
    "${PFLIB_RUNTIME}/audio.c"
)
target_include_directories(dd3_host PRIVATE "${PFLIB_RUNTIME}" "${DD3_GENERATED}")
target_link_libraries(dd3_host PRIVATE dd3_exe m pthread)
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    set_source_files_properties("${PFLIB_RUNTIME}/display.c" PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O2>")
endif()

enable_testing()
set(DD3_ASSETS "" CACHE PATH "Read-only DD3 assets directory for host verification")
if(DD3_ASSETS)
    add_test(NAME dd3_boot COMMAND dd3_host --boot "${DD3_ASSETS}")
    set_tests_properties(dd3_boot PROPERTIES WORKING_DIRECTORY "${DD3_GENERATED}" TIMEOUT 30)
    add_test(NAME dd3_display COMMAND dd3_host --display "${DD3_ASSETS}")
    set_tests_properties(dd3_display PROPERTIES WORKING_DIRECTORY "${DD3_GENERATED}" TIMEOUT 240)
    set(DD3_TEST_SAVES "${CMAKE_CURRENT_BINARY_DIR}/test_saves")
    file(MAKE_DIRECTORY "${DD3_TEST_SAVES}")
    add_test(NAME dd3_playtest COMMAND dd3_host --playtest "${DD3_ASSETS}" "${DD3_TEST_SAVES}")
    set_tests_properties(dd3_playtest PROPERTIES WORKING_DIRECTORY "${DD3_GENERATED}" TIMEOUT 300
        FIXTURES_SETUP dd3_save_fixture)
    add_test(NAME dd3_save_persistence COMMAND dd3_host --audit2 "${DD3_ASSETS}" "${DD3_TEST_SAVES}")
    set_tests_properties(dd3_save_persistence PROPERTIES WORKING_DIRECTORY "${DD3_GENERATED}" TIMEOUT 240
        FIXTURES_REQUIRED dd3_save_fixture)
    add_test(NAME dd3_audio COMMAND dd3_host --audio "${DD3_ASSETS}")
    set_tests_properties(dd3_audio PROPERTIES WORKING_DIRECTORY "${DD3_GENERATED}" TIMEOUT 240)
    add_test(NAME dd3_cheats COMMAND dd3_host --cheats "${DD3_ASSETS}" "${DD3_TEST_SAVES}_cheats")
    set_tests_properties(dd3_cheats PROPERTIES WORKING_DIRECTORY "${DD3_GENERATED}" TIMEOUT 300)
endif()
