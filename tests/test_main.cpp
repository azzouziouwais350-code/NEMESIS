#include <cstdlib>
#include <iostream>
auto test_version() -> bool;
int main() {
    if (!test_version()) {
        std::cerr << "[FAIL] version test\n";
        return EXIT_FAILURE;
    }
    std::cout << "[PASS] version test\n";
    return EXIT_SUCCESS;
}
