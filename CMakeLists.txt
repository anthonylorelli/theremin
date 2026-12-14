cmake_minimum_required(VERSION 3.20)
project(ThereminCoreTests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(theremin_core STATIC
    src/core/ThereminSynth.cpp
    src/core/ImageOps.cpp
    src/core/FallbackCvHandTracker.cpp
)
target_include_directories(theremin_core PUBLIC src/core)

if(MSVC)
    target_compile_options(theremin_core PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(theremin_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_executable(theremin_core_tests tests/CoreTests.cpp)
target_link_libraries(theremin_core_tests PRIVATE theremin_core)

enable_testing()
add_test(NAME ThereminCoreTests COMMAND theremin_core_tests)
