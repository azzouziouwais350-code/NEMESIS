#include <nemesis/mips/interrupt_controller.hpp>

#include <cstdint>

auto test_interrupt_controller() -> bool {
    using nemesis::mips::InterruptController;

    InterruptController irq{};
    if (irq.status() != 0U || irq.mask() != 0U || irq.pending()) return false;

    constexpr std::uint32_t vblank = 1U << 0U;
    constexpr std::uint32_t gpu = 1U << 1U;
    constexpr std::uint32_t cdrom = 1U << 2U;

    irq.request(vblank | gpu);
    if (irq.status() != (vblank | gpu) || irq.pending()) return false;

    irq.write_mask(gpu);
    if (irq.mask() != gpu || !irq.pending()) return false;

    irq.request(cdrom);
    if (irq.status() != (vblank | gpu | cdrom) || !irq.pending()) return false;

    // Writing 1 preserves a latched source; writing 0 clears it.
    irq.write_status(~(vblank | cdrom));
    if (irq.status() != gpu) return false;

    irq.write_mask(0xFFFFFFFFU);
    if (irq.mask() != InterruptController::valid_lines || !irq.pending()) return false;

    irq.write_status(0U);
    if (irq.status() != 0U || irq.pending()) return false;

    // Unsupported bits are discarded.
    irq.request(0x80000000U);
    irq.write_mask(0xFFFFFFFFU);
    if (irq.status() != 0U || irq.mask() != InterruptController::valid_lines)
        return false;

    irq.request(vblank);
    irq.reset();
    return irq.status() == 0U && irq.mask() == 0U && !irq.pending();
}
