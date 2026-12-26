cmake_minimum_required(VERSION 3.21)
project(NEMESIS VERSION 0.1.0 DESCRIPTION "Native reimplementation and recompilation research project" LANGUAGES C CXX)
option(NEMESIS_BUILD_TESTS "Build NEMESIS tests" ON)
option(NEMESIS_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(NEMESIS_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include(cmake/NemesisCompilerOptions.cmake)
add_library(nemesis_build_options INTERFACE)
nemesis_apply_compiler_options(nemesis_build_options)
add_library(nemesis_core STATIC
    engine/src/version.cpp
    engine/src/psx_exe.cpp
    engine/src/mips/interpreter.cpp
    engine/src/mips/psx_exe_loader.cpp
    disc/src/cue_sheet.cpp
    disc/src/disc_image.cpp
)
add_library(NEMESIS::Core ALIAS nemesis_core)
add_executable(nemesis_boot launcher/src/main.cpp)
target_link_libraries(nemesis_boot PRIVATE NEMESIS::Core nemesis_build_options)
target_include_directories(nemesis_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/engine/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/disc/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(nemesis_core PRIVATE nemesis_build_options)
target_compile_definitions(nemesis_core PUBLIC
    NEMESIS_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    NEMESIS_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    NEMESIS_VERSION_PATCH=${PROJECT_VERSION_PATCH}
)
if(NEMESIS_ENABLE_SANITIZERS)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(nemesis_build_options INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(nemesis_build_options INTERFACE -fsanitize=address,undefined)
    else()
        message(WARNING "Sanitizers are not configured for this compiler.")
    endif()
endif()
if(NEMESIS_BUILD_TESTS)
    include(CTest)
    if(BUILD_TESTING)
        # Deterministic bus fault injection is available only in test builds.
        target_compile_definitions(nemesis_core PUBLIC NEMESIS_ENABLE_TEST_HOOKS=1)
        add_subdirectory(tests)
        add_test(NAME nemesis_boot_help COMMAND nemesis_boot --help)
        add_test(NAME nemesis_boot_requires_mode COMMAND nemesis_boot --disc missing.cue)
        set_tests_properties(nemesis_boot_requires_mode PROPERTIES WILL_FAIL TRUE)
        add_test(NAME nemesis_boot_rejects_both_modes COMMAND nemesis_boot --disc missing.cue --bios missing.bin --direct-exe)
        set_tests_properties(nemesis_boot_rejects_both_modes PROPERTIES WILL_FAIL TRUE)
        add_test(NAME nemesis_boot_accepts_direct_mode COMMAND nemesis_boot --disc missing.cue --direct-exe)
        set_tests_properties(nemesis_boot_accepts_direct_mode PROPERTIES PASS_REGULAR_EXPRESSION "Could not open CUE disc image")
        add_test(NAME nemesis_boot_accepts_bios_mode_arguments COMMAND nemesis_boot --disc missing.cue --bios missing.bin)
        set_tests_properties(nemesis_boot_accepts_bios_mode_arguments PROPERTIES PASS_REGULAR_EXPRESSION "Could not open CUE disc image")
        add_test(NAME nemesis_boot_rejects_zero_steps COMMAND nemesis_boot --disc missing.cue --direct-exe --steps 0)
        set_tests_properties(nemesis_boot_rejects_zero_steps PROPERTIES WILL_FAIL TRUE)
        add_test(NAME nemesis_boot_rejects_non_numeric_steps COMMAND nemesis_boot --disc missing.cue --direct-exe --steps many)
        set_tests_properties(nemesis_boot_rejects_non_numeric_steps PROPERTIES WILL_FAIL TRUE)
        add_test(NAME nemesis_boot_rejects_overflowing_steps COMMAND nemesis_boot --disc missing.cue --direct-exe --steps 18446744073709551616)
        set_tests_properties(nemesis_boot_rejects_overflowing_steps PROPERTIES WILL_FAIL TRUE)
        add_test(NAME nemesis_boot_rejects_missing_steps_value COMMAND nemesis_boot --disc missing.cue --direct-exe --steps)
        set_tests_properties(nemesis_boot_rejects_missing_steps_value PROPERTIES WILL_FAIL TRUE)
        add_test(NAME nemesis_boot_accepts_direct_mode_track COMMAND nemesis_boot --disc missing.cue --direct-exe --track 2)
        set_tests_properties(nemesis_boot_accepts_direct_mode_track PROPERTIES PASS_REGULAR_EXPRESSION "Could not open CUE disc image")
        add_test(NAME nemesis_boot_rejects_zero_track COMMAND nemesis_boot --disc missing.cue --direct-exe --track 0)
        set_tests_properties(nemesis_boot_rejects_zero_track PROPERTIES WILL_FAIL TRUE)
        add_test(NAME nemesis_boot_rejects_out_of_range_track COMMAND nemesis_boot --disc missing.cue --direct-exe --track 100)
        set_tests_properties(nemesis_boot_rejects_out_of_range_track PROPERTIES WILL_FAIL TRUE)
        add_test(NAME nemesis_boot_rejects_track_in_bios_mode COMMAND nemesis_boot --disc missing.cue --bios missing.bin --track 2)
        set_tests_properties(nemesis_boot_rejects_track_in_bios_mode PROPERTIES WILL_FAIL TRUE)
    endif()
endif()
message(STATUS "NEMESIS ${PROJECT_VERSION}")
message(STATUS "C++ standard: ${CMAKE_CXX_STANDARD}")
