add_executable(nemesis_tests
    test_main.cpp
    test_version.cpp
    test_psx_exe.cpp
)
target_link_libraries(nemesis_tests PRIVATE NEMESIS::Core nemesis_build_options)
add_test(NAME nemesis_tests COMMAND nemesis_tests)
