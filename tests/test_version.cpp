#include <nemesis/version.hpp>
#include <string_view>
auto test_version() -> bool {
    return nemesis::version() == std::string_view{"0.1.0"};
}
