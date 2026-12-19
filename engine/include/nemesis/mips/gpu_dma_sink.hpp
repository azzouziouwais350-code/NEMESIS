#pragma once

#include <nemesis/mips/guest_memory.hpp>

#include <cstdint>

namespace nemesis::mips {

// Narrow boundary between the DMA controller and a future PS1 GPU command
// processor. Implementations consume one GP0 word and report unmapped/failure
// rather than silently dropping commands.
class GpuDmaSink {
public:
    virtual ~GpuDmaSink() = default;

    [[nodiscard]] virtual auto write_gp0(std::uint32_t value) noexcept
        -> MemoryAccess = 0;
};

} // namespace nemesis::mips
