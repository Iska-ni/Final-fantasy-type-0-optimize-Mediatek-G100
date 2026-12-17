# Final Fantasy Type-0 (PSP) profile: scaffolding only.
#
# Milestone 1 provides audit tooling and documentation. No host runtime, renderer or
# generated corpus exists yet, so this profile defines no executable. Selecting it
# (-DPSPRECOMP_PROFILE=type0) still builds the framework tools and registers the
# Python tests for the audit tools.
set(TYPE0_PROFILE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND AND PSPRECOMP_BUILD_PROFILE_TESTS)
    enable_testing()
    add_test(NAME type0_iso_inspect_tests
        COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${TYPE0_PROFILE_DIR}/tests" -v)
endif()

message(STATUS "type0 profile: scaffolding only (no game target defined)")
