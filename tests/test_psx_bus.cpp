#include <iostream>
#include <nemesis/mips/psx_bus.hpp>

#include <array>
#include <cstdint>
#include <type_traits>
#include <span>
#include <vector>

auto test_psx_bus() -> bool {
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::PsxBus;

    static_assert(!std::is_copy_constructible_v<PsxBus>);
    static_assert(!std::is_copy_assignable_v<PsxBus>);
    static_assert(!std::is_move_constructible_v<PsxBus>);
    static_assert(!std::is_move_assignable_v<PsxBus>);

    PsxBus bus{};
    constexpr std::uint32_t ram = 0x80012000U;
    constexpr std::uint16_t vblank = 1U << 0U;
    constexpr std::uint16_t gpu = 1U << 1U;

    if (bus.write32(ram, 0x12345678U) != MemoryAccess::success) return false;
    std::uint32_t word = 0U;
    if (bus.read32(0x00012000U, word) != MemoryAccess::success ||
        word != 0x12345678U) return false;

    // W-buffer retirement primitive accepts main RAM aliases only and
    // applies byte-enable lanes without touching adjacent bytes.
    if (!bus.can_queue_cpu_write(0x00012000U) ||
        !bus.can_queue_cpu_write(0xA0012000U) ||
        bus.can_queue_cpu_write(0x1F800000U) ||
        bus.can_queue_cpu_write(0x1F801000U)) return false;
    nemesis::mips::CpuWriteQueueEntry queued{
        0x00012000U, 0xAABBCCDDU, 0x05U};
    if (bus.retire_cpu_write(queued) != MemoryAccess::success ||
        bus.read32(ram, word) != MemoryAccess::success ||
        word != 0x12BB56DDU) return false;

    // Scratchpad is visible in KUSEG/KSEG0, but not through KSEG1.
    if (bus.write32(0x9F800000U, 0xAABBCCDDU) != MemoryAccess::success) return false;
    if (bus.read32(0x1F800000U, word) != MemoryAccess::success ||
        word != 0xAABBCCDDU) return false;
    if (bus.read32(0xBF800000U, word) != MemoryAccess::unmapped) return false;

    // BCC is a 32-bit KSEG2 register. The modeled initial value is the
    // documented BIOS-normal setup (four-word refill, instruction cache on).
    constexpr std::uint32_t bcc = 0xFFFE0130U;
    if (bus.read32(bcc, word) != MemoryAccess::success ||
        word != 0x0001E988U || !bus.instruction_cache_enabled() ||
        bus.instruction_cache_refill_words() != 4U)
        return false;
    if (bus.write32(bcc, 0x0001E888U) != MemoryAccess::success ||
        bus.read32(bcc, word) != MemoryAccess::success ||
        word != 0x0001E888U || !bus.instruction_cache_enabled() ||
        bus.instruction_cache_refill_words() != 2U)
        return false;
    // Reserved/read-as-zero BCC bits 6 and 10 are masked on write.
    if (bus.write32(bcc, 0x0001EFC8U) != MemoryAccess::success ||
        bus.read32(bcc, word) != MemoryAccess::success ||
        word != (0x0001EFC8U & ~((1U << 6U) | (1U << 10U))))
        return false;
    std::uint8_t bcc_byte = 0U;
    std::uint16_t bcc_half = 0U;
    if (bus.read8(bcc, bcc_byte) != MemoryAccess::unmapped ||
        bus.read16(bcc, bcc_half) != MemoryAccess::unmapped ||
        bus.write8(bcc, 0U) != MemoryAccess::unmapped ||
        bus.write16(bcc, 0U) != MemoryAccess::unmapped)
        return false;
    bus.reset_devices();
    if (bus.read32(bcc, word) != MemoryAccess::success || word != 0x0001E988U)
        return false;

    // DEV5_DELAY (CD-ROM) is a 32-bit memory-control register. The BIOS
    // profile is 24 DMA clocks/word; the common game profile is 40.
    constexpr std::uint32_t dev5_delay = 0x1F801018U;
    if (bus.read32(dev5_delay, word) != MemoryAccess::success ||
        word != nemesis::mips::DmaController::cdrom_dev5_bios ||
        bus.read32(0x9F801018U, word) != MemoryAccess::success ||
        word != nemesis::mips::DmaController::cdrom_dev5_bios)
        return false;
    if (bus.write32(0x9F801018U,
            nemesis::mips::DmaController::cdrom_dev5_game) != MemoryAccess::success ||
        bus.read32(dev5_delay, word) != MemoryAccess::success ||
        word != nemesis::mips::DmaController::cdrom_dev5_game)
        return false;
    // PS1 DEV5 reserved bits 21-23 and bit 30 read as zero; bit 28
    // is a write-one-to-clear error flag (currently no source sets it).
    if (bus.write32(dev5_delay, 0x70F20843U) != MemoryAccess::success ||
        bus.read32(dev5_delay, word) != MemoryAccess::success ||
        word != (0x70F20843U & ~((7U << 21U) | (1U << 28U) | (1U << 30U))))
        return false;
    bus.reset_devices();
    if (bus.read32(dev5_delay, word) != MemoryAccess::success ||
        word != nemesis::mips::DmaController::cdrom_dev5_bios)
        return false;

    // I_STAT and I_MASK expose 11 valid bits in 32-bit on-die registers.
    if (bus.write16(0x1F801070U, 0xFFFFU) != MemoryAccess::success) return false;
    std::uint16_t half = 0U;
    if (bus.read16(0x9F801070U, half) != MemoryAccess::success || half != 0U)
        return false;
    if (bus.write16(0xBF801074U, gpu) != MemoryAccess::success) return false;
    bus.interrupts().request(static_cast<std::uint32_t>(vblank | gpu));
    if (bus.read16(0x1F801074U, half) != MemoryAccess::success || half != gpu)
        return false;
    if (!bus.interrupts().pending()) return false;

    // I_STAT is write-zero-to-clear; keep GPU and clear VBlank.
    if (bus.write16(0x9F801070U, static_cast<std::uint16_t>(~vblank)) !=
        MemoryAccess::success) return false;
    if (bus.read16(0xBF801070U, half) != MemoryAccess::success || half != gpu)
        return false;

    // On-die byte/halfword stores ignore byte enables and latch the shifted
    // source on the full 32-bit register data bus.
    bus.interrupts().request(static_cast<std::uint32_t>(vblank | gpu));
    if (bus.write8(0x1F801071U, 0xFFU) != MemoryAccess::success ||
        bus.interrupts().status() != 0U)
        return false;
    if (bus.write8(0x1F801075U, 0xA5U) != MemoryAccess::success ||
        bus.interrupts().mask() != 0x500U)
        return false;
    if (bus.write16(0x1F801076U, 0xFFFFU) != MemoryAccess::success ||
        bus.interrupts().mask() != 0U)
        return false;
    if (bus.write16(0x1F801074U, gpu) != MemoryAccess::success ||
        bus.interrupts().mask() != gpu)
        return false;

    // The full-width register path exposes the 11 valid bits and preserves
    // I_STAT write-zero-to-clear semantics.
    if (bus.read32(0x1F801070U, word) != MemoryAccess::success || word != 0U)
        return false;
    if (bus.read32(0x1F801074U, word) != MemoryAccess::success || word != gpu)
        return false;
    bus.interrupts().request(static_cast<std::uint32_t>(vblank | gpu));
    if (bus.write32(0x1F801070U, ~static_cast<std::uint32_t>(vblank)) !=
            MemoryAccess::success ||
        bus.interrupts().status() != gpu)
        return false;
    if (bus.write32(0x1F801074U, 0xFFFFFFFFU) != MemoryAccess::success ||
        bus.interrupts().mask() != nemesis::mips::InterruptController::valid_lines)
        return false;
    if (bus.write32(0x1F801074U, gpu) != MemoryAccess::success) return false;

    // Byte reads remain outside this adapter's currently modeled MMIO widths.
    std::uint8_t byte = 0U;
    if (bus.read8(0x1F801070U, byte) != MemoryAccess::unmapped) return false;

    // GP0/GPUREAD share the 1F801810h port. CPU writes stream an A0h
    // upload; C0h then exposes packed VRAM pixels through GPUREAD reads.
    nemesis::mips::PsxGpu gpu_device{};
    PsxBus gpu_bus{&gpu_device};
    constexpr std::uint32_t gp0 = 0x1F801810U;
    constexpr std::uint32_t gp1 = 0x1F801814U;
    if (gpu_bus.read32(gp1, word) != MemoryAccess::success ||
        word != 0x14802000U) return false;
    if (gpu_bus.write32(gp0, 0xA0000000U) != MemoryAccess::success ||
        gpu_bus.write32(gp0, (12U << 16U) | 300U) != MemoryAccess::success ||
        gpu_bus.write32(gp0, (1U << 16U) | 3U) != MemoryAccess::success ||
        gpu_bus.write32(gp0, 0xBEEFCAFEU) != MemoryAccess::success ||
        gpu_bus.write32(gp0, 0xDEAD1234U) != MemoryAccess::success)
        return false;
    if (gpu_bus.write32(gp0, 0xC0000000U) != MemoryAccess::success ||
        gpu_bus.write32(gp0, (12U << 16U) | 300U) != MemoryAccess::success ||
        gpu_bus.write32(gp0, (1U << 16U) | 3U) != MemoryAccess::success)
        return false;
    if (gpu_bus.read32(gp1, word) != MemoryAccess::success ||
        (word & (1U << 27U)) == 0U || (word & (1U << 26U)) != 0U)
        return false;
    if (gpu_bus.read32(gp0, word) != MemoryAccess::success ||
        word != 0xBEEFCAFEU) return false;
    if (gpu_bus.read32(gp0, word) != MemoryAccess::success ||
        (word & 0xFFFFU) != 0x1234U) return false;
    // GPUREAD retains the last transferred word after the VRAM read ends.
    if (gpu_bus.read32(gp0, word) != MemoryAccess::success ||
        word != 0x00001234U) return false;
    if (gpu_bus.read32(gp1, word) != MemoryAccess::success ||
        (word & (1U << 27U)) != 0U || (word & (1U << 26U)) == 0U)
        return false;

    // GP1 display/DMA controls and IRQ acknowledge are visible in GPUSTAT
    // and connected to the PS1 interrupt controller.
    if (gpu_bus.write32(gp0, 0x1F000000U) != MemoryAccess::success ||
        gpu_bus.read32(gp1, word) != MemoryAccess::success ||
        (word & (1U << 24U)) == 0U ||
        (gpu_bus.interrupts().status() & (1U << 1U)) == 0U)
        return false;
    if (gpu_bus.write32(gp1, 0x02000000U) != MemoryAccess::success ||
        gpu_bus.read32(gp1, word) != MemoryAccess::success ||
        (word & (1U << 24U)) != 0U ||
        (gpu_bus.interrupts().status() & (1U << 1U)) != 0U)
        return false;
    if (gpu_bus.write32(gp1, 0x03000000U) != MemoryAccess::success ||
        gpu_bus.read32(gp1, word) != MemoryAccess::success ||
        (word & (1U << 23U)) != 0U)
        return false;
    if (gpu_bus.write32(gp1, 0x03000001U) != MemoryAccess::success ||
        gpu_bus.write32(gp1, 0x04000002U) != MemoryAccess::success ||
        gpu_bus.read32(gp1, word) != MemoryAccess::success ||
        (word & (1U << 23U)) == 0U ||
        ((word >> 29U) & 0x3U) != 2U)
        return false;
    if (gpu_bus.write32(gp1, 0x00000000U) != MemoryAccess::success ||
        gpu_bus.read32(gp1, word) != MemoryAccess::success ||
        word != 0x14802000U ||
        gpu_device.vram().read_pixel(300U, 12U) != 0xCAFEU) return false;

    // Timer 0 is mapped through the PS1 bus and raises IRQ4 on target.
    constexpr std::uint32_t timer0 = 0x1F801100U;
    if (bus.write16(timer0 + 8U, 2U) != MemoryAccess::success ||
        bus.write16(timer0 + 4U, (1U << 3U) | (1U << 4U) | (1U << 6U)) !=
            MemoryAccess::success)
        return false;
    bus.advance_cpu_cycles(2U);
    if (bus.read16(timer0, half) != MemoryAccess::success || half != 0U ||
        (bus.interrupts().status() & (1U << 4U)) == 0U)
        return false;

    // The partial SPU register window is connected to the bus. A write to
    // KON starts the voice cursor; ENDX becomes visible after the ADPCM block.
    PsxBus spu_bus{};
    std::array<std::uint8_t, 16U> spu_block{};
    spu_block[1U] = 0x01U; // one-shot end marker
    spu_block[2U] = 0x01U; // first ADPCM nibble
    spu_bus.spu_ram().write(0U, spu_block);
    constexpr std::uint32_t spu_voice0 = 0x1F801C00U;
    constexpr std::uint32_t spu_kon = 0x1F801D88U;
    constexpr std::uint32_t spu_endx = 0x1F801D9CU;
    constexpr std::uint32_t spu_envx = spu_voice0 + 0x0CU;
    if (spu_bus.write16(spu_voice0 + 4U, 0x1000U) != MemoryAccess::success ||
        spu_bus.write16(spu_voice0 + 6U, 0U) != MemoryAccess::success ||
        spu_bus.write16(spu_kon, 1U) != MemoryAccess::success ||
        !spu_bus.spu_playback().playing(0U) ||
        spu_bus.read16(spu_voice0 + 4U, half) != MemoryAccess::success ||
        half != 0x1000U) return false;
    (void)spu_bus.render_spu_sample();
    if (spu_bus.read16(spu_envx, half) != MemoryAccess::success || half == 0U ||
        spu_bus.write16(spu_envx, 0x7FFFU) != MemoryAccess::unmapped)
        return false;
    for (std::size_t i = 0U; i < 35U; ++i) (void)spu_bus.render_spu_sample();
    if (spu_bus.spu_playback().playing(0U) ||
        spu_bus.read16(spu_endx, half) != MemoryAccess::success ||
        (half & 1U) == 0U ||
        spu_bus.write16(spu_endx, 1U) != MemoryAccess::unmapped) return false;
    // Main SPU volume controls and current-volume readback are bus-visible.
    constexpr std::uint32_t spu_main_volume_left = 0x1F801D80U;
    constexpr std::uint32_t spu_main_volume_right = 0x1F801D82U;
    constexpr std::uint32_t spu_main_volume_left_current = 0x1F801DB8U;
    if (spu_bus.write16(spu_main_volume_left, 0x2000U) != MemoryAccess::success ||
        spu_bus.write16(spu_main_volume_right, 0x1000U) != MemoryAccess::success ||
        spu_bus.read16(spu_main_volume_left, half) != MemoryAccess::success ||
        half != 0x2000U ||
        spu_bus.read16(spu_main_volume_right, half) != MemoryAccess::success ||
        half != 0x1000U) return false;
    (void)spu_bus.render_spu_stereo_sample();
    if (spu_bus.read16(spu_main_volume_left_current, half) != MemoryAccess::success ||
        half != 0x4000U ||
        spu_bus.write16(spu_main_volume_left_current, 0U) != MemoryAccess::unmapped)
        return false;

    if (spu_bus.read8(spu_voice0, byte) != MemoryAccess::unmapped) return false;
    // SPU IRQA is connected to system IRQ9 through the CPU-visible bus.
    constexpr std::uint32_t spu_irqa = 0x1F801DA4U;
    constexpr std::uint32_t spu_status = 0x1F801DAEU;
    constexpr std::uint32_t spu_irq_control = 0x1F801DAAU;
    if (spu_bus.write16(spu_irqa, 0U) != MemoryAccess::success ||
        spu_bus.write16(spu_irq_control, 0x0040U) != MemoryAccess::success ||
        spu_bus.write16(spu_kon, 1U) != MemoryAccess::success ||
        (spu_bus.interrupts().status() & (1U << 9U)) == 0U ||
        spu_bus.read16(spu_status, half) != MemoryAccess::success ||
        (half & 0x0040U) == 0U) return false;
    if (spu_bus.write16(spu_irq_control, 0U) != MemoryAccess::success ||
        spu_bus.read16(spu_status, half) != MemoryAccess::success ||
        (half & 0x0040U) != 0U) return false;
    if (spu_bus.write16(0x1F801070U,
            static_cast<std::uint16_t>(~(1U << 9U))) != MemoryAccess::success ||
        (spu_bus.interrupts().status() & (1U << 9U)) != 0U) return false;

    spu_bus.reset_devices();
    if (spu_bus.spu_playback().playing(0U) ||
        spu_bus.read16(spu_endx, half) != MemoryAccess::success || half != 0U ||
        spu_bus.read16(spu_envx, half) != MemoryAccess::success || half != 0U)
        return false;

    // The bus exposes independent left/right voice-volume routing.
    PsxBus stereo_spu_bus{};
    std::array<std::uint8_t, 16U> stereo_block{};
    stereo_block[2U] = 0x01U;
    stereo_spu_bus.spu_ram().write(0U, stereo_block);
    if (stereo_spu_bus.write16(spu_voice0 + 0U, 0x3FFFU) != MemoryAccess::success ||
        stereo_spu_bus.write16(spu_voice0 + 2U, 0x0000U) != MemoryAccess::success ||
        stereo_spu_bus.write16(spu_voice0 + 4U, 0x1000U) != MemoryAccess::success ||
        stereo_spu_bus.write16(spu_kon, 1U) != MemoryAccess::success)
        return false;
    const auto stereo_startup = stereo_spu_bus.render_spu_stereo_sample();
    const auto stereo_sample = stereo_spu_bus.render_spu_stereo_sample();
    if (stereo_startup.left != 0 || stereo_startup.right != 0 ||
        stereo_sample.left <= 0 || stereo_sample.right != 0) return false;

    // SPU manual-write transfer: TSA is stored in 8-byte units while the
    // internal transfer pointer advances by one halfword per FIFO item.
    constexpr std::uint32_t spu_tsa = 0x1F801DA6U;
    constexpr std::uint32_t spu_fifo = 0x1F801DA8U;
    constexpr std::uint32_t spu_cnt = 0x1F801DAAU;
    constexpr std::uint32_t spu_ramctl = 0x1F801DACU;
    if (spu_bus.write16(spu_tsa, 2U) != MemoryAccess::success ||
        spu_bus.write16(spu_ramctl, 0x0004U) != MemoryAccess::success)
        return false;
    for (std::uint16_t i = 0U; i < 32U; ++i) {
        if (spu_bus.write16(spu_fifo, static_cast<std::uint16_t>(0x1000U + i)) !=
            MemoryAccess::success) return false;
    }
    if (spu_bus.write16(spu_fifo, 0xFFFFU) != MemoryAccess::unmapped ||
        spu_bus.spu_ram().read16(16U) != 0U) return false;
    if (spu_bus.write16(spu_cnt, 0x0010U) != MemoryAccess::success ||
        spu_bus.spu_ram().read16(16U) != 0x1000U ||
        spu_bus.spu_ram().read16(78U) != 0x101FU) return false;
    if (spu_bus.read16(spu_tsa, half) != MemoryAccess::success || half != 2U ||
        spu_bus.read16(0x1F801DAEU, half) != MemoryAccess::success ||
        (half & 0x003FU) != 0x0010U) return false;

    // DMA4 sound-RAM accesses must participate in the same IRQA comparator
    // as voice fetches and manual DATA transfers, in both transfer directions.
    PsxBus dma_spu_bus{};
    constexpr std::uint32_t dma4_madr = 0x1F8010C0U;
    constexpr std::uint32_t dma4_bcr = 0x1F8010C4U;
    constexpr std::uint32_t dma4_chcr = 0x1F8010C8U;
    constexpr std::uint32_t dma_dpcr = 0x1F8010F0U;
    constexpr std::uint32_t dma_ram_source = 0x80012000U;
    constexpr std::uint32_t dma_ram_destination = 0x80013000U;
    constexpr std::uint32_t dma_spu_irq_address = 0x1F801DA4U;
    constexpr std::uint32_t dma_spu_transfer_address = 0x1F801DA6U;
    constexpr std::uint32_t dma_spu_control = 0x1F801DAAU;
    constexpr std::uint32_t dma_spu_ram_control = 0x1F801DACU;
    constexpr std::uint32_t dma_spu_status = 0x1F801DAEU;
    constexpr std::uint32_t dma_block = (1U << 16U) | 1U;
    constexpr std::uint32_t dma4_enable = 1U << 19U;
    if (dma_spu_bus.write16(dma_spu_ram_control, 0x0004U) != MemoryAccess::success ||
        dma_spu_bus.write16(dma_spu_irq_address, 2U) != MemoryAccess::success ||
        dma_spu_bus.write16(dma_spu_transfer_address, 2U) != MemoryAccess::success ||
        dma_spu_bus.write16(dma_spu_control, 0x0060U) != MemoryAccess::success ||
        dma_spu_bus.write32(dma_dpcr, 0x07654321U | dma4_enable) != MemoryAccess::success ||
        dma_spu_bus.write32(dma_ram_source, 0xAABBCCDDU) != MemoryAccess::success ||
        dma_spu_bus.write32(dma4_madr, 0x00012000U) != MemoryAccess::success ||
        dma_spu_bus.write32(dma4_bcr, dma_block) != MemoryAccess::success ||
        dma_spu_bus.write32(dma4_chcr, 0x01000201U) != MemoryAccess::success)
        return false;
    dma_spu_bus.advance_cpu_cycles(220U);
    if (dma_spu_bus.spu_ram().read16(16U) != 0xCCDDU ||
        dma_spu_bus.spu_ram().read16(18U) != 0xAABBU ||
        (dma_spu_bus.interrupts().status() & (1U << 9U)) == 0U ||
        dma_spu_bus.read16(dma_spu_status, half) != MemoryAccess::success ||
        (half & 0x0040U) == 0U) return false;

    if (dma_spu_bus.write16(dma_spu_control, 0x0020U) != MemoryAccess::success ||
        dma_spu_bus.write16(0x1F801070U,
            static_cast<std::uint16_t>(~(1U << 9U))) != MemoryAccess::success ||
        dma_spu_bus.write16(dma_spu_transfer_address, 2U) != MemoryAccess::success ||
        dma_spu_bus.write16(dma_spu_control, 0x0070U) != MemoryAccess::success ||
        dma_spu_bus.write32(dma4_madr, 0x00013000U) != MemoryAccess::success ||
        dma_spu_bus.write32(dma4_bcr, dma_block) != MemoryAccess::success ||
        dma_spu_bus.write32(dma4_chcr, 0x01000200U) != MemoryAccess::success)
        return false;
    dma_spu_bus.advance_cpu_cycles(220U);
    if (dma_spu_bus.read32(dma_ram_destination, word) != MemoryAccess::success ||
        word != 0xAABBCCDDU ||
        (dma_spu_bus.interrupts().status() & (1U << 9U)) == 0U ||
        dma_spu_bus.read16(dma_spu_status, half) != MemoryAccess::success ||
        (half & 0x0040U) == 0U) return false;

    if (dma_spu_bus.write16(dma_spu_control, 0x0030U) != MemoryAccess::success ||
        dma_spu_bus.write16(0x1F801070U,
            static_cast<std::uint16_t>(~(1U << 9U))) != MemoryAccess::success)
        return false;

    // Capture RAM is written at the SPU sample cadence. RAM_CTRL bits 3-2
    // gate capture; the four 0x400-byte rings contain CD L/R and voice 1/3.
    PsxBus capture_bus{};
    constexpr std::uint32_t capture_ram_control = 0x1F801DACU;
    constexpr std::uint32_t capture_irqa = 0x1F801DA4U;
    constexpr std::uint32_t capture_spu_control = 0x1F801DAAU;
    constexpr std::uint32_t capture_status = 0x1F801DAEU;
    if (capture_bus.write16(capture_ram_control, 0U) != MemoryAccess::success ||
        capture_bus.write16(capture_irqa, 0U) != MemoryAccess::success ||
        capture_bus.write16(capture_spu_control, 0x0040U) != MemoryAccess::success)
        return false;
    (void)capture_bus.render_spu_stereo_sample(0x1234, 0x5678);
    if (capture_bus.spu_ram().read16(0U) != 0U ||
        (capture_bus.interrupts().status() & (1U << 9U)) != 0U)
        return false;
    if (capture_bus.write16(capture_ram_control, 0x0004U) != MemoryAccess::success)
        return false;
    (void)capture_bus.render_spu_stereo_sample(0x1234, 0x5678);
    if (capture_bus.spu_ram().read16(0U) != 0x1234U ||
        capture_bus.spu_ram().read16(0x0400U) != 0x5678U ||
        (capture_bus.interrupts().status() & (1U << 9U)) == 0U ||
        capture_bus.read16(capture_status, half) != MemoryAccess::success ||
        (half & 0x0040U) == 0U)
        return false;
    (void)capture_bus.write16(capture_spu_control, 0U);
    (void)capture_bus.write16(0x1F801070U,
        static_cast<std::uint16_t>(~(1U << 9U)));
    (void)capture_bus.render_spu_stereo_sample(0x2345, 0x6789);
    if (capture_bus.spu_ram().read16(2U) != 0x2345U ||
        capture_bus.spu_ram().read16(0x0402U) != 0x6789U)
        return false;

    // The XA decoder feeds CD PCM into the SPU capture path at render time.
    PsxBus audio_bus{};
    nemesis::mips::PsxAudioPipeline audio_pipeline{};
    audio_bus.set_audio_pipeline(&audio_pipeline);
    constexpr std::uint32_t audio_ram_control = 0x1F801DACU;
    const std::array<std::int16_t, 4U> cd_pcm{12000, -12000, 8000, -8000};
    audio_pipeline.cd_input().submit_pcm_sector(123U, 37800U, 2U, cd_pcm);
    if (audio_bus.write16(audio_ram_control, 0x0004U) != MemoryAccess::success)
        return false;
    constexpr std::uint32_t cd_volume_left = 0x1F801DB0U;
    constexpr std::uint32_t cd_volume_right = 0x1F801DB2U;
    if (audio_bus.write16(cd_volume_left, 0x3FFFU) != MemoryAccess::success ||
        audio_bus.write16(cd_volume_right, 0x3FFFU) != MemoryAccess::success)
        return false;
    const auto cd_mixed = audio_bus.render_spu_stereo_sample();
    if (audio_bus.spu_ram().read16(0U) < 11998U ||
        audio_bus.spu_ram().read16(0U) > 12000U ||
        static_cast<std::int16_t>(audio_bus.spu_ram().read16(0x0400U)) > -11998 ||
        static_cast<std::int16_t>(audio_bus.spu_ram().read16(0x0400U)) < -12000 ||
        cd_mixed.left < 11980 || cd_mixed.left > 12000 ||
        cd_mixed.right > -11980 || cd_mixed.right < -12000)
        return false;
    if (audio_bus.read16(cd_volume_left, half) != MemoryAccess::success ||
        half != 0x3FFFU ||
        audio_bus.read16(cd_volume_right, half) != MemoryAccess::success ||
        half != 0x3FFFU)
        return false;

    // SPU reverb registers, CD-input send routing and wet output are connected
    // through the bus. The two-frame decimator advances the 22.05 kHz DSP once.
    PsxBus reverb_bus{};
    constexpr std::uint32_t spu_control = 0x1F801DAAU;
    constexpr std::uint32_t esa = 0x1F801DA2U;
    constexpr std::uint32_t eon0 = 0x1F801D98U;
    constexpr std::uint32_t avoll = 0x1F801DB0U;
    constexpr std::uint32_t avolr = 0x1F801DB2U;
    constexpr std::uint32_t evoll = 0x1F801D84U;
    constexpr std::uint32_t evolr = 0x1F801D86U;
    constexpr std::uint32_t rev = 0x1F801DC0U;
    if (reverb_bus.write16(0x1F801DACU, 0U) != MemoryAccess::success ||
        reverb_bus.write16(0x1F801D80U, 0x2000U) != MemoryAccess::success ||
        reverb_bus.write16(0x1F801D82U, 0x2000U) != MemoryAccess::success ||
        reverb_bus.write16(esa, 0x0100U) != MemoryAccess::success ||
        reverb_bus.write16(eon0, 0U) != MemoryAccess::success ||
        reverb_bus.write16(spu_control, 0x0004U) != MemoryAccess::success ||
        reverb_bus.write16(avoll, 0x3FFFU) != MemoryAccess::success ||
        reverb_bus.write16(avolr, 0x3FFFU) != MemoryAccess::success ||
        reverb_bus.write16(evoll, 0x7FFFU) != MemoryAccess::success ||
        reverb_bus.write16(evolr, 0x7FFFU) != MemoryAccess::success ||
        reverb_bus.write16(rev + 3U * 2U, 0x7FFFU) != MemoryAccess::success ||
        reverb_bus.write16(rev + 4U * 2U, 0U) != MemoryAccess::success ||
        reverb_bus.write16(rev + 5U * 2U, 0U) != MemoryAccess::success ||
        reverb_bus.write16(rev + 6U * 2U, 0U) != MemoryAccess::success ||
        reverb_bus.write16(rev + 8U * 2U, 0x7FFFU) != MemoryAccess::success ||
        reverb_bus.write16(rev + 9U * 2U, 0x7FFFU) != MemoryAccess::success ||
        reverb_bus.write16(rev + 12U * 2U, 0U) != MemoryAccess::success ||
        reverb_bus.write16(rev + 13U * 2U, 1U) != MemoryAccess::success ||
        reverb_bus.write16(rev + 26U * 2U, 2U) != MemoryAccess::success ||
        reverb_bus.write16(rev + 27U * 2U, 2U) != MemoryAccess::success ||
        reverb_bus.write16(rev + 28U * 2U, 3U) != MemoryAccess::success ||
        reverb_bus.write16(rev + 29U * 2U, 3U) != MemoryAccess::success)
        return false;
    reverb_bus.spu_ram().write_spu16(0x0800U, 12000U);
    reverb_bus.spu_ram().write_spu16(0x0808U, static_cast<std::uint16_t>(-12000));
    const auto reverb_dry = reverb_bus.render_spu_stereo_sample(12000, -12000);
    const auto reverb_wet = reverb_bus.render_spu_stereo_sample(12000, -12000);
    if (reverb_dry.left < 5980 || reverb_dry.left > 6000 ||
        reverb_wet.left < 11800 || reverb_wet.left > 12000 ||
        reverb_dry.right > -5980 || reverb_dry.right < -6000 ||
        reverb_wet.right > -11800 || reverb_wet.right < -12000) {
        std::uint16_t rev_vcomb1 = 0U, rev_mlcomb1 = 0U, rev_mrcomb1 = 0U;
        std::uint16_t rev_mlapf1 = 0U, rev_mlapf2 = 0U;
        (void)reverb_bus.read16(rev + 3U * 2U, rev_vcomb1);
        (void)reverb_bus.read16(rev + 12U * 2U, rev_mlcomb1);
        (void)reverb_bus.read16(rev + 13U * 2U, rev_mrcomb1);
        (void)reverb_bus.read16(rev + 26U * 2U, rev_mlapf1);
        (void)reverb_bus.read16(rev + 28U * 2U, rev_mlapf2);
        std::cerr << "[PSX-BUS-TEST] reverb mix values dry="
            << reverb_dry.left << "," << reverb_dry.right
            << " wet=" << reverb_wet.left << "," << reverb_wet.right
            << " regs=" << rev_vcomb1 << "," << rev_mlcomb1 << ","
            << rev_mrcomb1 << "," << rev_mlapf1 << "," << rev_mlapf2
            << " ram=" << reverb_bus.spu_ram().read16(0x0800U) << ","
            << reverb_bus.spu_ram().read16(0x0808U) << "\\n";
        return false;
    }

    // Without an attached GPU, GP0 and GPUREAD remain explicitly unmapped.
    if (bus.write32(gp0, 0U) != MemoryAccess::unmapped ||
        bus.read32(gp0, word) != MemoryAccess::unmapped) return false;

    // DMA registers are mapped as aligned 32-bit registers; unrelated I/O
    // registers and BIOS remain unmapped rather than returning fabricated data.
    if (bus.read32(0x1F801080U, word) != MemoryAccess::success || word != 0U)
        return false;
    if (bus.read32(0x1F801100U, word) != MemoryAccess::unmapped) return false;
    if (bus.read32(0xBFC00000U, word) != MemoryAccess::unmapped) return false;

    // A user-provided 512 KiB BIOS image is copied into the read-only
    // 0x1FC00000 ROM window, visible through the KSEG1 reset-vector alias.
    PsxBus bios_bus{};
    std::vector<std::byte> bios_image(PsxBus::bios_rom_size);
    bios_image[0U] = std::byte{0x78};
    bios_image[1U] = std::byte{0x56};
    bios_image[2U] = std::byte{0x34};
    bios_image[3U] = std::byte{0x12};
    bios_image.back() = std::byte{0xA5};
    if (bios_bus.load_bios_rom(std::span<const std::byte>{bios_image}.first(
            bios_image.size() - 1U)) ||
        bios_bus.bios_rom_loaded() ||
        !bios_bus.load_bios_rom(bios_image) ||
        !bios_bus.bios_rom_loaded())
        return false;
    std::uint8_t bios_byte = 0U;
    std::uint16_t bios_half = 0U;
    std::uint32_t bios_word = 0U;
    if (bios_bus.read8(0xBFC00000U, bios_byte) != MemoryAccess::success ||
        bios_byte != 0x78U ||
        bios_bus.read8(0x9FC00000U, bios_byte) != MemoryAccess::success ||
        bios_byte != 0x78U ||
        bios_bus.read32(0x9FC00000U, bios_word) != MemoryAccess::success ||
        bios_word != 0x12345678U ||
        bios_bus.read16(0x1FC00000U, bios_half) != MemoryAccess::success ||
        bios_half != 0x5678U ||
        bios_bus.load_bios_rom(std::span<const std::byte>{bios_image}.first(
            bios_image.size() - 1U)) ||
        bios_bus.read8(0xBFC00000U, bios_byte) != MemoryAccess::success ||
        bios_byte != 0x78U ||
        bios_bus.read32(0xBFC00000U, bios_word) != MemoryAccess::success ||
        bios_word != 0x12345678U ||
        bios_bus.read8(0xBFC7FFFFU, bios_byte) != MemoryAccess::success ||
        bios_byte != 0xA5U ||
        bios_bus.read16(0xBFC7FFFFU, bios_half) != MemoryAccess::unmapped ||
        bios_bus.read32(0xBFC7FFFCU, bios_word) != MemoryAccess::success ||
        bios_word != 0xA5000000U ||
        bios_bus.read32(0xBFC7FFFDU, bios_word) != MemoryAccess::unmapped ||
        bios_bus.write32(0xBFC00000U, 0U) != MemoryAccess::unmapped)
        return false;
    bios_bus.unload_bios_rom();
    if (bios_bus.bios_rom_loaded() ||
        bios_bus.read32(0xBFC00000U, bios_word) != MemoryAccess::unmapped)
        return false;

    // GPU-domain timing events reach the timer and IRQ devices through
    // the same bus that owns the CPU-visible MMIO registers.
    PsxBus timing_bus{};
    constexpr std::uint32_t timer0_base =
        nemesis::mips::TimerController::base_address;
    constexpr std::uint32_t timer1_base =
        timer0_base + nemesis::mips::TimerController::timer_stride;
    constexpr std::uint32_t timer_target_irq =
        nemesis::mips::TimerController::mode_irq_target |
        nemesis::mips::TimerController::mode_irq_repeat | (1U << 8U);
    if (timing_bus.write16(timer0_base + 8U, 1U) != MemoryAccess::success ||
        timing_bus.write16(timer0_base + 4U, timer_target_irq) != MemoryAccess::success ||
        !timing_bus.advance_video_timing_event({
            1U, nemesis::mips::VideoTimingEventKind::dot_clock_pulse}) ||
        timing_bus.read16(timer0_base, half) != MemoryAccess::success ||
        half != 1U ||
        timing_bus.read32(0x1F801070U, word) != MemoryAccess::success ||
        (word & (1U << 4U)) == 0U)
        return false;

    // Timer 1's HBlank clock remains distinct from its VBlank sync gate.
    const auto timer1_sync_mode3 = static_cast<std::uint16_t>(
        nemesis::mips::TimerController::mode_sync_enable | (3U << 1U) |
        (1U << 8U));
    if (timing_bus.write16(timer1_base + 4U, timer1_sync_mode3) !=
            MemoryAccess::success ||
        !timing_bus.advance_video_timing_event({
            2U, nemesis::mips::VideoTimingEventKind::hblank_clock_pulse}) ||
        timing_bus.read16(timer1_base, half) != MemoryAccess::success ||
        half != 0U ||
        !timing_bus.advance_video_timing_event({
            3U, nemesis::mips::VideoTimingEventKind::vblank_enter}) ||
        !timing_bus.advance_video_timing_event({
            4U, nemesis::mips::VideoTimingEventKind::hblank_clock_pulse}) ||
        timing_bus.read16(timer1_base, half) != MemoryAccess::success ||
        half != 1U ||
        !timing_bus.advance_video_timing_event({
            5U, nemesis::mips::VideoTimingEventKind::vblank_exit}))
        return false;

    // A bus/device reset must also reset an attached GPU's private IRQ latch,
    // not only the CPU-visible I_STAT register.
    nemesis::mips::PsxGpu gpu_reset_device{};
    PsxBus gpu_reset_bus{&gpu_reset_device};
    constexpr std::uint32_t gpu_irq_line = 1U << 1U;
    gpu_reset_bus.interrupts().write_mask(gpu_irq_line);
    if (gpu_reset_bus.write32(0x1F801810U, 0x1F000000U) !=
            MemoryAccess::success)
        return false;
    std::uint32_t gpu_status = 0U;
    if (gpu_reset_bus.read32(0x1F801814U, gpu_status) != MemoryAccess::success ||
        (gpu_status & (1U << 24U)) == 0U ||
        gpu_reset_bus.read32(0x1F801070U, word) != MemoryAccess::success ||
        (word & gpu_irq_line) == 0U)
        return false;
    gpu_reset_bus.reset_devices();
    if (gpu_reset_bus.read32(0x1F801814U, gpu_status) != MemoryAccess::success ||
        (gpu_status & (1U << 24U)) != 0U ||
        (gpu_status & (1U << 23U)) == 0U ||
        gpu_reset_bus.read32(0x1F801070U, word) != MemoryAccess::success ||
        (word & gpu_irq_line) != 0U)
        return false;

    // Replacing or detaching a GPU must remove the old interrupt callback.
    nemesis::mips::PsxGpu previous_gpu{};
    nemesis::mips::PsxGpu replacement_gpu{};
    {
        PsxBus attachment_bus{&previous_gpu};
        attachment_bus.set_gpu_device(&replacement_gpu);
        if (previous_gpu.write_gp0(0x1F000000U) != MemoryAccess::success ||
            (attachment_bus.interrupts().status() & gpu_irq_line) != 0U)
            return false;
        if (replacement_gpu.write_gp0(0x1F000000U) != MemoryAccess::success ||
            (attachment_bus.interrupts().status() & gpu_irq_line) == 0U)
            return false;
        // Clear the IRQ raised while the replacement GPU was attached so the
        // following assertion detects only an incorrectly retained callback.
        attachment_bus.interrupts().write_status(0xFFFDU);
        if ((attachment_bus.interrupts().status() & gpu_irq_line) != 0U)
            return false;
        attachment_bus.set_gpu_dma_sink(nullptr);
        (void)replacement_gpu.write_gp1(0x02000000U);
        if (replacement_gpu.write_gp0(0x1F000000U) != MemoryAccess::success ||
            (attachment_bus.interrupts().status() & gpu_irq_line) != 0U)
            return false;
    }

    // A GPU that outlives its bus must be detached before the bus controller
    // is destroyed; subsequent standalone GPU commands must remain safe.
    nemesis::mips::PsxGpu surviving_gpu{};
    {
        PsxBus temporary_bus{&surviving_gpu};
    }
    if (surviving_gpu.write_gp0(0x1F000000U) != MemoryAccess::success)
        return false;

    bus.reset_devices();
    return bus.read16(0x1F801070U, half) == MemoryAccess::success &&
        half == 0U && !bus.interrupts().pending();
}
