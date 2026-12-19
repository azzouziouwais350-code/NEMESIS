#pragma once
#include <string_view>
namespace nemesis {
[[nodiscard]] auto version() noexcept -> std::string_view;
} // namespace nemesis
