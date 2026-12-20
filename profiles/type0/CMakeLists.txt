# Final Fantasy Type-0 (PSP) profile.
#
# Milestone 2: host kernel layer (scheduler, disc image) and its tests. There is still no game
# executable target: the game does not run yet. (This file was edited without being run through
# CMake; the host tests are also built and run directly with g++ in CI.)
set(TYPE0_PROFILE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(type0_kernel STATIC
    host/kernel/scheduler.cpp
    host/kernel/disc_image.cpp
    host/gpu/ge_analyzer.cpp
    host/gpu/ge_soft_renderer.cpp)
target_include_directories(type0_kernel PUBLIC host/kernel host/gpu)
target_compile_features(type0_kernel PUBLIC cxx_std_20)

if(PSPRECOMP_BUILD_TESTS)
    enable_testing()
    add_executable(type0_host_tests tests/host/host_tests.cpp)
    target_link_libraries(type0_host_tests PRIVATE type0_kernel)
    add_test(NAME type0_host_tests COMMAND type0_host_tests)

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME type0_iso_inspect_tests
            COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${TYPE0_PROFILE_DIR}/tests" -v)
    endif()
endif()

message(STATUS "type0 profile: host kernel library only (no game target defined)")
