cmake_minimum_required(VERSION 3.18)
project(dinerdash_collection_native C CXX)

add_subdirectory(games/dd1/android/app/src/main/cpp dd1_native)
add_subdirectory(games/dd2/android dd2_native)
add_subdirectory(games/dd3/android dd3_native)
add_subdirectory(games/dd4/android dd4_native)
add_subdirectory(games/dd5/android dd5_native)
add_subdirectory(games/dd6/android dd6_native)
