#include <cstdlib>
#include <iostream>

auto test_version() -> bool;
auto test_psx_exe() -> bool;

int main() {
    const bool version_ok = test_version();
    const bool psx_exe_ok = test_psx_exe();

    if (!version_ok) {
        std::cerr << "[FAIL] version test\n";
    } else {
        std::cout << "[PASS] version test\n";
    }

    if (!psx_exe_ok) {
        std::cerr << "[FAIL] PS-X EXE parser test\n";
    } else {
        std::cout << "[PASS] PS-X EXE parser test\n";
    }

    return (version_ok && psx_exe_ok) ? EXIT_SUCCESS : EXIT_FAILURE;
}
