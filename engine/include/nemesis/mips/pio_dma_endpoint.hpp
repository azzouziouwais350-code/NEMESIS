#pragma once

#include <cstdint>

namespace nemesis::mips {

// Optional expansion-port endpoint for PS1 DMA channel 5.
// Readiness and data movement are separated so a peripheral can apply
// backpressure without allowing the DMA controller to consume a bus grant.
class PioDmaEndpoint {
public:
    virtual ~PioDmaEndpoint() = default;

    [[nodiscard]] virtual auto can_accept_input() const noexcept -> bool = 0;
    [[nodiscard]] virtual auto write_input(std::uint32_t word) noexcept -> bool = 0;
    [[nodiscard]] virtual auto has_output() const noexcept -> bool = 0;
    [[nodiscard]] virtual auto read_output(std::uint32_t& word) noexcept -> bool = 0;
};

} // namespace nemesis::mips
