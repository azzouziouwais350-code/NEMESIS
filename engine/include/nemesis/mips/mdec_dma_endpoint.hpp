#pragma once

#include <cstdint>

namespace nemesis::mips {

// Device-side handshake used by the PS1 MDEC DMA channels.
// The MDEC implementation owns its FIFO and must expose readiness separately
// from transfer operations; the DMA arbiter calls one operation per bus grant.
class MdecDmaEndpoint {
public:
    virtual ~MdecDmaEndpoint() = default;

    [[nodiscard]] virtual auto can_accept_input() const noexcept -> bool = 0;
    [[nodiscard]] virtual auto write_input(std::uint32_t word) noexcept -> bool = 0;
    [[nodiscard]] virtual auto has_output() const noexcept -> bool = 0;
    // DREQ1 is distinct from FIFO non-empty: hardware can deassert the
    // request while the remainder of an already-started DMA block is readable.
    // Endpoints without a separately modelled request retain the level default.
    [[nodiscard]] virtual auto has_output_request() const noexcept -> bool {
        return has_output();
    }
    [[nodiscard]] virtual auto read_output(std::uint32_t& word) noexcept -> bool = 0;
};

} // namespace nemesis::mips
