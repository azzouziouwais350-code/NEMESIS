#include <nemesis/version.hpp>
#ifndef NEMESIS_VERSION_MAJOR
#define NEMESIS_VERSION_MAJOR 0
#endif
#ifndef NEMESIS_VERSION_MINOR
#define NEMESIS_VERSION_MINOR 1
#endif
#ifndef NEMESIS_VERSION_PATCH
#define NEMESIS_VERSION_PATCH 0
#endif
#define NEMESIS_STRINGIFY_IMPL(value) #value
#define NEMESIS_STRINGIFY(value) NEMESIS_STRINGIFY_IMPL(value)
namespace nemesis {
auto version() noexcept -> std::string_view {
    return NEMESIS_STRINGIFY(NEMESIS_VERSION_MAJOR) "."
           NEMESIS_STRINGIFY(NEMESIS_VERSION_MINOR) "."
           NEMESIS_STRINGIFY(NEMESIS_VERSION_PATCH);
}
} // namespace nemesis
