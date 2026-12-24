#include <nemesis/mips/psx_bus.hpp>

#include <array>
#include <cstddef>
#include <cstdio>
#include <memory>

#include <cstdint>
#include <vector>

namespace {
class TestMdecDmaEndpoint final : public nemesis::mips::MdecDmaEndpoint {
public:
    [[nodiscard]] auto can_accept_input() const noexcept -> bool override {
        return accept_input;
    }
    [[nodiscard]] auto write_input(std::uint32_t word) noexcept -> bool override {
        if (!accept_input) return false;
        input_words.push_back(word);
        return true;
    }
    [[nodiscard]] auto has_output() const noexcept -> bool override {
        return output_index < output_words.size();
    }
    [[nodiscard]] auto has_output_request() const noexcept -> bool override {
        return output_request && has_output();
    }
    [[nodiscard]] auto read_output(std::uint32_t& word) noexcept -> bool override {
        if (!has_output()) return false;
        word = output_words[output_index++];
        if (output_index == 1U) output_request = false;
        return true;
    }
    bool accept_input{true};
    bool output_request{true};
    std::vector<std::uint32_t> input_words{};
    std::vector<std::uint32_t> output_words{};
    std::size_t output_index{};
};

class TestPioDmaEndpoint final : public nemesis::mips::PioDmaEndpoint {
public:
    [[nodiscard]] auto can_accept_input() const noexcept -> bool override {
        return accept_input;
    }
    [[nodiscard]] auto write_input(std::uint32_t word) noexcept -> bool override {
        if (!accept_input) return false;
        input_words.push_back(word);
        return true;
    }
    [[nodiscard]] auto has_output() const noexcept -> bool override {
        return output_index < output_words.size();
    }
    [[nodiscard]] auto read_output(std::uint32_t& word) noexcept -> bool override {
        if (!has_output()) return false;
        word = output_words[output_index++];
        return true;
    }
    bool accept_input{true};
    std::vector<std::uint32_t> input_words{};
    std::vector<std::uint32_t> output_words{};
    std::size_t output_index{};
};

class TestGpuDmaSink final : public nemesis::mips::GpuDmaSink {
public:
    [[nodiscard]] auto write_gp0(std::uint32_t value) noexcept
        -> nemesis::mips::MemoryAccess override {
        if (fail) return nemesis::mips::MemoryAccess::unmapped;
        words.push_back(value);
        return nemesis::mips::MemoryAccess::success;
    }
    bool fail{};
    std::vector<std::uint32_t> words{};
};
constexpr auto dpcr_priority_matrix_is_consistent() noexcept -> bool {
    using nemesis::mips::DmaController;
    for (std::size_t first = 0U; first < 7U; ++first) {
        for (std::size_t second = first + 1U; second < 7U; ++second) {
            for (std::uint32_t first_priority = 0U; first_priority < 8U; ++first_priority) {
                for (std::uint32_t second_priority = 0U; second_priority < 8U; ++second_priority) {
                    const auto first_nibble = (first_priority | 0x8U) << (first * 4U);
                    const auto second_nibble = (second_priority | 0x8U) << (second * 4U);
                    const auto dpcr = first_nibble | second_nibble;
                    const auto expected = first_priority < second_priority
                        ? static_cast<int>(first)
                        : static_cast<int>(second);
                    const auto mask = static_cast<std::uint8_t>(
                        (1U << first) | (1U << second));
                    if (DmaController::select_priority_winner(dpcr, mask) != expected)
                        return false;
                }
            }
        }
    }

    // Requesting a disabled channel must never create a winner.
    for (std::size_t channel = 0U; channel < 7U; ++channel) {
        const auto mask = static_cast<std::uint8_t>(1U << channel);
        if (DmaController::select_priority_winner(0U, mask) != -1)
            return false;
    }

    return true;
}

static_assert(dpcr_priority_matrix_is_consistent());

constexpr auto dpcr_equal_priority_age_is_consistent() noexcept -> bool {
    using nemesis::mips::DmaController;
    // Exercise every DMA channel in one equal-priority arbitration ring.
    // Reset ranks make DMA6 oldest; each grant moves its channel to newest.
    constexpr std::uint32_t equal = 0x08888888U;
    constexpr auto requesters = static_cast<std::uint8_t>(0x7FU);
    constexpr std::array<int, 14U> expected{
        6, 5, 4, 3, 2, 1, 0,
        6, 5, 4, 3, 2, 1, 0
    };
    auto ranks = DmaController::reset_arbitration_ranks();
    for (const auto channel : expected) {
        const auto winner = DmaController::select_priority_winner(
            equal, requesters, ranks);
        if (winner != channel) return false;
        DmaController::record_arbitration_grant(
            ranks, static_cast<std::size_t>(winner));
    }
    return true;
}
static_assert(dpcr_equal_priority_age_is_consistent());
} // namespace

auto test_dma_controller() -> bool {
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::PsxBus;
    using nemesis::mips::DmaController;
    const auto fail = [](int line) { std::fprintf(stderr, "[DMA TEST] failed at line %d\n", line); return false; };

    // DPCR priority decode: lower priority number wins; on a tie the
    // higher channel number wins. Disabled channels cannot be selected.
    constexpr std::uint32_t priority_dpcr =
        (0xAU << 12U) | (0x9U << 16U); // DMA3 prio 2, DMA4 prio 1.
    constexpr std::uint32_t equal_priority_dpcr =
        (0x9U << 12U) | (0x9U << 16U);
    static_assert(DmaController::channel_priority(priority_dpcr, 3U) == 2U);
    static_assert(DmaController::channel_priority(priority_dpcr, 4U) == 1U);
    static_assert(DmaController::channel_enabled(priority_dpcr, 3U));
    static_assert(DmaController::channel_enabled(priority_dpcr, 4U));
    static_assert(DmaController::select_priority_winner(
        priority_dpcr, (1U << 3U) | (1U << 4U)) == 4);
    static_assert(DmaController::select_priority_winner(
        equal_priority_dpcr, (1U << 3U) | (1U << 4U)) == 4);
    static_assert(DmaController::select_priority_winner(
        0x00001000U, 1U << 3U) == -1);
    static_assert(DmaController::channel_priority(0U, 7U) == 0xFFU);

    constexpr std::uint32_t madr = 0x1F8010E0U;
    constexpr std::uint32_t bcr = 0x1F8010E4U;
    constexpr std::uint32_t chcr = 0x1F8010E8U;
    constexpr std::uint32_t dpcr = 0x1F8010F0U;
    constexpr std::uint32_t dicr = 0x1F8010F4U;
    constexpr std::uint32_t arbitration_state = 0x1F8010F8U;
    constexpr std::uint32_t dev4_delay = 0x1F801014U;
    constexpr std::uint32_t com_delay = 0x1F801020U;
    constexpr std::uint32_t destination = 0x00001000U;
    std::uint32_t word = 0U;

    // DEV4_DELAY is CPU-visible and defaults to the retail BIOS value.
    // COM_DELAY retains measured writable bits 16-17 (FFFF4321 -> 00034321).
    PsxBus dev4_register_bus{};
    if (dev4_register_bus.read32(dev4_delay, word) != MemoryAccess::success ||
        word != 0x200931E1U ||
        dev4_register_bus.write32(dev4_delay, 0x220931E1U) != MemoryAccess::success ||
        dev4_register_bus.read32(dev4_delay, word) != MemoryAccess::success ||
        word != 0x220931E1U ||
        dev4_register_bus.read32(com_delay, word) != MemoryAccess::success ||
        word != 0x00001325U ||
        dev4_register_bus.write32(com_delay, 0xFFFF4321U) != MemoryAccess::success ||
        dev4_register_bus.read32(com_delay, word) != MemoryAccess::success ||
        word != 0x00034321U) return fail(__LINE__);

    // Hardware-observed register masks: MADR is 24-bit; OTC CHCR preserves
    // bits 30/28/24 and always reads bit 1 as set.
    PsxBus register_bus{};
    if (register_bus.write32(madr, 0xFFFFFFFFU) != MemoryAccess::success ||
        register_bus.read32(madr, word) != MemoryAccess::success ||
        word != 0x00FFFFFFU) return fail(__LINE__);
    if (register_bus.write32(bcr, 0xFFFFFFFFU) != MemoryAccess::success ||
        register_bus.read32(bcr, word) != MemoryAccess::success ||
        word != 0xFFFFFFFFU) return fail(__LINE__);
    if (register_bus.write32(chcr, 0xFFFFFFFFU) != MemoryAccess::success ||
        register_bus.read32(chcr, word) != MemoryAccess::success ||
        word != 0x51000002U) return fail(__LINE__);
    if (register_bus.write32(dicr, 1U << 15U) != MemoryAccess::success ||
        register_bus.read32(dicr, word) != MemoryAccess::success ||
        (word & 0x80008000U) != 0x80008000U) return fail(__LINE__);

    // DICR arbitration state exposes the seven 3-bit age ranks and ignores writes.
    constexpr auto reset_ranks = DmaController::reset_arbitration_ranks();
    constexpr auto packed_reset_ranks = [] {
        std::uint32_t value = 0U;
        constexpr auto ranks = DmaController::reset_arbitration_ranks();
        for (std::size_t channel = 0U; channel < ranks.size(); ++channel)
            value |= static_cast<std::uint32_t>(ranks[channel]) << (channel * 3U);
        return value;
    }();
    (void)reset_ranks;
    if (register_bus.read32(arbitration_state, word) != MemoryAccess::success ||
        word != packed_reset_ranks ||
        register_bus.write32(arbitration_state, 0xFFFFFFFFU) != MemoryAccess::success ||
        register_bus.read32(arbitration_state, word) != MemoryAccess::success ||
        word != packed_reset_ranks) return fail(__LINE__);

    PsxBus bus{};
    if (bus.write32(destination, 0xDEADBEEFU) != MemoryAccess::success)
        return fail(__LINE__);
    if (bus.write32(madr, destination) != MemoryAccess::success ||
        bus.write32(bcr, 3U) != MemoryAccess::success ||
        bus.write32(dicr, (1U << 22U)) != MemoryAccess::success)
        return fail(__LINE__);

    // OTC can be armed while its DPCR master-enable is off; it must wait.
    if (bus.write32(chcr, 0x11000000U) != MemoryAccess::success)
        return fail(__LINE__);
    if (bus.read32(chcr, word) != MemoryAccess::success ||
        (word & (1U << 24U)) == 0U) return fail(__LINE__);
    if (bus.read32(destination, word) != MemoryAccess::success ||
        word != 0xDEADBEEFU) return fail(__LINE__);

    // Enabling DMA6 creates a bus request; OTC then writes one word per
    // granted system clock and keeps MADR/BCR at their programmed values.
    if (bus.write32(dpcr, 0x08000000U) != MemoryAccess::success ||
        bus.cpu_bus_available())
        return fail(__LINE__);
    if (bus.read32(chcr, word) != MemoryAccess::success ||
        (word & (1U << 24U)) == 0U ||
        (word & (1U << 28U)) == 0U ||
        (word & (1U << 1U)) == 0U) return fail(__LINE__);
    // Three startup clocks elapse before the first OTC word is granted.
    bus.advance_cpu_cycles(4U);
    if (bus.read32(destination, word) != MemoryAccess::success ||
        word != destination - 4U ||
        bus.cpu_bus_available()) return fail(__LINE__);
    bus.advance_cpu_cycles(2U);
    if (bus.read32(chcr, word) != MemoryAccess::success ||
        (word & ((1U << 24U) | (1U << 28U))) != 0U ||
        (word & (1U << 1U)) == 0U ||
        !bus.cpu_bus_available()) return fail(__LINE__);
    if (bus.read32(destination, word) != MemoryAccess::success ||
        word != destination - 4U) return fail(__LINE__);
    if (bus.read32(destination - 4U, word) != MemoryAccess::success ||
        word != destination - 8U) return fail(__LINE__);
    if (bus.read32(destination - 8U, word) != MemoryAccess::success ||
        word != 0x00FFFFFFU) return fail(__LINE__);
    if (bus.read32(madr, word) != MemoryAccess::success ||
        word != destination ||
        bus.read32(bcr, word) != MemoryAccess::success || word != 3U)
        return fail(__LINE__);

    // Runtime arbitration: a priority-0 OTC request must win over a
    // simultaneously requesting priority-7 SPU block. After OTC's word,
    // the still-requesting SPU channel keeps the CPU off the external bus.
    {
        PsxBus priority_bus{};
        constexpr std::uint32_t priority_spu_madr = DmaController::channel_base + 0x40U;
        constexpr std::uint32_t priority_spu_bcr = DmaController::channel_base + 0x44U;
        constexpr std::uint32_t priority_spu_chcr = DmaController::channel_base + 0x48U;
        constexpr std::uint32_t priority_otc_destination = 0x00003000U;
        constexpr std::uint32_t priority_spu_source = 0x00005000U;
        if (priority_bus.write32(priority_spu_source, 0xA1B2C3D4U) !=
                MemoryAccess::success ||
            priority_bus.write16(0x1F801DA6U, 2U) != MemoryAccess::success ||
            priority_bus.write16(0x1F801DACU, 0x0004U) != MemoryAccess::success ||
            priority_bus.write16(0x1F801DAAU, 0x0020U) != MemoryAccess::success ||
            // DMA4 priority 7 + enable; DMA6 priority 0 + enable.
            priority_bus.write32(dpcr, 0x080F0000U) != MemoryAccess::success ||
            priority_bus.write32(priority_spu_madr, priority_spu_source) !=
                MemoryAccess::success ||
            priority_bus.write32(priority_spu_bcr, 0x00020001U) !=
                MemoryAccess::success ||
            priority_bus.write32(priority_spu_chcr, 0x01000201U) !=
                MemoryAccess::success ||
            priority_bus.write32(madr, priority_otc_destination) !=
                MemoryAccess::success ||
            priority_bus.write32(bcr, 1U) != MemoryAccess::success ||
            priority_bus.write32(chcr, 0x11000000U) != MemoryAccess::success)
            return fail(__LINE__);
        // SPU's first block starts immediately while OTC is in its three-clock
        // startup window. At the SPU FIFO wait between blocks, priority-0 OTC
        // must win over the still-pending priority-7 SPU request.
        priority_bus.advance_cpu_cycles(220U);
        if (priority_bus.spu_ram().read16(16U) != 0xC3D4U ||
            priority_bus.spu_ram().read16(18U) != 0xA1B2U ||
            priority_bus.read32(priority_otc_destination, word) !=
                MemoryAccess::success || word != 0U)
            return fail(__LINE__);
        if (priority_bus.read32(priority_spu_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) == 0U)
            return fail(__LINE__);
        // One-word SPU block FIFO drain (64 cycles) plus calibrated overhead (72),
        // minus the three-cycle RAM-to-SPU adjustment, then OTC gets the grant.
        priority_bus.advance_cpu_cycles(134U);
        if (priority_bus.read32(priority_otc_destination, word) !=
                MemoryAccess::success || word != 0x00FFFFFFU ||
            priority_bus.read32(priority_spu_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) == 0U ||
            priority_bus.cpu_bus_available())
            return fail(__LINE__);
        priority_bus.advance_cpu_cycles(220U);
        if (priority_bus.read32(priority_spu_chcr, word) !=
                MemoryAccess::success || (word & (1U << 24U)) != 0U ||
            !priority_bus.cpu_bus_available())
            return fail(__LINE__);
    }

    // Runtime arbitration across GPU DMA2 and OTC DMA6: DMA6 has priority
    // 0 while DMA2 has priority 7, so the OTC word must be granted first.
    {
        TestGpuDmaSink priority_gpu_sink{};
        PsxBus priority_gpu_bus{&priority_gpu_sink};
        constexpr std::uint32_t priority_gpu_node = 0x00004000U;
        constexpr std::uint32_t priority_gpu_madr = DmaController::channel_base + 0x20U;
        constexpr std::uint32_t priority_gpu_bcr = DmaController::channel_base + 0x24U;
        constexpr std::uint32_t priority_gpu_chcr = DmaController::channel_base + 0x28U;
        constexpr std::uint32_t priority_otc_destination = 0x00005000U;
        if (priority_gpu_bus.write32(priority_gpu_node,
                (1U << 24U) | 0x00FFFFFFU) != MemoryAccess::success ||
            priority_gpu_bus.write32(priority_gpu_node + 4U, 0xDEADBEEFU) !=
                MemoryAccess::success ||
            priority_gpu_bus.write32(priority_otc_destination, 0x12345678U) !=
                MemoryAccess::success ||
            // DMA2 priority 7 + enable; DMA6 priority 0 + enable.
            priority_gpu_bus.write32(dpcr, 0x08000F00U) != MemoryAccess::success ||
            priority_gpu_bus.write32(priority_gpu_madr, priority_gpu_node) !=
                MemoryAccess::success ||
            priority_gpu_bus.write32(priority_gpu_bcr, 0U) != MemoryAccess::success ||
            priority_gpu_bus.write32(priority_gpu_chcr, 0x01000401U) !=
                MemoryAccess::success ||
            priority_gpu_bus.write32(madr, priority_otc_destination) !=
                MemoryAccess::success ||
            priority_gpu_bus.write32(bcr, 1U) != MemoryAccess::success ||
            priority_gpu_bus.write32(chcr, 0x11000000U) != MemoryAccess::success)
            return fail(__LINE__);
        // DMA6's startup delay lets the already-ready GPU node take its
        // first grant despite OTC's higher programmed priority.
        priority_gpu_bus.advance_cpu_cycles(11U);
        if (priority_gpu_sink.words.size() != 1U ||
            priority_gpu_sink.words[0] != 0xDEADBEEFU ||
            priority_gpu_bus.read32(priority_otc_destination, word) !=
                MemoryAccess::success || word != 0x12345678U ||
            priority_gpu_bus.cpu_bus_available())
            return fail(__LINE__);
        priority_gpu_bus.advance_cpu_cycles(1U);
        if (priority_gpu_bus.read32(priority_otc_destination, word) !=
                MemoryAccess::success || word != 0x00FFFFFFU ||
            priority_gpu_bus.read32(priority_gpu_chcr, word) !=
                MemoryAccess::success || (word & (1U << 24U)) != 0U ||
            !priority_gpu_bus.cpu_bus_available())
            return fail(__LINE__);
    }

    // DICR bit 6 is reserved: DMA6/OTC has no slice or linked-list mode.
    {
        auto dicr_reserved_bus = std::make_unique<PsxBus>();
        if (dicr_reserved_bus->write32(dicr, 1U << 6U) != MemoryAccess::success ||
            dicr_reserved_bus->read32(dicr, word) != MemoryAccess::success ||
            (word & (1U << 6U)) != 0U)
            return fail(__LINE__);
    }

    // Channel flag 30 is latched by its channel mask even with master IRQ disabled.
    if (bus.read32(dicr, word) != MemoryAccess::success ||
        (word & (1U << 30U)) == 0U || (word & (1U << 31U)) != 0U)
        return fail(__LINE__);
    std::uint16_t irq_status = 0U;
    if (bus.read16(0x1F801070U, irq_status) != MemoryAccess::success ||
        (irq_status & (1U << 3U)) != 0U) return fail(__LINE__);

    // Enabling the DICR master bit raises IRQ3 on the 0-to-1 transition.
    if (bus.write32(dicr, (1U << 23U)) != MemoryAccess::success ||
        bus.read32(dicr, word) != MemoryAccess::success ||
        (word & (1U << 30U)) == 0U || (word & (1U << 31U)) == 0U)
        return fail(__LINE__);
    if (bus.read16(0x1F801070U, irq_status) != MemoryAccess::success ||
        (irq_status & (1U << 3U)) == 0U) return fail(__LINE__);

    // DICR flag acknowledgement does not itself clear the I_STAT latch.
    if (bus.write32(dicr, (1U << 30U)) != MemoryAccess::success ||
        bus.read32(dicr, word) != MemoryAccess::success ||
        (word & (1U << 30U)) != 0U || (word & (1U << 31U)) != 0U)
        return fail(__LINE__);
    if (bus.read16(0x1F801070U, irq_status) != MemoryAccess::success ||
        (irq_status & (1U << 3U)) == 0U) return fail(__LINE__);
    if (bus.write16(0x1F801070U, static_cast<std::uint16_t>(~(1U << 3U))) !=
        MemoryAccess::success) return fail(__LINE__);

    // DICR bit 15 can force the master interrupt independently.
    if (bus.write32(dicr, 1U << 15U) != MemoryAccess::success ||
        bus.read32(dicr, word) != MemoryAccess::success ||
        (word & (1U << 31U)) == 0U) return fail(__LINE__);
    if (bus.read16(0x1F801070U, irq_status) != MemoryAccess::success ||
        (irq_status & (1U << 3U)) == 0U) return fail(__LINE__);
    if (bus.write32(dicr, 0U) != MemoryAccess::success ||
        bus.write16(0x1F801070U, static_cast<std::uint16_t>(~(1U << 3U))) !=
        MemoryAccess::success) return fail(__LINE__);

    // Invalid RAM destination raises DICR bus-error flag and the DMA IRQ.
    if (bus.write32(madr, 0x00F00000U) != MemoryAccess::success ||
        bus.write32(bcr, 1U) != MemoryAccess::success ||
        bus.write32(chcr, 0x11000000U) != MemoryAccess::success)
        return fail(__LINE__);
    bus.advance_cpu_cycles(4U); // Three startup clocks, then the invalid OTC word grant.
    if (bus.read32(dicr, word) != MemoryAccess::success ||
        (word & (1U << 15U)) == 0U || (word & (1U << 31U)) == 0U)
        return fail(__LINE__);

    // GPU DMA2 linked-list mode forwards each packet payload word to the
    // injected GP0 sink, follows the 24-bit next pointer, and completes IRQ2.
    constexpr std::uint32_t gpu_madr = 0x1F8010A0U;
    constexpr std::uint32_t gpu_bcr = 0x1F8010A4U;
    constexpr std::uint32_t gpu_chcr = 0x1F8010A8U;
    constexpr std::uint32_t node_a = 0x00002000U;
    constexpr std::uint32_t node_b = 0x00002100U;
    TestGpuDmaSink sink{};
    PsxBus gpu_bus{&sink};
    if (gpu_bus.write32(node_a, (2U << 24U) | node_b) != MemoryAccess::success ||
        gpu_bus.write32(node_a + 4U, 0xA0000001U) != MemoryAccess::success ||
        gpu_bus.write32(node_a + 8U, 0xB0000002U) != MemoryAccess::success ||
        gpu_bus.write32(node_b, (1U << 24U) | 0x00FFFFFFU) != MemoryAccess::success ||
        gpu_bus.write32(node_b + 4U, 0xC0000003U) != MemoryAccess::success)
        return fail(__LINE__);
    if (gpu_bus.write32(dicr, (1U << 18U) | (1U << 23U)) != MemoryAccess::success ||
        gpu_bus.write32(gpu_madr, node_a) != MemoryAccess::success ||
        gpu_bus.write32(gpu_bcr, 0U) != MemoryAccess::success ||
        gpu_bus.write32(dpcr, 1U << 11U) != MemoryAccess::success ||
        gpu_bus.write32(gpu_chcr, 0x01000401U) != MemoryAccess::success)
        return fail(__LINE__);
    // Observe every DMA2 clock rather than only the node boundaries. The
    // first ten clocks are node setup, followed by two GP0 payload grants.
    for (std::uint32_t cycle = 1U; cycle <= 12U; ++cycle) {
        gpu_bus.advance_cpu_cycles(1U);
        std::uint32_t current_chcr = 0U;
        std::uint32_t current_dicr = 0U;
        if (gpu_bus.read32(gpu_chcr, current_chcr) != MemoryAccess::success ||
            gpu_bus.read32(dicr, current_dicr) != MemoryAccess::success ||
            (current_chcr & (1U << 24U)) == 0U ||
            (current_dicr & (1U << 26U)) != 0U)
            return fail(__LINE__);
        if (cycle <= 10U) {
            if (!sink.words.empty() || !gpu_bus.dma_bus_owned() ||
                gpu_bus.cpu_bus_available())
                return fail(__LINE__);
        } else if (cycle == 11U) {
            if (sink.words.size() != 1U ||
                sink.words[0] != 0xA0000001U ||
                !gpu_bus.dma_bus_owned() || gpu_bus.cpu_bus_available())
                return fail(__LINE__);
        } else if (sink.words.size() != 2U ||
                   sink.words[1] != 0xB0000002U ||
                   gpu_bus.dma_bus_owned() || !gpu_bus.cpu_bus_available()) {
            return fail(__LINE__);
        }
    }

    // The inter-node slot grants the CPU one cycle before DMA2 arbitrates again.
    gpu_bus.advance_cpu_cycles(1U);
    if (gpu_bus.cpu_bus_available()) return fail(__LINE__);

    // The second node has ten setup clocks and one payload grant.
    for (std::uint32_t cycle = 1U; cycle <= 11U; ++cycle) {
        gpu_bus.advance_cpu_cycles(1U);
        std::uint32_t current_chcr = 0U;
        std::uint32_t current_dicr = 0U;
        if (gpu_bus.read32(gpu_chcr, current_chcr) != MemoryAccess::success ||
            gpu_bus.read32(dicr, current_dicr) != MemoryAccess::success)
            return fail(__LINE__);
        if (cycle <= 10U) {
            if ((current_chcr & (1U << 24U)) == 0U ||
                (current_dicr & (1U << 26U)) != 0U ||
                sink.words.size() != 2U || !gpu_bus.dma_bus_owned() ||
                gpu_bus.cpu_bus_available())
                return fail(__LINE__);
        } else if ((current_chcr & (1U << 24U)) != 0U ||
                   (current_dicr & (1U << 26U)) == 0U ||
                   sink.words.size() != 3U ||
                   sink.words[2] != 0xC0000003U ||
                   gpu_bus.dma_bus_owned() || !gpu_bus.cpu_bus_available()) {
            return fail(__LINE__);
        }
    }
    if (sink.words.size() != 3U || sink.words[0] != 0xA0000001U ||
        sink.words[1] != 0xB0000002U || sink.words[2] != 0xC0000003U)
        return fail(__LINE__);
    if (gpu_bus.read32(gpu_chcr, word) != MemoryAccess::success ||
        (word & (1U << 24U)) != 0U) return fail(__LINE__);
    if (gpu_bus.read32(dicr, word) != MemoryAccess::success ||
        (word & (1U << 26U)) == 0U || (word & (1U << 31U)) == 0U)
        return fail(__LINE__);
    if (gpu_bus.read16(0x1F801070U, irq_status) != MemoryAccess::success ||
        (irq_status & (1U << 3U)) == 0U) return fail(__LINE__);

    // Independent replay oracle: compare the live one-clock-at-a-time
    // transfer with a freshly configured bus replayed from reset to each
    // exact clock boundary. This catches state drift hidden by final-state
    // assertions or by advancing the controller only at packet boundaries.
    {
        constexpr std::uint32_t replay_node_a = 0x00006000U;
        constexpr std::uint32_t replay_node_b = 0x00006100U;
        constexpr std::uint32_t replay_madr = DmaController::channel_base + 0x20U;
        constexpr std::uint32_t replay_bcr = DmaController::channel_base + 0x24U;
        constexpr std::uint32_t replay_chcr = DmaController::channel_base + 0x28U;
        constexpr std::uint32_t replay_dicr = DmaController::dicr_address;
        constexpr std::uint32_t replay_dicr_enable = (1U << 18U) | (1U << 23U);
        TestGpuDmaSink live_sink{};
        PsxBus live_bus{&live_sink};
        const auto configure_replay = [&](PsxBus& replay_bus,
                                          TestGpuDmaSink& replay_sink) {
            replay_bus.set_gpu_dma_sink(&replay_sink);
            return replay_bus.write32(replay_node_a,
                    (2U << 24U) | replay_node_b) == MemoryAccess::success &&
                replay_bus.write32(replay_node_a + 4U, 0xA1000001U) ==
                    MemoryAccess::success &&
                replay_bus.write32(replay_node_a + 8U, 0xA2000002U) ==
                    MemoryAccess::success &&
                replay_bus.write32(replay_node_b,
                    (1U << 24U) | 0x00FFFFFFU) == MemoryAccess::success &&
                replay_bus.write32(replay_node_b + 4U, 0xB3000003U) ==
                    MemoryAccess::success &&
                replay_bus.write32(replay_dicr,
                    replay_dicr_enable) == MemoryAccess::success &&
                replay_bus.write32(replay_madr, replay_node_a) ==
                    MemoryAccess::success &&
                replay_bus.write32(replay_bcr, 0U) == MemoryAccess::success &&
                replay_bus.write32(dpcr, 1U << 11U) == MemoryAccess::success &&
                replay_bus.write32(replay_chcr, 0x01000401U) ==
                    MemoryAccess::success;
        };
        if (!configure_replay(live_bus, live_sink)) return fail(__LINE__);

        for (std::uint32_t cycle = 1U; cycle <= 24U; ++cycle) {
            live_bus.advance_cpu_cycles(1U);
            TestGpuDmaSink replay_sink{};
            PsxBus replay_bus{&replay_sink};
            if (!configure_replay(replay_bus, replay_sink)) return fail(__LINE__);
            replay_bus.advance_cpu_cycles(cycle);

            std::uint32_t live_chcr = 0U, replay_chcr_value = 0U;
            std::uint32_t live_dicr = 0U, replay_dicr_value = 0U;
            std::uint32_t live_madr = 0U, replay_madr_value = 0U;
            std::uint16_t live_irq = 0U, replay_irq = 0U;
            if (live_bus.read32(replay_chcr, live_chcr) != MemoryAccess::success ||
                replay_bus.read32(replay_chcr, replay_chcr_value) !=
                    MemoryAccess::success ||
                live_bus.read32(replay_dicr, live_dicr) != MemoryAccess::success ||
                replay_bus.read32(replay_dicr, replay_dicr_value) !=
                    MemoryAccess::success ||
                live_bus.read32(replay_madr, live_madr) != MemoryAccess::success ||
                replay_bus.read32(replay_madr, replay_madr_value) !=
                    MemoryAccess::success ||
                live_bus.read16(0x1F801070U, live_irq) != MemoryAccess::success ||
                replay_bus.read16(0x1F801070U, replay_irq) !=
                    MemoryAccess::success ||
                live_chcr != replay_chcr_value ||
                live_dicr != replay_dicr_value ||
                live_madr != replay_madr_value ||
                live_irq != replay_irq ||
                live_bus.dma_bus_owned() != replay_bus.dma_bus_owned() ||
                live_bus.cpu_bus_available() != replay_bus.cpu_bus_available() ||
                live_sink.words != replay_sink.words)
                return fail(__LINE__);

            const auto payload_count = cycle <= 10U ? 0U
                : cycle == 11U ? 1U
                : cycle == 12U ? 2U
                : cycle <= 13U ? 2U
                : cycle <= 23U ? 2U : 3U;
            if (live_sink.words.size() != payload_count) return fail(__LINE__);
            if (cycle <= 10U &&
                (!live_bus.dma_bus_owned() || live_bus.cpu_bus_available() ||
                 (live_chcr & (1U << 24U)) == 0U ||
                 (live_dicr & (1U << 26U)) != 0U))
                return fail(__LINE__);
            if (cycle == 13U &&
                (live_bus.dma_bus_owned() || live_bus.cpu_bus_available()))
                return fail(__LINE__);
            if (cycle >= 14U && cycle <= 23U &&
                (!live_bus.dma_bus_owned() || live_bus.cpu_bus_available() ||
                 (live_chcr & (1U << 24U)) == 0U ||
                 (live_dicr & (1U << 26U)) != 0U))
                return fail(__LINE__);
            if (cycle == 24U && live_bus.dma_bus_owned())
                return fail(__LINE__);
            if (cycle == 24U && !live_bus.cpu_bus_available())
                return fail(__LINE__);
            if (cycle == 24U && (live_chcr & (1U << 24U)) != 0U)
                return fail(__LINE__);
            if (cycle == 24U && (live_dicr & (1U << 26U)) == 0U)
                return fail(__LINE__);
            if (cycle == 24U && (live_irq & (1U << 3U)) == 0U)
                return fail(__LINE__);
        }
        if (live_sink.words.size() != 3U ||
            live_sink.words[0] != 0xA1000001U ||
            live_sink.words[1] != 0xA2000002U ||
            live_sink.words[2] != 0xB3000003U)
            return fail(__LINE__);
    }

    // A configured GPU path is mandatory: no sink must fail explicitly.
    PsxBus no_sink_bus{};
    if (no_sink_bus.write32(node_a, (1U << 24U) | 0x00FFFFFFU) !=
            MemoryAccess::success ||
        no_sink_bus.write32(node_a + 4U, 0x12345678U) != MemoryAccess::success ||
        no_sink_bus.write32(dpcr, 1U << 11U) != MemoryAccess::success ||
        no_sink_bus.write32(gpu_madr, node_a) != MemoryAccess::success ||
        no_sink_bus.write32(gpu_chcr, 0x01000401U) != MemoryAccess::success ||
        no_sink_bus.read32(dicr, word) != MemoryAccess::success ||
        (word & (1U << 15U)) == 0U) return fail(__LINE__);

    // An unmapped node header is reported as a DMA bus error.
    TestGpuDmaSink unmapped_sink{};
    PsxBus unmapped_bus{&unmapped_sink};
    if (unmapped_bus.write32(dpcr, 1U << 11U) != MemoryAccess::success ||
        unmapped_bus.write32(gpu_madr, 0x00F00000U) != MemoryAccess::success ||
        unmapped_bus.write32(gpu_chcr, 0x01000401U) != MemoryAccess::success)
        return fail(__LINE__);
    unmapped_bus.advance_cpu_cycles(1U);
    if (unmapped_bus.read32(dicr, word) != MemoryAccess::success ||
        (word & (1U << 15U)) == 0U) return fail(__LINE__);

    // A sink rejection aborts the transfer and is not silently discarded.
    TestGpuDmaSink rejecting_sink{};
    rejecting_sink.fail = true;
    PsxBus rejecting_bus{&rejecting_sink};
    if (rejecting_bus.write32(node_a, (1U << 24U) | 0x00FFFFFFU) !=
            MemoryAccess::success ||
        rejecting_bus.write32(node_a + 4U, 0x12345678U) != MemoryAccess::success ||
        rejecting_bus.write32(dpcr, 1U << 11U) != MemoryAccess::success ||
        rejecting_bus.write32(gpu_madr, node_a) != MemoryAccess::success ||
        rejecting_bus.write32(gpu_chcr, 0x01000401U) != MemoryAccess::success)
        return fail(__LINE__);
    rejecting_bus.advance_cpu_cycles(11U);
    if (rejecting_bus.read32(dicr, word) != MemoryAccess::success ||
        (word & (1U << 15U)) == 0U) return fail(__LINE__);

    // An unaligned next-node pointer is rejected without following it.
    TestGpuDmaSink malformed_sink{};
    PsxBus malformed_bus{&malformed_sink};
    if (malformed_bus.write32(node_a, (1U << 24U) | 0x00002101U) !=
            MemoryAccess::success ||
        malformed_bus.write32(node_a + 4U, 0x87654321U) != MemoryAccess::success ||
        malformed_bus.write32(dpcr, 1U << 11U) != MemoryAccess::success ||
        malformed_bus.write32(gpu_madr, node_a) != MemoryAccess::success ||
        malformed_bus.write32(gpu_chcr, 0x01000401U) != MemoryAccess::success)
        return fail(__LINE__);
    malformed_bus.advance_cpu_cycles(1U);
    if (malformed_bus.read32(dicr, word) != MemoryAccess::success ||
        (word & (1U << 15U)) == 0U || malformed_sink.words.size() != 0U)
        return fail(__LINE__);

    // DMA4 SPU block transfer, RAM -> SPU and SPU -> RAM.
    constexpr std::uint32_t spu_dma_madr = 0x1F8010C0U;
    constexpr std::uint32_t spu_dma_bcr = 0x1F8010C4U;
    constexpr std::uint32_t spu_dma_chcr = 0x1F8010C8U;
    constexpr std::uint32_t spu_tsa = 0x1F801DA6U;
    constexpr std::uint32_t spu_cnt = 0x1F801DAAU;
    constexpr std::uint32_t spu_ramctl = 0x1F801DACU;
    constexpr std::uint32_t spu_dma_source = 0x00003000U;
    constexpr std::uint32_t spu_dma_destination = 0x00004000U;
    // Independent per-cycle replay oracle for the DMA4 first-block
    // startup boundary. A live bus advances one clock at a time; each clock
    // is compared with a fresh bus replayed from the same initial state.
    {
        constexpr std::uint32_t interrupt_status = 0x1F801070U;
        constexpr std::uint32_t expected_first_word = 0xA5000000U;
        const auto configure_dma4 = [&](PsxBus& replay_bus) {
            for (std::uint32_t i = 0U; i < 32U; ++i) {
                if (replay_bus.write32(spu_dma_source + i * 4U,
                        0xA5000000U | (i * 0x010101U)) != MemoryAccess::success)
                    return false;
            }
            return replay_bus.write16(spu_tsa, 2U) == MemoryAccess::success &&
                replay_bus.write16(spu_ramctl, 0x0004U) == MemoryAccess::success &&
                replay_bus.write16(spu_cnt, 0x0020U) == MemoryAccess::success &&
                replay_bus.write32(0x1F8010F0U, 1U << 19U) == MemoryAccess::success &&
                replay_bus.write32(0x1F8010F4U, (1U << 4U) | (1U << 20U) | (1U << 23U)) ==
                    MemoryAccess::success &&
                replay_bus.write32(spu_dma_madr, spu_dma_source) ==
                    MemoryAccess::success &&
                replay_bus.write32(spu_dma_bcr, 0x00020010U) ==
                    MemoryAccess::success &&
                replay_bus.write32(spu_dma_chcr, 0x01000201U) ==
                    MemoryAccess::success;
        };

        PsxBus live_dma4{};
        if (!configure_dma4(live_dma4)) return fail(__LINE__);
        for (std::uint32_t cycle = 1U; cycle <= 220U; ++cycle) {
            live_dma4.advance_cpu_cycles(1U);

            PsxBus replay_dma4{};
            if (!configure_dma4(replay_dma4)) return fail(__LINE__);
            replay_dma4.advance_cpu_cycles(cycle);

            std::uint32_t live_madr = 0U, replay_madr = 0U;
            std::uint32_t live_bcr = 0U, replay_bcr = 0U;
            std::uint32_t live_chcr = 0U, replay_chcr = 0U;
            std::uint32_t live_dicr = 0U, replay_dicr = 0U;
            std::uint16_t live_irq = 0U, replay_irq = 0U;
            if (live_dma4.read32(spu_dma_madr, live_madr) != MemoryAccess::success ||
                replay_dma4.read32(spu_dma_madr, replay_madr) != MemoryAccess::success ||
                live_dma4.read32(spu_dma_bcr, live_bcr) != MemoryAccess::success ||
                replay_dma4.read32(spu_dma_bcr, replay_bcr) != MemoryAccess::success ||
                live_dma4.read32(spu_dma_chcr, live_chcr) != MemoryAccess::success ||
                replay_dma4.read32(spu_dma_chcr, replay_chcr) != MemoryAccess::success ||
                live_dma4.read32(dicr, live_dicr) != MemoryAccess::success ||
                replay_dma4.read32(dicr, replay_dicr) != MemoryAccess::success ||
                live_dma4.read16(interrupt_status, live_irq) != MemoryAccess::success ||
                replay_dma4.read16(interrupt_status, replay_irq) != MemoryAccess::success ||
                live_madr != replay_madr || live_bcr != replay_bcr ||
                live_chcr != replay_chcr || live_dicr != replay_dicr ||
                live_irq != replay_irq ||
                live_dma4.dma_bus_owned() != replay_dma4.dma_bus_owned() ||
                live_dma4.cpu_bus_available() != replay_dma4.cpu_bus_available())
                return fail(__LINE__);

            for (std::uint32_t i = 0U; i < 16U; ++i) {
                if (live_dma4.spu_ram().read16(16U + i * 4U) !=
                        replay_dma4.spu_ram().read16(16U + i * 4U) ||
                    live_dma4.spu_ram().read16(18U + i * 4U) !=
                        replay_dma4.spu_ram().read16(18U + i * 4U))
                    return fail(__LINE__);
            }

            const bool first_block_completed = cycle == 220U;
            if (cycle < 220U &&
                (live_dma4.spu_ram().read16(16U) != 0U ||
                 live_madr != spu_dma_source ||
                 live_bcr != 0x00020010U))
                return fail(__LINE__);
            if (first_block_completed &&
                (live_dma4.spu_ram().read16(16U) !=
                     static_cast<std::uint16_t>(expected_first_word) ||
                 live_dma4.spu_ram().read16(18U) !=
                     static_cast<std::uint16_t>(expected_first_word >> 16U) ||
                 live_madr != spu_dma_source + 64U ||
                 live_bcr != 0x00010010U ||
                 (live_chcr & (1U << 24U)) == 0U ||
                 (live_dicr & (1U << 28U)) == 0U ||
                 (live_irq & (1U << 3U)) == 0U))
                return fail(__LINE__);
        }
    }

    // Full two-block DMA4 RAM-to-SPU replay oracle. Unlike the first-block
    // threshold check above, this follows the transfer through FIFO drain,
    // the inter-block interval, and final bus release without assuming a
    // fixed completion clock. Every live boundary is compared with a fresh
    // replay from reset at the same cumulative cycle.
    {
        constexpr std::uint32_t replay_source = 0x00007000U;
        constexpr std::uint32_t replay_madr = DmaController::channel_base + 0x40U;
        constexpr std::uint32_t replay_bcr = DmaController::channel_base + 0x44U;
        constexpr std::uint32_t replay_chcr = DmaController::channel_base + 0x48U;
        constexpr std::uint32_t replay_interrupt_status = 0x1F801070U;
        constexpr std::uint32_t replay_dicr_enable = (1U << 20U) | (1U << 23U);
        const auto configure_full_dma4 = [&](PsxBus& replay_bus) {
            for (std::uint32_t i = 0U; i < 32U; ++i) {
                if (replay_bus.write32(replay_source + i * 4U,
                        0x5A000000U | (i * 0x010101U)) != MemoryAccess::success)
                    return false;
            }
            return replay_bus.write16(spu_tsa, 2U) == MemoryAccess::success &&
                replay_bus.write16(spu_ramctl, 0x0004U) == MemoryAccess::success &&
                replay_bus.write16(spu_cnt, 0x0020U) == MemoryAccess::success &&
                replay_bus.write32(dicr, replay_dicr_enable) ==
                    MemoryAccess::success &&
                replay_bus.write32(dpcr, 1U << 19U) == MemoryAccess::success &&
                replay_bus.write32(replay_madr, replay_source) ==
                    MemoryAccess::success &&
                replay_bus.write32(replay_bcr, 0x00020010U) ==
                    MemoryAccess::success &&
                replay_bus.write32(replay_chcr, 0x01000201U) ==
                    MemoryAccess::success;
        };

        auto live_bus = std::make_unique<PsxBus>();
        if (!configure_full_dma4(*live_bus)) return fail(__LINE__);
        bool completed = false;
        for (std::uint32_t cycle = 1U; cycle <= 2048U; ++cycle) {
            live_bus->advance_cpu_cycles(1U);
            auto replay_bus = std::make_unique<PsxBus>();
            if (!configure_full_dma4(*replay_bus)) return fail(__LINE__);
            replay_bus->advance_cpu_cycles(cycle);

            std::uint32_t live_madr = 0U, replay_madr_value = 0U;
            std::uint32_t live_bcr = 0U, replay_bcr_value = 0U;
            std::uint32_t live_chcr = 0U, replay_chcr_value = 0U;
            std::uint32_t live_dicr = 0U, replay_dicr_value = 0U;
            std::uint16_t live_irq = 0U, replay_irq = 0U;
            if (live_bus->read32(replay_madr, live_madr) != MemoryAccess::success ||
                replay_bus->read32(replay_madr, replay_madr_value) !=
                    MemoryAccess::success ||
                live_bus->read32(replay_bcr, live_bcr) != MemoryAccess::success ||
                replay_bus->read32(replay_bcr, replay_bcr_value) !=
                    MemoryAccess::success ||
                live_bus->read32(replay_chcr, live_chcr) != MemoryAccess::success ||
                replay_bus->read32(replay_chcr, replay_chcr_value) !=
                    MemoryAccess::success ||
                live_bus->read32(dicr, live_dicr) != MemoryAccess::success ||
                replay_bus->read32(dicr, replay_dicr_value) !=
                    MemoryAccess::success ||
                live_bus->read16(replay_interrupt_status, live_irq) !=
                    MemoryAccess::success ||
                replay_bus->read16(replay_interrupt_status, replay_irq) !=
                    MemoryAccess::success ||
                live_madr != replay_madr_value || live_bcr != replay_bcr_value ||
                live_chcr != replay_chcr_value || live_dicr != replay_dicr_value ||
                live_irq != replay_irq ||
                live_bus->dma_bus_owned() != replay_bus->dma_bus_owned() ||
                live_bus->cpu_bus_available() != replay_bus->cpu_bus_available())
                return fail(__LINE__);

            for (std::uint32_t i = 0U; i < 32U; ++i) {
                const auto offset = 16U + i * 4U;
                if (live_bus->spu_ram().read16(offset) !=
                        replay_bus->spu_ram().read16(offset) ||
                    live_bus->spu_ram().read16(offset + 2U) !=
                        replay_bus->spu_ram().read16(offset + 2U))
                    return fail(__LINE__);
            }

            if (cycle < 220U &&
                (live_bus->spu_ram().read16(16U) != 0U ||
                 (live_chcr & (1U << 24U)) == 0U))
                return fail(__LINE__);
            if (cycle == 220U &&
                (live_bus->spu_ram().read16(16U) != 0x0000U ||
                 live_bus->spu_ram().read16(18U) != 0x5A00U ||
                 (live_chcr & (1U << 24U)) == 0U))
                return fail(__LINE__);

            if ((live_chcr & (1U << 24U)) == 0U) {
                if (live_bus->dma_bus_owned() || !live_bus->cpu_bus_available() ||
                    (live_dicr & (1U << 28U)) == 0U ||
                    (live_irq & (1U << 3U)) == 0U)
                    return fail(__LINE__);
                for (std::uint32_t i = 0U; i < 32U; ++i) {
                    const auto value = 0x5A000000U | (i * 0x010101U);
                    const auto offset = 16U + i * 4U;
                    if (live_bus->spu_ram().read16(offset) !=
                            static_cast<std::uint16_t>(value) ||
                        live_bus->spu_ram().read16(offset + 2U) !=
                            static_cast<std::uint16_t>(value >> 16U))
                        return fail(__LINE__);
                }
                completed = true;
                break;
            }
        }
        if (!completed) return fail(__LINE__);
    }

    // Full two-block DMA4 SPU-to-RAM replay oracle. Seed the SPU source
    // window identically in the live and replay buses, then compare every
    // cumulative bus-clock boundary through completion.
    {
        constexpr std::uint32_t replay_destination = 0x00008000U;
        constexpr std::uint32_t replay_interrupt_status = 0x1F801070U;
        constexpr std::uint32_t replay_dicr_enable = (1U << 20U) | (1U << 23U);
        const auto source_word = [](std::uint32_t i) noexcept {
            return 0x6B000000U | (i * 0x010101U);
        };
        const auto configure_spu_to_ram = [&](PsxBus& replay_bus) {
            for (std::uint32_t i = 0U; i < 32U; ++i) {
                const auto value = source_word(i);
                const auto offset = 16U + i * 4U;
                replay_bus.spu_ram().write_spu16(
                    offset, static_cast<std::uint16_t>(value));
                replay_bus.spu_ram().write_spu16(
                    offset + 2U, static_cast<std::uint16_t>(value >> 16U));
            }
            return replay_bus.write16(spu_tsa, 2U) == MemoryAccess::success &&
                replay_bus.write16(spu_ramctl, 0x0004U) == MemoryAccess::success &&
                replay_bus.write16(spu_cnt, 0x0030U) == MemoryAccess::success &&
                replay_bus.write32(dicr, replay_dicr_enable) == MemoryAccess::success &&
                replay_bus.write32(dpcr, 1U << 19U) == MemoryAccess::success &&
                replay_bus.write32(spu_dma_madr, replay_destination) ==
                    MemoryAccess::success &&
                replay_bus.write32(spu_dma_bcr, 0x00020010U) ==
                    MemoryAccess::success &&
                replay_bus.write32(spu_dma_chcr, 0x01000200U) ==
                    MemoryAccess::success;
        };

        auto live_bus = std::make_unique<PsxBus>();
        if (!configure_spu_to_ram(*live_bus)) return fail(__LINE__);
        bool completed = false;
        for (std::uint32_t cycle = 1U; cycle <= 2048U; ++cycle) {
            live_bus->advance_cpu_cycles(1U);
            auto replay_bus = std::make_unique<PsxBus>();
            if (!configure_spu_to_ram(*replay_bus)) return fail(__LINE__);
            replay_bus->advance_cpu_cycles(cycle);

            std::uint32_t live_madr = 0U, replay_madr = 0U;
            std::uint32_t live_bcr = 0U, replay_bcr = 0U;
            std::uint32_t live_chcr = 0U, replay_chcr = 0U;
            std::uint32_t live_dicr = 0U, replay_dicr = 0U;
            std::uint16_t live_irq = 0U, replay_irq = 0U;
            if (live_bus->read32(spu_dma_madr, live_madr) != MemoryAccess::success ||
                replay_bus->read32(spu_dma_madr, replay_madr) != MemoryAccess::success ||
                live_bus->read32(spu_dma_bcr, live_bcr) != MemoryAccess::success ||
                replay_bus->read32(spu_dma_bcr, replay_bcr) != MemoryAccess::success ||
                live_bus->read32(spu_dma_chcr, live_chcr) != MemoryAccess::success ||
                replay_bus->read32(spu_dma_chcr, replay_chcr) != MemoryAccess::success ||
                live_bus->read32(dicr, live_dicr) != MemoryAccess::success ||
                replay_bus->read32(dicr, replay_dicr) != MemoryAccess::success ||
                live_bus->read16(replay_interrupt_status, live_irq) !=
                    MemoryAccess::success ||
                replay_bus->read16(replay_interrupt_status, replay_irq) !=
                    MemoryAccess::success ||
                live_madr != replay_madr || live_bcr != replay_bcr ||
                live_chcr != replay_chcr || live_dicr != replay_dicr ||
                live_irq != replay_irq ||
                live_bus->dma_bus_owned() != replay_bus->dma_bus_owned() ||
                live_bus->cpu_bus_available() != replay_bus->cpu_bus_available())
                return fail(__LINE__);

            for (std::uint32_t i = 0U; i < 32U; ++i) {
                std::uint32_t live_word = 0U, replay_word = 0U;
                const auto address = replay_destination + i * 4U;
                if (live_bus->read32(address, live_word) != MemoryAccess::success ||
                    replay_bus->read32(address, replay_word) != MemoryAccess::success ||
                    live_word != replay_word)
                    return fail(__LINE__);
            }

            if (cycle < 220U) {
                std::uint32_t first_word = 0U;
                if (live_bus->read32(replay_destination, first_word) !=
                        MemoryAccess::success ||
                    first_word != 0U || (live_chcr & (1U << 24U)) == 0U)
                    return fail(__LINE__);
            }
            if ((live_chcr & (1U << 24U)) == 0U) {
                if (live_bus->dma_bus_owned() || !live_bus->cpu_bus_available() ||
                    (live_dicr & (1U << 28U)) == 0U ||
                    (live_irq & (1U << 3U)) == 0U)
                    return fail(__LINE__);
                for (std::uint32_t i = 0U; i < 32U; ++i) {
                    std::uint32_t value = 0U;
                    if (live_bus->read32(replay_destination + i * 4U, value) !=
                            MemoryAccess::success ||
                        value != source_word(i))
                        return fail(__LINE__);
                }
                completed = true;
                break;
            }
        }
        if (!completed) return fail(__LINE__);
    }

    PsxBus spu_dma_bus{};
    for (std::uint32_t i = 0U; i < 32U; ++i) {
        if (spu_dma_bus.write32(spu_dma_source + i * 4U,
                0xA5000000U | (i * 0x010101U)) != MemoryAccess::success)
            return fail(__LINE__);
    }
    if (spu_dma_bus.write16(spu_tsa, 2U) != MemoryAccess::success ||
        spu_dma_bus.write16(spu_ramctl, 0x0004U) != MemoryAccess::success ||
        spu_dma_bus.write16(spu_cnt, 0x0020U) != MemoryAccess::success ||
        spu_dma_bus.write32(0x1F8010F0U, 1U << 19U) != MemoryAccess::success ||
        spu_dma_bus.write32(0x1F8010F4U, (1U << 20U) | (1U << 23U)) !=
            MemoryAccess::success ||
        spu_dma_bus.write32(spu_dma_madr, spu_dma_source) != MemoryAccess::success ||
        spu_dma_bus.write32(spu_dma_bcr, 0x00020010U) != MemoryAccess::success ||
        spu_dma_bus.write32(spu_dma_chcr, 0x01000201U) != MemoryAccess::success)
        return fail(__LINE__);

    // DMA4 remains busy until the first block interval has elapsed.
    if (spu_dma_bus.read32(spu_dma_chcr, word) != MemoryAccess::success ||
        (word & (1U << 24U)) == 0U ||
        spu_dma_bus.spu_ram().read16(16U) != 0U)
        return fail(__LINE__);
    spu_dma_bus.advance_cpu_cycles(219U);
    if (spu_dma_bus.spu_ram().read16(16U) != 0U ||
        spu_dma_bus.read32(spu_dma_bcr, word) != MemoryAccess::success ||
        word != 0x00020010U)
        return fail(__LINE__);

    // The first request occurs after the measured ~220-clock startup interval.
    spu_dma_bus.advance_cpu_cycles(1U);
    if (spu_dma_bus.read32(spu_dma_chcr, word) != MemoryAccess::success ||
        (word & (1U << 24U)) == 0U ||
        spu_dma_bus.read32(spu_dma_madr, word) != MemoryAccess::success ||
        word != spu_dma_source + 64U ||
        spu_dma_bus.read32(spu_dma_bcr, word) != MemoryAccess::success ||
        word != 0x00010010U)
        return fail(__LINE__);
    for (std::uint32_t i = 0U; i < 16U; ++i) {
        const auto expected = 0xA5000000U | (i * 0x010101U);
        if (spu_dma_bus.spu_ram().read16(16U + i * 4U) !=
                static_cast<std::uint16_t>(expected) ||
            spu_dma_bus.spu_ram().read16(18U + i * 4U) !=
                static_cast<std::uint16_t>(expected >> 16U))
            return fail(__LINE__);
    }
    if (spu_dma_bus.spu_ram().read16(80U) != 0U) return fail(__LINE__);

    // The next request follows FIFO drain plus measured bus overhead.
    spu_dma_bus.advance_cpu_cycles(1160U);
    for (std::uint32_t i = 0U; i < 32U; ++i) {
        const auto expected = 0xA5000000U | (i * 0x010101U);
        if (spu_dma_bus.spu_ram().read16(16U + i * 4U) !=
                static_cast<std::uint16_t>(expected) ||
            spu_dma_bus.spu_ram().read16(18U + i * 4U) !=
                static_cast<std::uint16_t>(expected >> 16U))
            return fail(__LINE__);
    }
    if (spu_dma_bus.read32(spu_dma_chcr, word) != MemoryAccess::success ||
        (word & (1U << 24U)) != 0U ||
        spu_dma_bus.read32(spu_dma_madr, word) != MemoryAccess::success ||
        word != spu_dma_source + 128U ||
        spu_dma_bus.read32(spu_dma_bcr, word) != MemoryAccess::success ||
        word != 0x00000010U ||
        spu_dma_bus.read32(dicr, word) != MemoryAccess::success ||
        (word & (1U << 28U)) == 0U || (word & (1U << 31U)) == 0U)
        return fail(__LINE__);
    if (spu_dma_bus.write16(spu_tsa, 2U) != MemoryAccess::success ||
        spu_dma_bus.write16(spu_cnt, 0x0030U) != MemoryAccess::success ||
        spu_dma_bus.write32(spu_dma_madr, spu_dma_destination) != MemoryAccess::success ||
        spu_dma_bus.write32(spu_dma_bcr, 0x00020010U) != MemoryAccess::success ||
        spu_dma_bus.write32(spu_dma_chcr, 0x01000200U) != MemoryAccess::success)
        return fail(__LINE__);
    spu_dma_bus.advance_cpu_cycles(1380U);
    for (std::uint32_t i = 0U; i < 32U; ++i) {
        if (spu_dma_bus.read32(spu_dma_destination + i * 4U, word) !=
                MemoryAccess::success ||
            word != (0xA5000000U | (i * 0x010101U)))
            return fail(__LINE__);
    }
    if (spu_dma_bus.read32(spu_dma_chcr, word) != MemoryAccess::success ||
        (word & (1U << 24U)) != 0U ||
        spu_dma_bus.read32(spu_dma_madr, word) != MemoryAccess::success ||
        word != spu_dma_destination + 128U ||
        spu_dma_bus.read32(spu_dma_bcr, word) != MemoryAccess::success ||
        word != 0x00000010U ||
        spu_dma_bus.read32(dicr, word) != MemoryAccess::success ||
        (word & (1U << 28U)) == 0U)
        return fail(__LINE__);

    // DEV4 DMA override changes the bus component of subsequent SPU requests.
    // 0x220931E1 selects 8 clocks/word instead of the default 4.
    PsxBus override_bus{};
    constexpr std::uint32_t override_source = 0x00005000U;
    for (std::uint32_t i = 0U; i < 32U; ++i) {
        if (override_bus.write32(override_source + i * 4U, 0x5A000000U + i) !=
            MemoryAccess::success) return fail(__LINE__);
    }
    if (override_bus.write32(dev4_delay, 0x220931E1U) != MemoryAccess::success ||
        override_bus.write16(spu_tsa, 2U) != MemoryAccess::success ||
        override_bus.write16(spu_ramctl, 0x0004U) != MemoryAccess::success ||
        override_bus.write16(spu_cnt, 0x0020U) != MemoryAccess::success ||
        override_bus.write32(dpcr, 1U << 19U) != MemoryAccess::success ||
        override_bus.write32(spu_dma_madr, override_source) != MemoryAccess::success ||
        override_bus.write32(spu_dma_bcr, 0x00020010U) != MemoryAccess::success ||
        override_bus.write32(spu_dma_chcr, 0x01000201U) != MemoryAccess::success)
        return fail(__LINE__);
    override_bus.advance_cpu_cycles(220U);
    if (override_bus.spu_ram().read16(80U) != 0U) return fail(__LINE__);
    override_bus.advance_cpu_cycles(1223U);
    if (override_bus.spu_ram().read16(80U) != 0U) return fail(__LINE__);
    override_bus.advance_cpu_cycles(1U);
    if (override_bus.spu_ram().read16(80U) != 16U) return fail(__LINE__);

    // With DEV4 bit 29 cleared, normal write timing uses 1ST + 31*SEQ.
    // DEV4=000931E1 and COM_DELAY=1325 produce 257 timing clocks plus the
    // three-cycle write-side bus overhead for a 16-word block.
    PsxBus normal_timing_bus{};
    constexpr std::uint32_t normal_source = 0x00006000U;
    for (std::uint32_t i = 0U; i < 32U; ++i) {
        if (normal_timing_bus.write32(normal_source + i * 4U, 0x6B000000U + i) !=
            MemoryAccess::success) return fail(__LINE__);
    }
    if (normal_timing_bus.write32(dev4_delay, 0x000931E1U) != MemoryAccess::success ||
        normal_timing_bus.write32(com_delay, 0x00001325U) != MemoryAccess::success ||
        normal_timing_bus.write16(spu_tsa, 2U) != MemoryAccess::success ||
        normal_timing_bus.write16(spu_ramctl, 0x0004U) != MemoryAccess::success ||
        normal_timing_bus.write16(spu_cnt, 0x0020U) != MemoryAccess::success ||
        normal_timing_bus.write32(dpcr, 1U << 19U) != MemoryAccess::success ||
        normal_timing_bus.write32(spu_dma_madr, normal_source) != MemoryAccess::success ||
        normal_timing_bus.write32(spu_dma_bcr, 0x00020010U) != MemoryAccess::success ||
        normal_timing_bus.write32(spu_dma_chcr, 0x01000201U) != MemoryAccess::success)
        return fail(__LINE__);
    normal_timing_bus.advance_cpu_cycles(220U);
    if (normal_timing_bus.spu_ram().read16(80U) != 0U) return fail(__LINE__);
    normal_timing_bus.advance_cpu_cycles(1352U);
    if (normal_timing_bus.spu_ram().read16(80U) != 0U) return fail(__LINE__);
    normal_timing_bus.advance_cpu_cycles(1U);
    if (normal_timing_bus.spu_ram().read16(80U) != 16U) return fail(__LINE__);

    // Normal DEV4 read timing uses the read-delay nibble and COM0 recovery.
    // The documented 1ST/SEQ model gives 673 clocks for this 16-word block.
    constexpr std::uint32_t normal_read_destination = 0x00007000U;
    for (std::uint32_t i = 0U; i < 32U; ++i) {
        if (normal_timing_bus.write32(normal_read_destination + i * 4U, 0xDEADBEEFU) !=
            MemoryAccess::success) return fail(__LINE__);
    }
    if (normal_timing_bus.write16(spu_tsa, 2U) != MemoryAccess::success ||
        normal_timing_bus.write16(spu_cnt, 0x0030U) != MemoryAccess::success ||
        normal_timing_bus.write32(spu_dma_madr, normal_read_destination) !=
            MemoryAccess::success ||
        normal_timing_bus.write32(spu_dma_bcr, 0x00020010U) != MemoryAccess::success ||
        normal_timing_bus.write32(spu_dma_chcr, 0x01000200U) != MemoryAccess::success)
        return fail(__LINE__);
    normal_timing_bus.advance_cpu_cycles(220U);
    if (normal_timing_bus.read32(normal_read_destination + 64U, word) !=
            MemoryAccess::success || word != 0xDEADBEEFU) return fail(__LINE__);
    normal_timing_bus.advance_cpu_cycles(1768U);
    if (normal_timing_bus.read32(normal_read_destination + 64U, word) !=
            MemoryAccess::success || word != 0xDEADBEEFU) return fail(__LINE__);
    normal_timing_bus.advance_cpu_cycles(1U);
    for (std::uint32_t i = 0U; i < 32U; ++i) {
        if (normal_timing_bus.read32(normal_read_destination + i * 4U, word) !=
                MemoryAccess::success ||
            word != (0x6B000000U + i)) return fail(__LINE__);
    }

    // MDEC DMA0 streams RAM words into the endpoint, one word per bus grant.
    {
        PsxBus mdec_in_bus{};
        TestMdecDmaEndpoint mdec;
        mdec_in_bus.set_mdec_dma_endpoint(&mdec);
        constexpr std::uint32_t mdec_dma0_madr = DmaController::channel_base;
        constexpr std::uint32_t mdec_dma0_bcr = DmaController::channel_base + 4U;
        constexpr std::uint32_t mdec_dma0_chcr = DmaController::channel_base + 8U;
        constexpr std::uint32_t mdec_source = 0x00006000U;
        if (mdec_in_bus.write32(mdec_source, 0x12345678U) != MemoryAccess::success ||
            mdec_in_bus.write32(mdec_source + 4U, 0x89ABCDEFU) != MemoryAccess::success ||
            mdec_in_bus.write32(dpcr, 0x00000008U) != MemoryAccess::success ||
            mdec_in_bus.write32(mdec_dma0_madr, mdec_source) != MemoryAccess::success ||
            mdec_in_bus.write32(mdec_dma0_bcr, 2U) != MemoryAccess::success ||
            mdec_in_bus.write32(mdec_dma0_chcr, 0x11000001U) != MemoryAccess::success ||
            mdec_in_bus.cpu_bus_available()) return fail(__LINE__);
        mdec_in_bus.advance_cpu_cycles(1U);
        if (mdec.input_words.size() != 1U ||
            mdec.input_words[0] != 0x12345678U ||
            mdec_in_bus.cpu_bus_available()) return fail(__LINE__);
        mdec_in_bus.advance_cpu_cycles(1U);
        if (mdec.input_words.size() != 2U ||
            mdec.input_words[1] != 0x89ABCDEFU ||
            mdec_in_bus.read32(mdec_dma0_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U ||
            mdec_in_bus.read32(mdec_dma0_madr, word) != MemoryAccess::success ||
            word != mdec_source + 8U) return fail(__LINE__);
    }

    // MDEC request-mode DMA waits for endpoint DREQ and resumes without
    // losing its address/count when the FIFO becomes ready.
    {
        PsxBus mdec_wait_bus{};
        TestMdecDmaEndpoint mdec;
        mdec.accept_input = false;
        mdec_wait_bus.set_mdec_dma_endpoint(&mdec);
        constexpr std::uint32_t mdec_dma0_madr = DmaController::channel_base;
        constexpr std::uint32_t mdec_dma0_bcr = DmaController::channel_base + 4U;
        constexpr std::uint32_t mdec_dma0_chcr = DmaController::channel_base + 8U;
        constexpr std::uint32_t mdec_source = 0x00006800U;
        if (mdec_wait_bus.write32(mdec_source, 0x55667788U) != MemoryAccess::success ||
            mdec_wait_bus.write32(dpcr, 0x00000008U) != MemoryAccess::success ||
            mdec_wait_bus.write32(mdec_dma0_madr, mdec_source) != MemoryAccess::success ||
            mdec_wait_bus.write32(mdec_dma0_bcr, (1U << 16U) | 1U) != MemoryAccess::success ||
            // SyncMode 1: one block containing one word; force-start is not required.
            mdec_wait_bus.write32(mdec_dma0_chcr, 0x01000201U) != MemoryAccess::success)
            return fail(__LINE__);
        mdec_wait_bus.advance_cpu_cycles(3U);
        if (!mdec.input_words.empty() || mdec_wait_bus.cpu_bus_available() == false)
            return fail(__LINE__);
        mdec.accept_input = true;
        mdec_wait_bus.advance_cpu_cycles(1U);
        if (mdec.input_words.size() != 1U ||
            mdec.input_words[0] != 0x55667788U ||
            mdec_wait_bus.read32(mdec_dma0_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U) return fail(__LINE__);
    }

    // DICR bit 0 requests an interrupt at each completed MDEC0
    // SyncMode 1 block, including repeated flags across separate blocks.
    {
        auto mdec_slice_bus = std::make_unique<PsxBus>();
        TestMdecDmaEndpoint mdec;
        mdec_slice_bus->set_mdec_dma_endpoint(&mdec);
        constexpr std::uint32_t slice_madr = DmaController::channel_base;
        constexpr std::uint32_t slice_bcr = DmaController::channel_base + 4U;
        constexpr std::uint32_t slice_chcr = DmaController::channel_base + 8U;
        constexpr std::uint32_t slice_source = 0x00006C00U;
        if (mdec_slice_bus->write32(slice_source, 0x11223344U) != MemoryAccess::success ||
            mdec_slice_bus->write32(slice_source + 4U, 0x55667788U) != MemoryAccess::success ||
            mdec_slice_bus->write32(dicr, (1U << 23U) | (1U << 16U) | 1U) !=
                MemoryAccess::success ||
            mdec_slice_bus->write32(dpcr, 1U << 3U) != MemoryAccess::success ||
            mdec_slice_bus->write32(slice_madr, slice_source) != MemoryAccess::success ||
            mdec_slice_bus->write32(slice_bcr, (2U << 16U) | 1U) != MemoryAccess::success ||
            mdec_slice_bus->write32(slice_chcr, 0x01000201U) != MemoryAccess::success)
            return fail(__LINE__);
        mdec_slice_bus->advance_cpu_cycles(1U);
        if (mdec.input_words.size() != 1U ||
            mdec_slice_bus->read32(dicr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) == 0U ||
            mdec_slice_bus->read32(slice_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) == 0U)
            return fail(__LINE__);
        if (mdec_slice_bus->write32(dicr,
                (1U << 23U) | (1U << 16U) | (1U << 24U) | 1U) != MemoryAccess::success ||
            mdec_slice_bus->write16(0x1F801070U, static_cast<std::uint16_t>(~(1U << 3U))) !=
                MemoryAccess::success)
            return fail(__LINE__);
        mdec_slice_bus->advance_cpu_cycles(1U);
        if (mdec.input_words.size() != 2U ||
            mdec.input_words[1] != 0x55667788U ||
            mdec_slice_bus->read32(dicr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) == 0U ||
            mdec_slice_bus->read32(slice_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U)
            return fail(__LINE__);
    }

    // DICR bit 1 requests an interrupt at each completed MDEC1
    // SyncMode 1 output block, independently of the DMA0 input path.
    {
        auto mdec_output_slice_bus = std::make_unique<PsxBus>();
        TestMdecDmaEndpoint mdec;
        mdec.output_words = {0x13579BDFU, 0x2468ACE0U};
        mdec_output_slice_bus->set_mdec_dma_endpoint(&mdec);
        constexpr std::uint32_t slice_madr = DmaController::channel_base + 0x10U;
        constexpr std::uint32_t slice_bcr = DmaController::channel_base + 0x14U;
        constexpr std::uint32_t slice_chcr = DmaController::channel_base + 0x18U;
        constexpr std::uint32_t mdec1_slice_destination = 0x00006E00U;
        if (mdec_output_slice_bus->write32(mdec1_slice_destination, 0U) != MemoryAccess::success ||
            mdec_output_slice_bus->write32(mdec1_slice_destination + 4U, 0U) != MemoryAccess::success ||
            mdec_output_slice_bus->write32(dicr, (1U << 23U) | (1U << 17U) | (1U << 1U)) !=
                MemoryAccess::success ||
            mdec_output_slice_bus->write32(dpcr, 1U << 7U) != MemoryAccess::success ||
            mdec_output_slice_bus->write32(slice_madr, mdec1_slice_destination) != MemoryAccess::success ||
            mdec_output_slice_bus->write32(slice_bcr, (2U << 16U) | 1U) != MemoryAccess::success ||
            mdec_output_slice_bus->write32(slice_chcr, 0x01000200U) != MemoryAccess::success)
            return fail(__LINE__);
        mdec_output_slice_bus->advance_cpu_cycles(1U);
        if (mdec_output_slice_bus->read32(mdec1_slice_destination, word) != MemoryAccess::success ||
            word != 0x13579BDFU ||
            mdec_output_slice_bus->read32(dicr, word) != MemoryAccess::success ||
            (word & (1U << 25U)) == 0U ||
            mdec_output_slice_bus->read32(slice_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) == 0U)
            return fail(__LINE__);
        if (mdec_output_slice_bus->write32(dicr,
                (1U << 23U) | (1U << 17U) | (1U << 25U) | (1U << 1U)) !=
                MemoryAccess::success ||
            mdec_output_slice_bus->write16(0x1F801070U, static_cast<std::uint16_t>(~(1U << 3U))) !=
                MemoryAccess::success)
            return fail(__LINE__);
        // DREQ1 is edge/level controlled independently of FIFO non-empty.
        // The endpoint deasserts it after the first block; no second block
        // may start until the device raises a new request.
        mdec_output_slice_bus->advance_cpu_cycles(1U);
        if (mdec_output_slice_bus->read32(mdec1_slice_destination + 4U, word) != MemoryAccess::success ||
            word != 0U ||
            mdec_output_slice_bus->read32(slice_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) == 0U)
            return fail(__LINE__);
        mdec.output_request = true;
        mdec_output_slice_bus->advance_cpu_cycles(1U);
        if (mdec_output_slice_bus->read32(mdec1_slice_destination + 4U, word) != MemoryAccess::success ||
            word != 0x2468ACE0U ||
            mdec_output_slice_bus->read32(dicr, word) != MemoryAccess::success ||
            (word & (1U << 25U)) == 0U ||
            mdec_output_slice_bus->read32(slice_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U)
            return fail(__LINE__);
    }

    // MDEC DMA1 drains endpoint output into RAM with the same grant cadence.
    {
        PsxBus mdec_out_bus{};
        TestMdecDmaEndpoint mdec;
        mdec.output_words = {0x0BADF00DU, 0xCAFEBABEU};
        mdec_out_bus.set_mdec_dma_endpoint(&mdec);
        constexpr std::uint32_t mdec_dma1_madr = DmaController::channel_base + 0x10U;
        constexpr std::uint32_t mdec_dma1_bcr = DmaController::channel_base + 0x14U;
        constexpr std::uint32_t mdec_dma1_chcr = DmaController::channel_base + 0x18U;
        constexpr std::uint32_t mdec_destination = 0x00007000U;
        if (mdec_out_bus.write32(dpcr, 0x00000080U) != MemoryAccess::success ||
            mdec_out_bus.write32(mdec_dma1_madr, mdec_destination) != MemoryAccess::success ||
            mdec_out_bus.write32(mdec_dma1_bcr, 2U) != MemoryAccess::success ||
            mdec_out_bus.write32(mdec_dma1_chcr, 0x11000000U) != MemoryAccess::success ||
            mdec_out_bus.cpu_bus_available()) return fail(__LINE__);
        mdec_out_bus.advance_cpu_cycles(2U);
        if (mdec_out_bus.read32(mdec_destination, word) != MemoryAccess::success ||
            word != 0x0BADF00DU ||
            mdec_out_bus.read32(mdec_destination + 4U, word) != MemoryAccess::success ||
            word != 0xCAFEBABEU ||
            mdec_out_bus.read32(mdec_dma1_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U) return fail(__LINE__);
    }


    // MDEC DMA1 decrement mode writes successive words below MADR.
    {
        auto mdec_reverse_bus = std::make_unique<PsxBus>();
        TestMdecDmaEndpoint mdec;
        mdec.output_words = {0xA1B2C3D4U, 0xE5F60718U};
        mdec_reverse_bus->set_mdec_dma_endpoint(&mdec);
        constexpr std::uint32_t mdec_dma1_madr =
            DmaController::channel_base + 0x10U;
        constexpr std::uint32_t mdec_dma1_bcr =
            DmaController::channel_base + 0x14U;
        constexpr std::uint32_t mdec_dma1_chcr =
            DmaController::channel_base + 0x18U;
        constexpr std::uint32_t destination = 0x00007800U;
        if (mdec_reverse_bus->write32(dpcr, 0x00000080U) != MemoryAccess::success ||
            mdec_reverse_bus->write32(mdec_dma1_madr, destination) != MemoryAccess::success ||
            mdec_reverse_bus->write32(mdec_dma1_bcr, 2U) != MemoryAccess::success ||
            mdec_reverse_bus->write32(mdec_dma1_chcr, 0x11000002U) != MemoryAccess::success ||
            mdec_reverse_bus->cpu_bus_available()) return fail(__LINE__);
        mdec_reverse_bus->advance_cpu_cycles(2U);
        if (mdec_reverse_bus->read32(destination, word) != MemoryAccess::success ||
            word != 0xA1B2C3D4U ||
            mdec_reverse_bus->read32(destination - 4U, word) != MemoryAccess::success ||
            word != 0xE5F60718U ||
            mdec_reverse_bus->read32(mdec_dma1_madr, word) != MemoryAccess::success ||
            word != destination - 8U ||
            mdec_reverse_bus->read32(mdec_dma1_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U) return fail(__LINE__);
    }

    // PIO DMA5 supports manual RAM-to-expansion and expansion-to-RAM paths.
    {
        PsxBus pio_bus{};
        TestPioDmaEndpoint pio;
        pio.output_words = {0x13579BDFU};
        pio_bus.set_pio_dma_endpoint(&pio);
        constexpr std::uint32_t pio_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pio_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pio_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t pio_ram = 0x00007800U;
        if (pio_bus.write32(pio_ram, 0x2468ACE0U) != MemoryAccess::success ||
            pio_bus.write32(dpcr, 0x00800000U) != MemoryAccess::success ||
            pio_bus.write32(pio_madr, pio_ram) != MemoryAccess::success ||
            pio_bus.write32(pio_bcr, 1U) != MemoryAccess::success ||
            pio_bus.write32(pio_chcr, 0x11000001U) != MemoryAccess::success ||
            pio_bus.cpu_bus_available()) return fail(__LINE__);
        pio_bus.advance_cpu_cycles(1U);
        if (pio.input_words.size() != 1U ||
            pio.input_words[0] != 0x2468ACE0U ||
            pio_bus.read32(pio_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U) return fail(__LINE__);

        if (pio_bus.write32(pio_madr, pio_ram + 4U) != MemoryAccess::success ||
            pio_bus.write32(pio_bcr, 1U) != MemoryAccess::success ||
            pio_bus.write32(pio_chcr, 0x11000000U) != MemoryAccess::success)
            return fail(__LINE__);
        pio_bus.advance_cpu_cycles(1U);
        if (pio_bus.read32(pio_ram + 4U, word) != MemoryAccess::success ||
            word != 0x13579BDFU ||
            pio_bus.read32(pio_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U) return fail(__LINE__);
    }


    // PIO DREQ backpressure leaves the channel pending and resumes cleanly.
    {
        PsxBus pio_wait_bus{};
        TestPioDmaEndpoint pio;
        pio.accept_input = false;
        pio_wait_bus.set_pio_dma_endpoint(&pio);
        constexpr std::uint32_t pio_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pio_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pio_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t pio_ram = 0x00007C00U;
        if (pio_wait_bus.write32(pio_ram, 0xAABBCCDDU) != MemoryAccess::success ||
            pio_wait_bus.write32(dpcr, 0x00800000U) != MemoryAccess::success ||
            pio_wait_bus.write32(pio_madr, pio_ram) != MemoryAccess::success ||
            pio_wait_bus.write32(pio_bcr, 1U) != MemoryAccess::success ||
            pio_wait_bus.write32(pio_chcr, 0x11000001U) != MemoryAccess::success)
            return fail(__LINE__);
        pio_wait_bus.advance_cpu_cycles(4U);
        if (!pio.input_words.empty() || !pio_wait_bus.cpu_bus_available())
            return fail(__LINE__);
        pio.accept_input = true;
        pio_wait_bus.advance_cpu_cycles(1U);
        if (pio.input_words.size() != 1U ||
            pio.input_words[0] != 0xAABBCCDDU ||
            pio_wait_bus.read32(pio_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U) return fail(__LINE__);
    }

    // Replacing a blocked PIO endpoint redirects the pending request to the
    // new non-owning endpoint; the old endpoint must not receive a callback.
    {
        PsxBus pio_replace_bus{};
        TestPioDmaEndpoint old_endpoint;
        TestPioDmaEndpoint new_endpoint;
        old_endpoint.accept_input = false;
        pio_replace_bus.set_pio_dma_endpoint(&old_endpoint);
        constexpr std::uint32_t pio_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pio_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pio_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t pio_ram = 0x00007D00U;
        if (pio_replace_bus.write32(pio_ram, 0xC001D00DU) != MemoryAccess::success ||
            pio_replace_bus.write32(dpcr, 0x00800000U) != MemoryAccess::success ||
            pio_replace_bus.write32(pio_madr, pio_ram) != MemoryAccess::success ||
            pio_replace_bus.write32(pio_bcr, 1U) != MemoryAccess::success ||
            pio_replace_bus.write32(pio_chcr, 0x11000001U) != MemoryAccess::success)
            return fail(__LINE__);
        pio_replace_bus.advance_cpu_cycles(3U);
        if (!old_endpoint.input_words.empty() || !new_endpoint.input_words.empty())
            return fail(__LINE__);
        pio_replace_bus.set_pio_dma_endpoint(&new_endpoint);
        pio_replace_bus.advance_cpu_cycles(1U);
        if (!old_endpoint.input_words.empty() || new_endpoint.input_words.size() != 1U ||
            new_endpoint.input_words[0] != 0xC001D00DU ||
            pio_replace_bus.read32(pio_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U)
            return fail(__LINE__);
        pio_replace_bus.set_pio_dma_endpoint(nullptr);
    }

    // Replacing a blocked MDEC DMA0 endpoint redirects the pending request
    // to the new endpoint without delivering data to the detached endpoint.
    {
        PsxBus mdec_replace_bus{};
        TestMdecDmaEndpoint old_endpoint;
        TestMdecDmaEndpoint new_endpoint;
        old_endpoint.accept_input = false;
        mdec_replace_bus.set_mdec_dma_endpoint(&old_endpoint);
        constexpr std::uint32_t mdec_madr = DmaController::channel_base;
        constexpr std::uint32_t mdec_bcr = DmaController::channel_base + 4U;
        constexpr std::uint32_t mdec_chcr = DmaController::channel_base + 8U;
        constexpr std::uint32_t mdec_ram = 0x00007D40U;
        if (mdec_replace_bus.write32(mdec_ram, 0xA55A3CC3U) != MemoryAccess::success ||
            mdec_replace_bus.write32(dpcr, 0x00000008U) != MemoryAccess::success ||
            mdec_replace_bus.write32(mdec_madr, mdec_ram) != MemoryAccess::success ||
            mdec_replace_bus.write32(mdec_bcr, (1U << 16U) | 1U) != MemoryAccess::success ||
            mdec_replace_bus.write32(mdec_chcr, 0x01000201U) != MemoryAccess::success)
            return fail(__LINE__);
        mdec_replace_bus.advance_cpu_cycles(3U);
        if (!old_endpoint.input_words.empty() || !new_endpoint.input_words.empty() ||
            mdec_replace_bus.read32(mdec_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) == 0U)
            return fail(__LINE__);
        mdec_replace_bus.set_mdec_dma_endpoint(&new_endpoint);
        mdec_replace_bus.advance_cpu_cycles(1U);
        if (!old_endpoint.input_words.empty() || new_endpoint.input_words.size() != 1U ||
            new_endpoint.input_words[0] != 0xA55A3CC3U ||
            mdec_replace_bus.read32(mdec_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U)
            return fail(__LINE__);
        mdec_replace_bus.set_mdec_dma_endpoint(nullptr);
    }

    // PIO sync modes other than manual are rejected rather than left busy.
    {
        PsxBus invalid_pio_bus{};
        TestPioDmaEndpoint pio;
        invalid_pio_bus.set_pio_dma_endpoint(&pio);
        constexpr std::uint32_t pio_chcr = DmaController::channel_base + 0x58U;
        if (invalid_pio_bus.write32(dpcr, 0x00800000U) != MemoryAccess::success ||
            invalid_pio_bus.write32(pio_chcr, 0x11000200U) != MemoryAccess::success ||
            invalid_pio_bus.read32(pio_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U ||
            invalid_pio_bus.read32(dicr, word) != MemoryAccess::success ||
            (word & (1U << 15U)) == 0U) return fail(__LINE__);
    }


    // Runtime arbitration: a priority-0 DMA5 request must receive the first
    // grant over a simultaneously ready priority-7 DMA0 request.
    {
        PsxBus arbitration_bus{};
        TestMdecDmaEndpoint mdec;
        TestPioDmaEndpoint pio;
        arbitration_bus.set_mdec_dma_endpoint(&mdec);
        arbitration_bus.set_pio_dma_endpoint(&pio);
        constexpr std::uint32_t dma0_madr = DmaController::channel_base;
        constexpr std::uint32_t dma0_bcr = DmaController::channel_base + 4U;
        constexpr std::uint32_t dma0_chcr = DmaController::channel_base + 8U;
        constexpr std::uint32_t dma5_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t dma5_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t dma5_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t dma0_source = 0x00007D00U;
        constexpr std::uint32_t dma5_source = 0x00007D04U;
        if (arbitration_bus.write32(dma0_source, 0x11112222U) != MemoryAccess::success ||
            arbitration_bus.write32(dma5_source, 0x33334444U) != MemoryAccess::success ||
            arbitration_bus.write32(dma0_madr, dma0_source) != MemoryAccess::success ||
            arbitration_bus.write32(dma0_bcr, 1U) != MemoryAccess::success ||
            arbitration_bus.write32(dma0_chcr, 0x11000001U) != MemoryAccess::success ||
            arbitration_bus.write32(dma5_madr, dma5_source) != MemoryAccess::success ||
            arbitration_bus.write32(dma5_bcr, 1U) != MemoryAccess::success ||
            arbitration_bus.write32(dma5_chcr, 0x11000001U) != MemoryAccess::success ||
            // DMA0: priority 7 + enable; DMA5: priority 0 + enable.
            arbitration_bus.write32(dpcr, 0x0080000FU) != MemoryAccess::success)
            return fail(__LINE__);
        arbitration_bus.advance_cpu_cycles(1U);
        if (pio.input_words.size() != 1U ||
            pio.input_words[0] != 0x33334444U ||
            !mdec.input_words.empty()) return fail(__LINE__);
        arbitration_bus.advance_cpu_cycles(1U);
        if (mdec.input_words.size() != 1U ||
            mdec.input_words[0] != 0x11112222U) return fail(__LINE__);
    }

    // Reverse the priorities with both device requests immediately ready:
    // DMA0 must receive the first grant, then DMA5 on the next clock.
    {
        PsxBus arbitration_bus{};
        TestMdecDmaEndpoint mdec;
        TestPioDmaEndpoint pio;
        arbitration_bus.set_mdec_dma_endpoint(&mdec);
        arbitration_bus.set_pio_dma_endpoint(&pio);
        constexpr std::uint32_t dma0_madr = DmaController::channel_base;
        constexpr std::uint32_t dma0_bcr = DmaController::channel_base + 4U;
        constexpr std::uint32_t dma0_chcr = DmaController::channel_base + 8U;
        constexpr std::uint32_t dma5_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t dma5_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t dma5_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t dma0_source = 0x00007D20U;
        constexpr std::uint32_t dma5_source = 0x00007D24U;
        if (arbitration_bus.write32(dma0_source, 0x55667788U) != MemoryAccess::success ||
            arbitration_bus.write32(dma5_source, 0x99AABBCCU) != MemoryAccess::success ||
            arbitration_bus.write32(dma0_madr, dma0_source) != MemoryAccess::success ||
            arbitration_bus.write32(dma0_bcr, 1U) != MemoryAccess::success ||
            arbitration_bus.write32(dma0_chcr, 0x11000001U) != MemoryAccess::success ||
            arbitration_bus.write32(dma5_madr, dma5_source) != MemoryAccess::success ||
            arbitration_bus.write32(dma5_bcr, 1U) != MemoryAccess::success ||
            arbitration_bus.write32(dma5_chcr, 0x11000001U) != MemoryAccess::success ||
            // DMA0 priority 0 + enable; DMA5 priority 7 + enable.
            arbitration_bus.write32(dpcr, 0x00F00008U) != MemoryAccess::success)
            return fail(__LINE__);
        arbitration_bus.advance_cpu_cycles(1U);
        if (mdec.input_words.size() != 1U ||
            mdec.input_words[0] != 0x55667788U ||
            !pio.input_words.empty()) return fail(__LINE__);
        arbitration_bus.advance_cpu_cycles(1U);
        if (pio.input_words.size() != 1U ||
            pio.input_words[0] != 0x99AABBCCU) return fail(__LINE__);
    }


    // Per-cycle differential replay of simultaneous DMA0/MDEC and
    // DMA5/PIO requests across two-word transfers. Both channels are ready
    // immediately; verify sustained priority, per-word state, and completion
    // in both priority arrangements.
    {
        constexpr std::uint32_t dma0_madr = DmaController::channel_base;
        constexpr std::uint32_t dma0_bcr = DmaController::channel_base + 4U;
        constexpr std::uint32_t dma0_chcr = DmaController::channel_base + 8U;
        constexpr std::uint32_t dma5_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t dma5_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t dma5_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t dma0_source = 0x00007D40U;
        constexpr std::uint32_t dma5_source = 0x00007D48U;
        constexpr std::uint32_t dma0_value0 = 0x13572468U;
        constexpr std::uint32_t dma0_value1 = 0x24681357U;
        constexpr std::uint32_t dma5_value0 = 0x89ABCDEFU;
        constexpr std::uint32_t dma5_value1 = 0x76543210U;
        constexpr std::uint32_t interrupt_status = 0x1F801070U;
        constexpr std::uint32_t dicr_expected =
            (1U << 31U) | (1U << 29U) | (1U << 24U);

        const auto configure = [&](PsxBus& replay_bus,
                                   TestMdecDmaEndpoint& replay_mdec,
                                   TestPioDmaEndpoint& replay_pio,
                                   const bool dma0_first) {
            replay_bus.set_mdec_dma_endpoint(&replay_mdec);
            replay_bus.set_pio_dma_endpoint(&replay_pio);
            return replay_bus.write32(dma0_source, dma0_value0) == MemoryAccess::success &&
                replay_bus.write32(dma0_source + 4U, dma0_value1) == MemoryAccess::success &&
                replay_bus.write32(dma5_source, dma5_value0) == MemoryAccess::success &&
                replay_bus.write32(dma5_source + 4U, dma5_value1) == MemoryAccess::success &&
                replay_bus.write32(dicr, 0x00A10000U) == MemoryAccess::success &&
                replay_bus.write32(dma0_madr, dma0_source) == MemoryAccess::success &&
                replay_bus.write32(dma0_bcr, 2U) == MemoryAccess::success &&
                replay_bus.write32(dma0_chcr, 0x11000001U) == MemoryAccess::success &&
                replay_bus.write32(dma5_madr, dma5_source) == MemoryAccess::success &&
                replay_bus.write32(dma5_bcr, 2U) == MemoryAccess::success &&
                replay_bus.write32(dma5_chcr, 0x11000001U) == MemoryAccess::success &&
                replay_bus.write32(dpcr, dma0_first ? 0x00F00008U : 0x0080000FU) ==
                    MemoryAccess::success;
        };

        for (const bool dma0_first : {false, true}) {
            PsxBus live_bus{};
            TestMdecDmaEndpoint live_mdec{};
            TestPioDmaEndpoint live_pio{};
            if (!configure(live_bus, live_mdec, live_pio, dma0_first))
                return fail(__LINE__);

            for (std::uint32_t cycle = 1U; cycle <= 4U; ++cycle) {
                live_bus.advance_cpu_cycles(1U);

                PsxBus replay_bus{};
                TestMdecDmaEndpoint replay_mdec{};
                TestPioDmaEndpoint replay_pio{};
                if (!configure(replay_bus, replay_mdec, replay_pio, dma0_first))
                    return fail(__LINE__);
                replay_bus.advance_cpu_cycles(cycle);

                std::uint32_t live_dma0_madr = 0U, replay_dma0_madr = 0U;
                std::uint32_t live_dma0_bcr = 0U, replay_dma0_bcr = 0U;
                std::uint32_t live_dma0_chcr = 0U, replay_dma0_chcr = 0U;
                std::uint32_t live_dma5_madr = 0U, replay_dma5_madr = 0U;
                std::uint32_t live_dma5_bcr = 0U, replay_dma5_bcr = 0U;
                std::uint32_t live_dma5_chcr = 0U, replay_dma5_chcr = 0U;
                std::uint32_t live_dicr = 0U, replay_dicr = 0U;
                std::uint16_t live_irq = 0U, replay_irq = 0U;
                if (live_bus.read32(dma0_madr, live_dma0_madr) != MemoryAccess::success ||
                    replay_bus.read32(dma0_madr, replay_dma0_madr) != MemoryAccess::success ||
                    live_bus.read32(dma0_bcr, live_dma0_bcr) != MemoryAccess::success ||
                    replay_bus.read32(dma0_bcr, replay_dma0_bcr) != MemoryAccess::success ||
                    live_bus.read32(dma0_chcr, live_dma0_chcr) != MemoryAccess::success ||
                    replay_bus.read32(dma0_chcr, replay_dma0_chcr) != MemoryAccess::success ||
                    live_bus.read32(dma5_madr, live_dma5_madr) != MemoryAccess::success ||
                    replay_bus.read32(dma5_madr, replay_dma5_madr) != MemoryAccess::success ||
                    live_bus.read32(dma5_bcr, live_dma5_bcr) != MemoryAccess::success ||
                    replay_bus.read32(dma5_bcr, replay_dma5_bcr) != MemoryAccess::success ||
                    live_bus.read32(dma5_chcr, live_dma5_chcr) != MemoryAccess::success ||
                    replay_bus.read32(dma5_chcr, replay_dma5_chcr) != MemoryAccess::success ||
                    live_bus.read32(dicr, live_dicr) != MemoryAccess::success ||
                    replay_bus.read32(dicr, replay_dicr) != MemoryAccess::success ||
                    live_bus.read16(interrupt_status, live_irq) != MemoryAccess::success ||
                    replay_bus.read16(interrupt_status, replay_irq) != MemoryAccess::success ||
                    live_dma0_madr != replay_dma0_madr ||
                    live_dma0_bcr != replay_dma0_bcr ||
                    live_dma0_chcr != replay_dma0_chcr ||
                    live_dma5_madr != replay_dma5_madr ||
                    live_dma5_bcr != replay_dma5_bcr ||
                    live_dma5_chcr != replay_dma5_chcr ||
                    live_dicr != replay_dicr || live_irq != replay_irq ||
                    live_mdec.input_words != replay_mdec.input_words ||
                    live_pio.input_words != replay_pio.input_words ||
                    live_bus.dma_bus_owned() != replay_bus.dma_bus_owned() ||
                    live_bus.cpu_bus_available() != replay_bus.cpu_bus_available())
                    return fail(__LINE__);

                const auto& first_words = dma0_first ? live_mdec.input_words :
                                                        live_pio.input_words;
                const auto& second_words = dma0_first ? live_pio.input_words :
                                                         live_mdec.input_words;
                const auto first_count = cycle < 2U ? cycle : 2U;
                const auto second_count = cycle > 2U ? cycle - 2U : 0U;
                if (first_words.size() != first_count ||
                    second_words.size() != second_count)
                    return fail(__LINE__);

                if (cycle <= 2U) {
                    const auto expected = dma0_first
                        ? (cycle == 1U ? dma0_value0 : dma0_value1)
                        : (cycle == 1U ? dma5_value0 : dma5_value1);
                    if (first_words[cycle - 1U] != expected)
                        return fail(__LINE__);
                } else {
                    const auto expected = dma0_first
                        ? (cycle == 3U ? dma5_value0 : dma5_value1)
                        : (cycle == 3U ? dma0_value0 : dma0_value1);
                    if (second_words[cycle - 3U] != expected)
                        return fail(__LINE__);
                }

                if (cycle == 4U &&
                    ((live_dicr & dicr_expected) != dicr_expected ||
                     (live_irq & (1U << 3U)) == 0U ||
                     (live_dma0_chcr & (1U << 24U)) != 0U ||
                     (live_dma5_chcr & (1U << 24U)) != 0U ||
                     !live_bus.cpu_bus_available()))
                    return fail(__LINE__);
            }
        }
    }

    // Equal-priority DMA0/MDEC and DMA5/PIO contend continuously.
    // The arbiter must alternate grants at each completed word boundary:
    // DMA5, DMA0, DMA5, DMA0. Each cumulative clock is checked against an
    // independent replay, including both channels' registers and IRQ state.
    {
        constexpr std::uint32_t dma0_madr = DmaController::channel_base;
        constexpr std::uint32_t dma0_bcr = DmaController::channel_base + 4U;
        constexpr std::uint32_t dma0_chcr = DmaController::channel_base + 8U;
        constexpr std::uint32_t dma5_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t dma5_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t dma5_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t dma0_source = 0x00007D60U;
        constexpr std::uint32_t dma5_source = 0x00007D68U;
        constexpr std::uint32_t dma0_value0 = 0x10203040U;
        constexpr std::uint32_t dma0_value1 = 0x50607080U;
        constexpr std::uint32_t dma5_value0 = 0x90A0B0C0U;
        constexpr std::uint32_t dma5_value1 = 0xD0E0F001U;
        constexpr std::uint32_t interrupt_status = 0x1F801070U;
        constexpr std::uint32_t dicr_expected =
            (1U << 31U) | (1U << 29U) | (1U << 24U);

        const auto configure_equal_priority = [&](PsxBus& replay_bus,
                                                   TestMdecDmaEndpoint& replay_mdec,
                                                   TestPioDmaEndpoint& replay_pio) {
            replay_bus.set_mdec_dma_endpoint(&replay_mdec);
            replay_bus.set_pio_dma_endpoint(&replay_pio);
            return replay_bus.write32(dma0_source, dma0_value0) == MemoryAccess::success &&
                replay_bus.write32(dma0_source + 4U, dma0_value1) == MemoryAccess::success &&
                replay_bus.write32(dma5_source, dma5_value0) == MemoryAccess::success &&
                replay_bus.write32(dma5_source + 4U, dma5_value1) == MemoryAccess::success &&
                replay_bus.write32(dicr, 0x00A10000U) == MemoryAccess::success &&
                replay_bus.write32(dma0_madr, dma0_source) == MemoryAccess::success &&
                replay_bus.write32(dma0_bcr, 2U) == MemoryAccess::success &&
                replay_bus.write32(dma0_chcr, 0x11000001U) == MemoryAccess::success &&
                replay_bus.write32(dma5_madr, dma5_source) == MemoryAccess::success &&
                replay_bus.write32(dma5_bcr, 2U) == MemoryAccess::success &&
                replay_bus.write32(dma5_chcr, 0x11000001U) == MemoryAccess::success &&
                // DMA0 and DMA5 both priority 0 and enabled.
                replay_bus.write32(dpcr, 0x00800008U) == MemoryAccess::success;
        };

        PsxBus live_bus{};
        TestMdecDmaEndpoint live_mdec{};
        TestPioDmaEndpoint live_pio{};
        if (!configure_equal_priority(live_bus, live_mdec, live_pio))
            return fail(__LINE__);

        for (std::uint32_t cycle = 1U; cycle <= 4U; ++cycle) {
            live_bus.advance_cpu_cycles(1U);

            PsxBus replay_bus{};
            TestMdecDmaEndpoint replay_mdec{};
            TestPioDmaEndpoint replay_pio{};
            if (!configure_equal_priority(replay_bus, replay_mdec, replay_pio))
                return fail(__LINE__);
            replay_bus.advance_cpu_cycles(cycle);

            std::uint32_t live_dma0_madr = 0U, replay_dma0_madr = 0U;
            std::uint32_t live_dma0_bcr = 0U, replay_dma0_bcr = 0U;
            std::uint32_t live_dma0_chcr = 0U, replay_dma0_chcr = 0U;
            std::uint32_t live_dma5_madr = 0U, replay_dma5_madr = 0U;
            std::uint32_t live_dma5_bcr = 0U, replay_dma5_bcr = 0U;
            std::uint32_t live_dma5_chcr = 0U, replay_dma5_chcr = 0U;
            std::uint32_t live_dicr = 0U, replay_dicr = 0U;
            std::uint16_t live_irq = 0U, replay_irq = 0U;
            if (live_bus.read32(dma0_madr, live_dma0_madr) != MemoryAccess::success ||
                replay_bus.read32(dma0_madr, replay_dma0_madr) != MemoryAccess::success ||
                live_bus.read32(dma0_bcr, live_dma0_bcr) != MemoryAccess::success ||
                replay_bus.read32(dma0_bcr, replay_dma0_bcr) != MemoryAccess::success ||
                live_bus.read32(dma0_chcr, live_dma0_chcr) != MemoryAccess::success ||
                replay_bus.read32(dma0_chcr, replay_dma0_chcr) != MemoryAccess::success ||
                live_bus.read32(dma5_madr, live_dma5_madr) != MemoryAccess::success ||
                replay_bus.read32(dma5_madr, replay_dma5_madr) != MemoryAccess::success ||
                live_bus.read32(dma5_bcr, live_dma5_bcr) != MemoryAccess::success ||
                replay_bus.read32(dma5_bcr, replay_dma5_bcr) != MemoryAccess::success ||
                live_bus.read32(dma5_chcr, live_dma5_chcr) != MemoryAccess::success ||
                replay_bus.read32(dma5_chcr, replay_dma5_chcr) != MemoryAccess::success ||
                live_bus.read32(dicr, live_dicr) != MemoryAccess::success ||
                replay_bus.read32(dicr, replay_dicr) != MemoryAccess::success ||
                live_bus.read16(interrupt_status, live_irq) != MemoryAccess::success ||
                replay_bus.read16(interrupt_status, replay_irq) != MemoryAccess::success ||
                live_dma0_madr != replay_dma0_madr ||
                live_dma0_bcr != replay_dma0_bcr ||
                live_dma0_chcr != replay_dma0_chcr ||
                live_dma5_madr != replay_dma5_madr ||
                live_dma5_bcr != replay_dma5_bcr ||
                live_dma5_chcr != replay_dma5_chcr ||
                live_dicr != replay_dicr || live_irq != replay_irq ||
                live_mdec.input_words != replay_mdec.input_words ||
                live_pio.input_words != replay_pio.input_words ||
                live_bus.dma_bus_owned() != replay_bus.dma_bus_owned() ||
                live_bus.cpu_bus_available() != replay_bus.cpu_bus_available())
                return fail(__LINE__);

            const auto expected_mdec_count = cycle / 2U;
            const auto expected_pio_count = (cycle + 1U) / 2U;
            if (live_mdec.input_words.size() != expected_mdec_count ||
                live_pio.input_words.size() != expected_pio_count)
                return fail(__LINE__);

            if (cycle == 1U && live_pio.input_words[0] != dma5_value0)
                return fail(__LINE__);
            if (cycle == 2U && live_mdec.input_words[0] != dma0_value0)
                return fail(__LINE__);
            if (cycle == 3U && live_pio.input_words[1] != dma5_value1)
                return fail(__LINE__);
            if (cycle == 4U && live_mdec.input_words[1] != dma0_value1)
                return fail(__LINE__);

            // A word grant is released at the clock boundary. Each channel
            // clears BUSY as soon as its own second word is transferred.
            const bool dma0_busy = (live_dma0_chcr & (1U << 24U)) != 0U;
            const bool dma5_busy = (live_dma5_chcr & (1U << 24U)) != 0U;
            if (dma0_busy != (expected_mdec_count < 2U) ||
                dma5_busy != (expected_pio_count < 2U))
                return fail(__LINE__);
            if (cycle == 4U) {
                if ((live_dicr & (1U << 29U)) == 0U)
                    return fail(__LINE__);
                if ((live_dicr & (1U << 24U)) == 0U)
                    return fail(__LINE__);
                if ((live_dicr & (1U << 31U)) == 0U)
                    return fail(__LINE__);
                if ((live_irq & (1U << 3U)) == 0U)
                    return fail(__LINE__);
                if ((live_dma0_chcr & (1U << 24U)) != 0U)
                    return fail(__LINE__);
                if ((live_dma5_chcr & (1U << 24U)) != 0U)
                    return fail(__LINE__);
                if (!live_bus.cpu_bus_available())
                    return fail(__LINE__);
            }
        }
    }

    // Equal-priority DMA5 and DMA6 both request the bus, but DMA5 is
    // immediately eligible while OTC must finish its three-clock startup.
    {
        PsxBus equal_priority_bus{};
        TestPioDmaEndpoint pio;
        constexpr std::uint32_t pio_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pio_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pio_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t shared_destination = 0x00007D80U;
        constexpr std::uint32_t pio_value = 0xA55A3CC3U;
        pio.output_words.push_back(pio_value);
        equal_priority_bus.set_pio_dma_endpoint(&pio);
        if (equal_priority_bus.write32(pio_madr, shared_destination) != MemoryAccess::success ||
            equal_priority_bus.write32(pio_bcr, 1U) != MemoryAccess::success ||
            equal_priority_bus.write32(pio_chcr, 0x11000000U) != MemoryAccess::success ||
            equal_priority_bus.write32(otc_madr, shared_destination) != MemoryAccess::success ||
            equal_priority_bus.write32(otc_bcr, 1U) != MemoryAccess::success ||
            equal_priority_bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            // DMA5 and DMA6 both priority 0 and enabled.
            equal_priority_bus.write32(dpcr, 0x08800000U) != MemoryAccess::success)
            return fail(__LINE__);

        // DMA5 is ready immediately; DMA6 is not eligible until its
        // three-clock startup window has elapsed.
        equal_priority_bus.advance_cpu_cycles(1U);
        if (equal_priority_bus.read32(shared_destination, word) != MemoryAccess::success ||
            word != pio_value || pio.output_index != 1U ||
            // DMA5's grant moves it to rank 0; all channels it had outranked
            // become one rank older. The remaining ranks are observable live.
            equal_priority_bus.read32(arbitration_state, word) !=
                MemoryAccess::success || word != 0x001858D1U)
            return fail(__LINE__);

        equal_priority_bus.advance_cpu_cycles(2U);
        if (equal_priority_bus.read32(shared_destination, word) !=
                MemoryAccess::success || word != pio_value)
            return fail(__LINE__);
        equal_priority_bus.advance_cpu_cycles(1U);
        if (equal_priority_bus.read32(shared_destination, word) !=
                MemoryAccess::success || word != 0x00FFFFFFU ||
            // OTC's subsequent grant moves DMA6 to rank 0 and ages the
            // channels that were more recently served than DMA6.
            equal_priority_bus.read32(arbitration_state, word) !=
                MemoryAccess::success || word != 0x0000EB1AU)
            return fail(__LINE__);
    }

    // DPCR priority changes are observed at the next word boundary:
    // PIO wins initially, OTC takes the next grant after its startup delay,
    // then PIO retakes the bus when software raises its priority.
    {
        auto dynamic_priority_bus = std::make_unique<PsxBus>();
        TestPioDmaEndpoint dynamic_pio{};
        constexpr std::uint32_t dynamic_pio_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t dynamic_pio_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t dynamic_pio_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t dynamic_otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t dynamic_otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t dynamic_otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t dynamic_pio_destination = 0x00007E00U;
        constexpr std::uint32_t dynamic_otc_destination = 0x00007E20U;
        constexpr std::uint32_t first_pio_word = 0xA1B2C3D4U;
        constexpr std::uint32_t second_pio_word = 0x55667788U;
        constexpr std::uint32_t third_pio_word = 0x11223344U;
        constexpr std::uint32_t fourth_pio_word = 0x99AABBCCU;
        constexpr std::uint32_t otc_second_word_guard = 0x13579BDFU;
        dynamic_pio.output_words = {first_pio_word, second_pio_word,
            third_pio_word, fourth_pio_word};
        dynamic_priority_bus->set_pio_dma_endpoint(&dynamic_pio);
        if (dynamic_priority_bus->write32(dynamic_otc_destination - 4U,
                otc_second_word_guard) != MemoryAccess::success ||
            dynamic_priority_bus->write32(dynamic_pio_madr, dynamic_pio_destination) !=
                MemoryAccess::success ||
            dynamic_priority_bus->write32(dynamic_pio_bcr, 4U) != MemoryAccess::success ||
            dynamic_priority_bus->write32(dynamic_pio_chcr, 0x11000000U) !=
                MemoryAccess::success ||
            dynamic_priority_bus->write32(dynamic_otc_madr, dynamic_otc_destination) !=
                MemoryAccess::success ||
            dynamic_priority_bus->write32(dynamic_otc_bcr, 2U) != MemoryAccess::success ||
            dynamic_priority_bus->write32(dynamic_otc_chcr, 0x11000000U) !=
                MemoryAccess::success ||
            dynamic_priority_bus->write32(dpcr, 0x08800000U) != MemoryAccess::success)
            return fail(__LINE__);

        dynamic_priority_bus->advance_cpu_cycles(1U);
        if (dynamic_pio.output_index != 1U ||
            dynamic_priority_bus->read32(dynamic_pio_destination, word) !=
                MemoryAccess::success || word != first_pio_word)
            return fail(__LINE__);

        // Give OTC priority 0 and PIO priority 7 while both remain enabled.
        if (dynamic_priority_bus->write32(dpcr, 0x08F00000U) != MemoryAccess::success)
            return fail(__LINE__);
        dynamic_priority_bus->advance_cpu_cycles(3U);
        if (dynamic_priority_bus->read32(dynamic_otc_destination, word) !=
                MemoryAccess::success || word != dynamic_otc_destination - 4U ||
            dynamic_priority_bus->read32(dynamic_pio_chcr, word) !=
                MemoryAccess::success || (word & (1U << 24U)) == 0U)
            return fail(__LINE__);

        // Reverse the priorities at the next arbitration boundary. PIO must
        // receive the following word before OTC can consume its second word.
        if (dynamic_priority_bus->write32(dpcr, 0x0F800000U) != MemoryAccess::success)
            return fail(__LINE__);
        dynamic_priority_bus->advance_cpu_cycles(1U);
        if (dynamic_pio.output_index != 4U ||
            dynamic_priority_bus->read32(dynamic_pio_destination + 12U, word) !=
                MemoryAccess::success || word != fourth_pio_word ||
            dynamic_priority_bus->read32(dynamic_otc_destination - 4U, word) !=
                MemoryAccess::success || word != otc_second_word_guard)
            return fail(__LINE__);
    }

    // Independent per-cycle replay oracle for equal-priority DMA5/PIO
    // and DMA6/OTC requests. DMA5 is immediately eligible; DMA6 must finish
    // its startup interval before it can replace the shared RAM word.
    {
        constexpr std::uint32_t pio_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pio_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pio_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t shared_destination = 0x00007D80U;
        constexpr std::uint32_t pio_value = 0xA55A3CC3U;
        constexpr std::uint32_t interrupt_status = 0x1F801070U;

        const auto configure = [&](PsxBus& replay_bus,
                                   TestPioDmaEndpoint& replay_pio) {
            replay_pio.output_words.push_back(pio_value);
            replay_bus.set_pio_dma_endpoint(&replay_pio);
            return replay_bus.write32(pio_madr, shared_destination) ==
                       MemoryAccess::success &&
                replay_bus.write32(pio_bcr, 1U) == MemoryAccess::success &&
                replay_bus.write32(pio_chcr, 0x11000000U) ==
                    MemoryAccess::success &&
                replay_bus.write32(otc_madr, shared_destination) ==
                    MemoryAccess::success &&
                replay_bus.write32(otc_bcr, 1U) == MemoryAccess::success &&
                replay_bus.write32(otc_chcr, 0x11000000U) ==
                    MemoryAccess::success &&
                replay_bus.write32(dpcr, 0x08800000U) ==
                    MemoryAccess::success;
        };

        PsxBus live_bus{};
        TestPioDmaEndpoint live_pio{};
        if (!configure(live_bus, live_pio)) return fail(__LINE__);

        for (std::uint32_t cycle = 1U; cycle <= 4U; ++cycle) {
            live_bus.advance_cpu_cycles(1U);

            PsxBus replay_bus{};
            TestPioDmaEndpoint replay_pio{};
            if (!configure(replay_bus, replay_pio)) return fail(__LINE__);
            replay_bus.advance_cpu_cycles(cycle);

            std::uint32_t live_pio_chcr = 0U, replay_pio_chcr = 0U;
            std::uint32_t live_otc_chcr = 0U, replay_otc_chcr = 0U;
            std::uint32_t live_pio_madr = 0U, replay_pio_madr = 0U;
            std::uint32_t live_otc_madr = 0U, replay_otc_madr = 0U;
            std::uint32_t live_pio_bcr = 0U, replay_pio_bcr = 0U;
            std::uint32_t live_otc_bcr = 0U, replay_otc_bcr = 0U;
            std::uint32_t live_dicr = 0U, replay_dicr = 0U;
            std::uint32_t live_ram = 0U, replay_ram = 0U;
            std::uint16_t live_irq = 0U, replay_irq = 0U;
            if (live_bus.read32(pio_chcr, live_pio_chcr) != MemoryAccess::success ||
                replay_bus.read32(pio_chcr, replay_pio_chcr) != MemoryAccess::success ||
                live_bus.read32(otc_chcr, live_otc_chcr) != MemoryAccess::success ||
                replay_bus.read32(otc_chcr, replay_otc_chcr) != MemoryAccess::success ||
                live_bus.read32(pio_madr, live_pio_madr) != MemoryAccess::success ||
                replay_bus.read32(pio_madr, replay_pio_madr) != MemoryAccess::success ||
                live_bus.read32(otc_madr, live_otc_madr) != MemoryAccess::success ||
                replay_bus.read32(otc_madr, replay_otc_madr) != MemoryAccess::success ||
                live_bus.read32(pio_bcr, live_pio_bcr) != MemoryAccess::success ||
                replay_bus.read32(pio_bcr, replay_pio_bcr) != MemoryAccess::success ||
                live_bus.read32(otc_bcr, live_otc_bcr) != MemoryAccess::success ||
                replay_bus.read32(otc_bcr, replay_otc_bcr) != MemoryAccess::success ||
                live_bus.read32(dicr, live_dicr) != MemoryAccess::success ||
                replay_bus.read32(dicr, replay_dicr) != MemoryAccess::success ||
                live_bus.read32(shared_destination, live_ram) != MemoryAccess::success ||
                replay_bus.read32(shared_destination, replay_ram) != MemoryAccess::success ||
                live_bus.read16(interrupt_status, live_irq) != MemoryAccess::success ||
                replay_bus.read16(interrupt_status, replay_irq) != MemoryAccess::success ||
                live_pio_chcr != replay_pio_chcr ||
                live_otc_chcr != replay_otc_chcr ||
                live_pio_madr != replay_pio_madr ||
                live_otc_madr != replay_otc_madr ||
                live_pio_bcr != replay_pio_bcr ||
                live_otc_bcr != replay_otc_bcr ||
                live_dicr != replay_dicr ||
                live_ram != replay_ram ||
                live_irq != replay_irq ||
                live_pio.output_index != replay_pio.output_index ||
                live_bus.dma_bus_owned() != replay_bus.dma_bus_owned() ||
                live_bus.cpu_bus_available() != replay_bus.cpu_bus_available())
                return fail(__LINE__);

            const auto pio_busy = (live_pio_chcr & (1U << 24U)) != 0U;
            const auto otc_busy = (live_otc_chcr & (1U << 24U)) != 0U;
            if (cycle == 1U &&
                (pio_busy || !otc_busy || live_pio.output_index != 1U ||
                 live_ram != pio_value))
                return fail(__LINE__);
            if ((cycle == 2U || cycle == 3U) &&
                (!otc_busy || live_ram != pio_value ||
                 live_pio.output_index != 1U))
                return fail(__LINE__);
            if (cycle == 4U &&
                (pio_busy || otc_busy || live_ram != 0x00FFFFFFU ||
                 live_pio.output_index != 1U))
                return fail(__LINE__);
        }
    }

    // Differential replay for DMA4/SPU and DMA6/OTC under both DPCR priority encodings.
    // The SPU's 220-clock initial request delay means this fixture does not
    // establish simultaneous DMA4/DMA6 arbitration; that remains a separate gate.
    for (const auto dpcr_value : std::vector<std::uint32_t>{
             0x080F0000U, // DMA6 priority 0; DMA4 priority 7.
             0x0F080000U  // DMA4 priority 0; DMA6 priority 7.
         }) {
        constexpr std::uint32_t spu_madr = DmaController::channel_base + 0x40U;
        constexpr std::uint32_t spu_bcr = DmaController::channel_base + 0x44U;
        constexpr std::uint32_t spu_chcr = DmaController::channel_base + 0x48U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t spu_source = 0x00005000U;
        constexpr std::uint32_t otc_destination = 0x00003000U;
        constexpr std::uint32_t interrupt_status = 0x1F801070U;
        constexpr std::uint32_t dicr_enable =
            (1U << 20U) | (1U << 22U) | (1U << 23U);

        const auto configure_competing_dma = [&](PsxBus& replay_bus) {
            return replay_bus.write32(spu_source, 0xA1B2C3D4U) ==
                       MemoryAccess::success &&
                replay_bus.write16(0x1F801DA6U, 2U) == MemoryAccess::success &&
                replay_bus.write16(0x1F801DACU, 0x0004U) == MemoryAccess::success &&
                replay_bus.write16(0x1F801DAAU, 0x0020U) == MemoryAccess::success &&
                replay_bus.write32(dicr, dicr_enable) == MemoryAccess::success &&
                replay_bus.write32(spu_madr, spu_source) == MemoryAccess::success &&
                replay_bus.write32(spu_bcr, 0x00020001U) == MemoryAccess::success &&
                replay_bus.write32(spu_chcr, 0x01000201U) == MemoryAccess::success &&
                replay_bus.write32(otc_madr, otc_destination) == MemoryAccess::success &&
                replay_bus.write32(otc_bcr, 1U) == MemoryAccess::success &&
                replay_bus.write32(otc_chcr, 0x11000000U) == MemoryAccess::success &&
                // Both channels enabled; priority ordering is the test parameter.
                replay_bus.write32(dpcr, dpcr_value) == MemoryAccess::success;
        };

        auto live_bus = std::make_unique<PsxBus>();
        if (!configure_competing_dma(*live_bus)) return fail(__LINE__);
        constexpr std::uint32_t replay_limit = 1024U;
        bool completed = false;
        for (std::uint32_t cycle = 1U; cycle <= replay_limit; ++cycle) {
            live_bus->advance_cpu_cycles(1U);

            auto replay_bus = std::make_unique<PsxBus>();
            if (!configure_competing_dma(*replay_bus)) return fail(__LINE__);
            replay_bus->advance_cpu_cycles(cycle);

            std::uint32_t live_spu_madr = 0U, replay_spu_madr = 0U;
            std::uint32_t live_spu_bcr = 0U, replay_spu_bcr = 0U;
            std::uint32_t live_spu_chcr = 0U, replay_spu_chcr = 0U;
            std::uint32_t live_otc_madr = 0U, replay_otc_madr = 0U;
            std::uint32_t live_otc_bcr = 0U, replay_otc_bcr = 0U;
            std::uint32_t live_otc_chcr = 0U, replay_otc_chcr = 0U;
            std::uint32_t live_dicr = 0U, replay_dicr = 0U;
            std::uint32_t live_otc_word = 0U, replay_otc_word = 0U;
            std::uint16_t live_irq = 0U, replay_irq = 0U;
            if (live_bus->read32(spu_madr, live_spu_madr) != MemoryAccess::success ||
                replay_bus->read32(spu_madr, replay_spu_madr) != MemoryAccess::success ||
                live_bus->read32(spu_bcr, live_spu_bcr) != MemoryAccess::success ||
                replay_bus->read32(spu_bcr, replay_spu_bcr) != MemoryAccess::success ||
                live_bus->read32(spu_chcr, live_spu_chcr) != MemoryAccess::success ||
                replay_bus->read32(spu_chcr, replay_spu_chcr) != MemoryAccess::success ||
                live_bus->read32(otc_madr, live_otc_madr) != MemoryAccess::success ||
                replay_bus->read32(otc_madr, replay_otc_madr) != MemoryAccess::success ||
                live_bus->read32(otc_bcr, live_otc_bcr) != MemoryAccess::success ||
                replay_bus->read32(otc_bcr, replay_otc_bcr) != MemoryAccess::success ||
                live_bus->read32(otc_chcr, live_otc_chcr) != MemoryAccess::success ||
                replay_bus->read32(otc_chcr, replay_otc_chcr) != MemoryAccess::success ||
                live_bus->read32(dicr, live_dicr) != MemoryAccess::success ||
                replay_bus->read32(dicr, replay_dicr) != MemoryAccess::success ||
                live_bus->read32(otc_destination, live_otc_word) != MemoryAccess::success ||
                replay_bus->read32(otc_destination, replay_otc_word) != MemoryAccess::success ||
                live_bus->read16(interrupt_status, live_irq) != MemoryAccess::success ||
                replay_bus->read16(interrupt_status, replay_irq) != MemoryAccess::success ||
                live_spu_madr != replay_spu_madr ||
                live_spu_bcr != replay_spu_bcr ||
                live_spu_chcr != replay_spu_chcr ||
                live_otc_madr != replay_otc_madr ||
                live_otc_bcr != replay_otc_bcr ||
                live_otc_chcr != replay_otc_chcr ||
                live_dicr != replay_dicr || live_otc_word != replay_otc_word ||
                live_irq != replay_irq ||
                live_bus->dma_bus_owned() != replay_bus->dma_bus_owned() ||
                live_bus->cpu_bus_available() != replay_bus->cpu_bus_available() ||
                live_bus->spu_ram().read16(16U) != replay_bus->spu_ram().read16(16U) ||
                live_bus->spu_ram().read16(18U) != replay_bus->spu_ram().read16(18U))
                return fail(__LINE__);

            const auto spu_busy = (live_spu_chcr & (1U << 24U)) != 0U;
            const auto otc_busy = (live_otc_chcr & (1U << 24U)) != 0U;
            if (!spu_busy && !otc_busy && live_bus->cpu_bus_available()) {
                completed = true;
                if (live_otc_word != 0x00FFFFFFU ||
                    live_bus->spu_ram().read16(16U) != 0xC3D4U ||
                    live_bus->spu_ram().read16(18U) != 0xA1B2U ||
                    (live_dicr & (1U << 28U)) == 0U ||
                    (live_dicr & (1U << 30U)) == 0U ||
                    (live_dicr & (1U << 31U)) == 0U ||
                    (live_irq & (1U << 3U)) == 0U)
                    return fail(__LINE__);
                break;
            }
        }
        if (!completed) return fail(__LINE__);
    }

    // DMA4/SPU versus an already-running DMA6/OTC transfer. Start OTC first,
    // let its startup window expire and complete one word, then arm SPU while
    // OTC remains active. This creates a real shared-arbiter boundary: unlike
    // the simpler startup fixture above, both channels are eligible together.
    for (const auto dpcr_value : std::vector<std::uint32_t>{
             0x080F0000U, // DMA6/OTC priority 0; DMA4/SPU priority 7.
             0x0F080000U  // DMA4/SPU priority 0; DMA6/OTC priority 7.
         }) {
        constexpr std::uint32_t spu_madr = DmaController::channel_base + 0x40U;
        constexpr std::uint32_t spu_bcr = DmaController::channel_base + 0x44U;
        constexpr std::uint32_t spu_chcr = DmaController::channel_base + 0x48U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t spu_source = 0x0000A000U;
        constexpr std::uint32_t otc_destination = 0x00009000U;
        constexpr std::uint32_t otc_word_count = 1024U;
        constexpr std::uint32_t dicr_enable =
            (1U << 20U) | (1U << 22U) | (1U << 23U);

        auto bus = std::make_unique<PsxBus>();
        if (bus->write32(spu_source, 0xA1B2C3D4U) != MemoryAccess::success ||
            bus->write16(0x1F801DA6U, 2U) != MemoryAccess::success ||
            bus->write16(0x1F801DACU, 0x0004U) != MemoryAccess::success ||
            bus->write16(0x1F801DAAU, 0x0020U) != MemoryAccess::success ||
            bus->write32(dicr, dicr_enable) != MemoryAccess::success ||
            bus->write32(otc_madr, otc_destination) != MemoryAccess::success ||
            bus->write32(otc_bcr, otc_word_count) != MemoryAccess::success ||
            bus->write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus->write32(dpcr, dpcr_value) != MemoryAccess::success)
            return fail(__LINE__);

        // Three startup clocks elapse; the fourth clock transfers OTC word 1.
        bus->advance_cpu_cycles(4U);
        if (bus->read32(otc_destination, word) != MemoryAccess::success ||
            word != otc_destination - 4U)
            return fail(__LINE__);

        // Arm SPU after OTC has begun. SPU's documented first-request latency
        // is 220 clocks, so keep OTC active long enough to contend when DREQ
        // becomes ready.
        if (bus->write32(spu_madr, spu_source) != MemoryAccess::success ||
            bus->write32(spu_bcr, 0x00020001U) != MemoryAccess::success ||
            bus->write32(spu_chcr, 0x01000201U) != MemoryAccess::success)
            return fail(__LINE__);
        // Let the SPU request timer expire, then snapshot OTC's live
        // address immediately before the next arbitration decision.
        bus->advance_cpu_cycles(DmaController::spu_initial_request_cycles);
        std::uint32_t otc_madr_before = 0U;
        if (bus->read32(otc_madr, otc_madr_before) != MemoryAccess::success)
            return fail(__LINE__);

        // The next tick arbitrates with both requests eligible.
        bus->advance_cpu_cycles(1U);
        std::uint32_t otc_madr_after = 0U;
        if (bus->read32(otc_madr, otc_madr_after) != MemoryAccess::success)
            return fail(__LINE__);

        const bool spu_has_priority = ((dpcr_value >> 16U) & 0x7U) == 0U;
        if (spu_has_priority) {
            // SPU wins the boundary and owns its block; OTC's address stalls.
            if (otc_madr_after != otc_madr_before || !bus->dma_bus_owned() ||
                bus->spu_ram().read16(16U) != 0U)
                return fail(__LINE__);
        } else {
            // OTC wins one more word boundary before releasing the bus.
            if (otc_madr_after != otc_madr_before - 4U || bus->dma_bus_owned() ||
                bus->spu_ram().read16(16U) != 0U)
                return fail(__LINE__);
        }

        // Both transfers must eventually retire, regardless of which device
        // won the first genuinely simultaneous arbitration decision.
        bus->advance_cpu_cycles(1400U);
        std::uint32_t live_spu_chcr = 0U, live_otc_chcr = 0U, live_dicr = 0U;
        if (bus->read32(spu_chcr, live_spu_chcr) != MemoryAccess::success ||
            bus->read32(otc_chcr, live_otc_chcr) != MemoryAccess::success ||
            bus->read32(dicr, live_dicr) != MemoryAccess::success ||
            (live_spu_chcr & (1U << 24U)) != 0U ||
            (live_otc_chcr & (1U << 24U)) != 0U ||
            bus->spu_ram().read16(16U) != 0xC3D4U ||
            bus->spu_ram().read16(18U) != 0xA1B2U ||
            (live_dicr & (1U << 28U)) == 0U ||
            (live_dicr & (1U << 30U)) == 0U ||
            (live_dicr & (1U << 31U)) == 0U ||
            !bus->cpu_bus_available())
            return fail(__LINE__);

        for (std::uint32_t i = 0U; i < otc_word_count; ++i) {
            const auto address = otc_destination - i * 4U;
            const auto expected = i + 1U == otc_word_count
                ? 0x00FFFFFFU : address - 4U;
            if (bus->read32(address, word) != MemoryAccess::success ||
                word != expected)
                return fail(__LINE__);
        }
    }

    // DMA4/SPU and DMA6/OTC use independent device-side request delays.
    // The register-access cycles required to arm OTC make a fixed-cycle
    // coincidence fixture ambiguous; arbitration overlap is covered below
    // with DMA2 linked-list and DMA6/OTC, whose request boundary is observable.

    // DMA2 linked-list and DMA6 OTC become simultaneously eligible at a
    // real arbitration boundary. DMA2's first packet occupies its node setup
    // and payload grant; its inter-node CPU slot lets OTC start. The next node
    // then overlaps an active OTC chain, so both channels genuinely request
    // the shared arbiter. Run both priority orders and compare every clock to
    // an independent reset-and-replay bus.
    for (const auto dpcr_value : std::vector<std::uint32_t>{
             0x08000F00U, // DMA6 priority 0; DMA2 priority 7.
             0x0F000800U  // DMA2 priority 0; DMA6 priority 7.
         }) {
        constexpr std::uint32_t gpu_madr = DmaController::channel_base + 0x20U;
        constexpr std::uint32_t gpu_bcr = DmaController::channel_base + 0x24U;
        constexpr std::uint32_t gpu_chcr = DmaController::channel_base + 0x28U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t node_a = 0x00002000U;
        constexpr std::uint32_t node_b = 0x00002100U;
        constexpr std::uint32_t otc_destination = 0x00003000U;
        constexpr std::uint32_t otc_words = 8U;
        constexpr std::uint32_t interrupt_status = 0x1F801070U;
        constexpr std::uint32_t dicr_enable =
            (1U << 18U) | (1U << 22U) | (1U << 23U);

        const auto configure = [&](PsxBus& target, TestGpuDmaSink& target_sink) {
            target.set_gpu_dma_sink(&target_sink);
            return target.write32(node_a, (1U << 24U) | node_b) == MemoryAccess::success &&
                target.write32(node_a + 4U, 0xA2000001U) == MemoryAccess::success &&
                target.write32(node_b, (1U << 24U) | 0x00FFFFFFU) ==
                    MemoryAccess::success &&
                target.write32(node_b + 4U, 0xA2000002U) == MemoryAccess::success &&
                target.write32(dicr, dicr_enable) == MemoryAccess::success &&
                target.write32(gpu_madr, node_a) == MemoryAccess::success &&
                target.write32(gpu_bcr, 0U) == MemoryAccess::success &&
                target.write32(gpu_chcr, 0x01000401U) == MemoryAccess::success &&
                target.write32(otc_madr, otc_destination) == MemoryAccess::success &&
                target.write32(otc_bcr, otc_words) == MemoryAccess::success &&
                target.write32(otc_chcr, 0x11000000U) == MemoryAccess::success &&
                target.write32(dpcr, dpcr_value) == MemoryAccess::success;
        };

        TestGpuDmaSink live_sink{};
        auto live_bus = std::make_unique<PsxBus>();
        if (!configure(*live_bus, live_sink)) return fail(__LINE__);
        bool observed_simultaneous_priority_pick = false;
        bool completed = false;
        constexpr std::uint32_t replay_limit = 128U;
        for (std::uint32_t cycle = 1U; cycle <= replay_limit; ++cycle) {
            live_bus->advance_cpu_cycles(1U);

            TestGpuDmaSink replay_sink{};
            auto replay_bus = std::make_unique<PsxBus>();
            if (!configure(*replay_bus, replay_sink)) return fail(__LINE__);
            replay_bus->advance_cpu_cycles(cycle);

            std::uint32_t live_gpu_madr = 0U, replay_gpu_madr = 0U;
            std::uint32_t live_gpu_bcr = 0U, replay_gpu_bcr = 0U;
            std::uint32_t live_gpu_chcr = 0U, replay_gpu_chcr = 0U;
            std::uint32_t live_otc_madr = 0U, replay_otc_madr = 0U;
            std::uint32_t live_otc_bcr = 0U, replay_otc_bcr = 0U;
            std::uint32_t live_otc_chcr = 0U, replay_otc_chcr = 0U;
            std::uint32_t live_dicr = 0U, replay_dicr = 0U;
            std::uint16_t live_irq = 0U, replay_irq = 0U;
            if (live_bus->read32(gpu_madr, live_gpu_madr) != MemoryAccess::success ||
                replay_bus->read32(gpu_madr, replay_gpu_madr) != MemoryAccess::success ||
                live_bus->read32(gpu_bcr, live_gpu_bcr) != MemoryAccess::success ||
                replay_bus->read32(gpu_bcr, replay_gpu_bcr) != MemoryAccess::success ||
                live_bus->read32(gpu_chcr, live_gpu_chcr) != MemoryAccess::success ||
                replay_bus->read32(gpu_chcr, replay_gpu_chcr) != MemoryAccess::success ||
                live_bus->read32(otc_madr, live_otc_madr) != MemoryAccess::success ||
                replay_bus->read32(otc_madr, replay_otc_madr) != MemoryAccess::success ||
                live_bus->read32(otc_bcr, live_otc_bcr) != MemoryAccess::success ||
                replay_bus->read32(otc_bcr, replay_otc_bcr) != MemoryAccess::success ||
                live_bus->read32(otc_chcr, live_otc_chcr) != MemoryAccess::success ||
                replay_bus->read32(otc_chcr, replay_otc_chcr) != MemoryAccess::success ||
                live_bus->read32(dicr, live_dicr) != MemoryAccess::success ||
                replay_bus->read32(dicr, replay_dicr) != MemoryAccess::success ||
                live_bus->read16(interrupt_status, live_irq) != MemoryAccess::success ||
                replay_bus->read16(interrupt_status, replay_irq) != MemoryAccess::success ||
                live_gpu_madr != replay_gpu_madr || live_gpu_bcr != replay_gpu_bcr ||
                live_gpu_chcr != replay_gpu_chcr || live_otc_madr != replay_otc_madr ||
                live_otc_bcr != replay_otc_bcr || live_otc_chcr != replay_otc_chcr ||
                live_dicr != replay_dicr || live_irq != replay_irq ||
                live_sink.words != replay_sink.words ||
                live_bus->dma_bus_owned() != replay_bus->dma_bus_owned() ||
                live_bus->cpu_bus_available() != replay_bus->cpu_bus_available())
                return fail(__LINE__);

            for (std::uint32_t i = 0U; i < otc_words; ++i) {
                const auto address = otc_destination - i * 4U;
                std::uint32_t live_word = 0U, replay_word = 0U;
                if (live_bus->read32(address, live_word) != MemoryAccess::success ||
                    replay_bus->read32(address, replay_word) != MemoryAccess::success ||
                    live_word != replay_word)
                    return fail(__LINE__);
            }

            // DMA2 finishes node A at clock 11. Clock 12 is its documented
            // inter-node CPU slot, during which OTC receives its first word.
            // At clock 13 both requests are ready: the programmed DPCR order
            // must decide whether OTC writes word two or GPU starts node B.
            if (cycle == 12U) {
                std::uint32_t first_otc_word = 0U;
                if (live_sink.words.size() != 1U ||
                    live_sink.words[0] != 0xA2000001U ||
                    live_bus->read32(otc_destination, first_otc_word) !=
                        MemoryAccess::success ||
                    first_otc_word != otc_destination - 4U)
                    return fail(__LINE__);
            }
            if (cycle == 13U) {
                std::uint32_t second_otc_word = 0U;
                const bool otc_has_priority = ((dpcr_value >> 24U) & 0x7U) == 0U;
                if (live_bus->read32(otc_destination - 4U, second_otc_word) !=
                    MemoryAccess::success)
                    return fail(__LINE__);
                if (otc_has_priority) {
                    if (second_otc_word != otc_destination - 8U ||
                        live_bus->dma_bus_owned())
                        return fail(__LINE__);
                } else if (second_otc_word != 0U ||
                           !live_bus->dma_bus_owned()) {
                    return fail(__LINE__);
                }
                observed_simultaneous_priority_pick = true;
            }

            const auto gpu_busy = (live_gpu_chcr & (1U << 24U)) != 0U;
            const auto otc_busy = (live_otc_chcr & (1U << 24U)) != 0U;
            if (!gpu_busy && !otc_busy && live_bus->cpu_bus_available()) {
                completed = true;
                if (live_sink.words != std::vector<std::uint32_t>{
                        0xA2000001U, 0xA2000002U} ||
                    (live_dicr & (1U << 26U)) == 0U ||
                    (live_dicr & (1U << 30U)) == 0U ||
                    (live_dicr & (1U << 31U)) == 0U ||
                    (live_irq & (1U << 3U)) == 0U)
                    return fail(__LINE__);
                for (std::uint32_t i = 0U; i < otc_words; ++i) {
                    std::uint32_t value = 0U;
                    const auto address = otc_destination - i * 4U;
                    const auto expected = i + 1U == otc_words
                        ? 0x00FFFFFFU : address - 4U;
                    if (live_bus->read32(address, value) != MemoryAccess::success ||
                        value != expected)
                        return fail(__LINE__);
                }
                break;
            }
        }
        if (!observed_simultaneous_priority_pick || !completed)
            return fail(__LINE__);
    }

    // Full DMA6 OTC replay oracle: compare every startup and word-grant
    // boundary against a fresh replay, including the complete reverse chain.
    {
        constexpr std::uint32_t otc_chain_base = 0x00008000U;
        constexpr std::uint32_t word_count = 8U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t interrupt_status = 0x1F801070U;
        constexpr std::uint32_t dicr_enable = (1U << 22U) | (1U << 23U);
        const auto configure_otc = [&](PsxBus& replay_bus) {
            return replay_bus.write32(dicr, dicr_enable) == MemoryAccess::success &&
                replay_bus.write32(dpcr, 1U << 27U) == MemoryAccess::success &&
                replay_bus.write32(otc_madr, otc_chain_base + (word_count - 1U) * 4U) ==
                    MemoryAccess::success &&
                replay_bus.write32(otc_bcr, word_count) == MemoryAccess::success &&
                replay_bus.write32(otc_chcr, 0x11000000U) == MemoryAccess::success;
        };

        PsxBus live_bus{};
        if (!configure_otc(live_bus)) return fail(__LINE__);
        constexpr std::uint32_t completion_cycle = 3U + word_count;
        for (std::uint32_t cycle = 1U; cycle <= completion_cycle; ++cycle) {
            live_bus.advance_cpu_cycles(1U);
            PsxBus replay_bus{};
            if (!configure_otc(replay_bus)) return fail(__LINE__);
            replay_bus.advance_cpu_cycles(cycle);

            std::uint32_t live_madr = 0U, replay_madr = 0U;
            std::uint32_t live_bcr = 0U, replay_bcr = 0U;
            std::uint32_t live_chcr = 0U, replay_chcr = 0U;
            std::uint32_t live_dicr = 0U, replay_dicr = 0U;
            std::uint16_t live_irq = 0U, replay_irq = 0U;
            if (live_bus.read32(otc_madr, live_madr) != MemoryAccess::success ||
                replay_bus.read32(otc_madr, replay_madr) != MemoryAccess::success ||
                live_bus.read32(otc_bcr, live_bcr) != MemoryAccess::success ||
                replay_bus.read32(otc_bcr, replay_bcr) != MemoryAccess::success ||
                live_bus.read32(otc_chcr, live_chcr) != MemoryAccess::success ||
                replay_bus.read32(otc_chcr, replay_chcr) != MemoryAccess::success ||
                live_bus.read32(dicr, live_dicr) != MemoryAccess::success ||
                replay_bus.read32(dicr, replay_dicr) != MemoryAccess::success ||
                live_bus.read16(interrupt_status, live_irq) != MemoryAccess::success ||
                replay_bus.read16(interrupt_status, replay_irq) != MemoryAccess::success ||
                live_madr != replay_madr || live_bcr != replay_bcr ||
                live_chcr != replay_chcr || live_dicr != replay_dicr ||
                live_irq != replay_irq ||
                live_bus.dma_bus_owned() != replay_bus.dma_bus_owned() ||
                live_bus.cpu_bus_available() != replay_bus.cpu_bus_available())
                return fail(__LINE__);

            for (std::uint32_t i = 0U; i < word_count; ++i) {
                std::uint32_t live_word = 0U, replay_word = 0U;
                const auto address = otc_chain_base + (word_count - 1U - i) * 4U;
                if (live_bus.read32(address, live_word) != MemoryAccess::success ||
                    replay_bus.read32(address, replay_word) != MemoryAccess::success ||
                    live_word != replay_word)
                    return fail(__LINE__);
                const auto expected = cycle >= 4U + i
                    ? (i + 1U == word_count ? 0x00FFFFFFU : address - 4U)
                    : 0U;
                if (live_word != expected) return fail(__LINE__);
            }

            const auto busy = (live_chcr & (1U << 24U)) != 0U;
            if (cycle < completion_cycle &&
                (!busy || live_bus.dma_bus_owned() ||
                 live_bus.cpu_bus_available() || (live_dicr & (1U << 30U)) != 0U))
                return fail(__LINE__);
            if (cycle == completion_cycle) {
                if (busy || live_bus.dma_bus_owned() || !live_bus.cpu_bus_available() ||
                    (live_dicr & (1U << 30U)) == 0U ||
                    (live_dicr & (1U << 31U)) == 0U ||
                    (live_irq & (1U << 3U)) == 0U) {
                    std::fprintf(stderr,
                        "[DMA6 OTC replay] cycle=%u CHCR=%08X DICR=%08X IRQ=%04X owned=%u cpu=%u\\n",
                        cycle, live_chcr, live_dicr, static_cast<unsigned>(live_irq),
                        live_bus.dma_bus_owned() ? 1U : 0U,
                        live_bus.cpu_bus_available() ? 1U : 0U);
                    return fail(__LINE__);
                }
            }
        }
    }

    // MDEC rejects unsupported sync modes and clears both BUSY and
    // FORCE_START while reporting the DMA bus-error flag.
    {
        PsxBus invalid_mdec_bus{};
        TestMdecDmaEndpoint mdec;
        invalid_mdec_bus.set_mdec_dma_endpoint(&mdec);
        constexpr std::uint32_t mdec_chcr = DmaController::channel_base + 8U;
        if (invalid_mdec_bus.write32(dpcr, 0x00000008U) != MemoryAccess::success ||
            invalid_mdec_bus.write32(mdec_chcr, 0x11000401U) != MemoryAccess::success ||
            invalid_mdec_bus.read32(mdec_chcr, word) != MemoryAccess::success ||
            (word & ((1U << 24U) | (1U << 28U))) != 0U ||
            invalid_mdec_bus.read32(dicr, word) != MemoryAccess::success ||
            (word & (1U << 15U)) == 0U) return fail(__LINE__);
    }


    // Output-side DREQ starvation pauses DMA1 and DMA5 without reserving
    // the external bus; both channels resume when endpoint data appears.
    {
        PsxBus mdec_output_bus{};
        TestMdecDmaEndpoint mdec;
        constexpr std::uint32_t mdec_madr = DmaController::channel_base + 0x10U;
        constexpr std::uint32_t mdec_bcr = DmaController::channel_base + 0x14U;
        constexpr std::uint32_t mdec_chcr = DmaController::channel_base + 0x18U;
        constexpr std::uint32_t mdec_destination = 0x00007E00U;
        mdec_output_bus.set_mdec_dma_endpoint(&mdec);
        if (mdec_output_bus.write32(dpcr, 0x00000080U) != MemoryAccess::success ||
            mdec_output_bus.write32(mdec_madr, mdec_destination) != MemoryAccess::success ||
            mdec_output_bus.write32(mdec_bcr, 1U) != MemoryAccess::success ||
            mdec_output_bus.write32(mdec_chcr, 0x11000000U) != MemoryAccess::success)
            return fail(__LINE__);
        mdec_output_bus.advance_cpu_cycles(3U);
        if (!mdec_output_bus.cpu_bus_available() || !mdec.input_words.empty())
            return fail(__LINE__);
        mdec.output_words.push_back(0xC0DEC0DEU);
        mdec_output_bus.advance_cpu_cycles(1U);
        if (mdec_output_bus.read32(mdec_destination, word) != MemoryAccess::success ||
            word != 0xC0DEC0DEU ||
            mdec_output_bus.read32(mdec_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U) return fail(__LINE__);
    }
    {
        PsxBus pio_output_bus{};
        TestPioDmaEndpoint pio;
        constexpr std::uint32_t pio_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pio_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pio_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t pio_destination = 0x00007E04U;
        pio_output_bus.set_pio_dma_endpoint(&pio);
        if (pio_output_bus.write32(dpcr, 0x00800000U) != MemoryAccess::success ||
            pio_output_bus.write32(pio_madr, pio_destination) != MemoryAccess::success ||
            pio_output_bus.write32(pio_bcr, 1U) != MemoryAccess::success ||
            pio_output_bus.write32(pio_chcr, 0x11000000U) != MemoryAccess::success)
            return fail(__LINE__);
        pio_output_bus.advance_cpu_cycles(3U);
        if (!pio_output_bus.cpu_bus_available() || pio.output_index != 0U)
            return fail(__LINE__);
        pio.output_words.push_back(0xFACEB00CU);
        pio_output_bus.advance_cpu_cycles(1U);
        if (pio_output_bus.read32(pio_destination, word) != MemoryAccess::success ||
            word != 0xFACEB00CU ||
            pio_output_bus.read32(pio_chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U) return fail(__LINE__);
    }

    // DMA5 manual transfers must pause cleanly when the expansion endpoint
    // deasserts readiness, release the external bus, and resume the same
    // programmed transfer when readiness returns in either direction.
    {
        PsxBus output_pause_bus{};
        TestPioDmaEndpoint output_pause_pio{};
        constexpr std::uint32_t pause_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pause_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pause_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t pause_destination = 0x00007E20U;
        constexpr std::uint32_t first_output = 0xC5A10001U;
        constexpr std::uint32_t second_output = 0xC5A10002U;
        output_pause_bus.set_pio_dma_endpoint(&output_pause_pio);
        if (output_pause_bus.write32(pause_destination, 0xDEADC0DEU) !=
                MemoryAccess::success ||
            output_pause_bus.write32(pause_destination + 4U, 0xDEADC0DEU) !=
                MemoryAccess::success ||
            output_pause_bus.write32(DmaController::dicr_address,
                (1U << 21U) | (1U << 23U)) != MemoryAccess::success ||
            output_pause_bus.write32(DmaController::dpcr_address, 0x00800000U) !=
                MemoryAccess::success ||
            output_pause_bus.write32(pause_madr, pause_destination) !=
                MemoryAccess::success ||
            output_pause_bus.write32(pause_bcr, 2U) != MemoryAccess::success ||
            output_pause_bus.write32(pause_chcr, 0x11000000U) !=
                MemoryAccess::success)
            return fail(__LINE__);
        output_pause_bus.advance_cpu_cycles(2U);
        std::uint32_t pause_status = 0U;
        if (output_pause_pio.output_index != 0U ||
            output_pause_bus.read32(pause_chcr, pause_status) !=
                MemoryAccess::success ||
            (pause_status & (1U << 24U)) == 0U ||
            output_pause_bus.read32(pause_madr, word) != MemoryAccess::success ||
            word != pause_destination || output_pause_bus.dma_bus_owned() ||
            !output_pause_bus.cpu_bus_available())
            return fail(__LINE__);

        output_pause_pio.output_words.push_back(first_output);
        output_pause_bus.advance_cpu_cycles(1U);
        if (output_pause_pio.output_index != 1U ||
            output_pause_bus.read32(pause_destination, word) !=
                MemoryAccess::success || word != first_output ||
            output_pause_bus.read32(pause_madr, word) != MemoryAccess::success ||
            word != pause_destination + 4U ||
            output_pause_bus.read32(pause_chcr, pause_status) !=
                MemoryAccess::success ||
            (pause_status & (1U << 24U)) == 0U ||
            output_pause_bus.dma_bus_owned() ||
            !output_pause_bus.cpu_bus_available())
            return fail(__LINE__);

        output_pause_pio.output_words.push_back(second_output);
        output_pause_bus.advance_cpu_cycles(1U);
        if (output_pause_pio.output_index != 2U ||
            output_pause_bus.read32(pause_destination + 4U, word) !=
                MemoryAccess::success || word != second_output ||
            output_pause_bus.read32(pause_chcr, pause_status) !=
                MemoryAccess::success ||
            (pause_status & (1U << 24U)) != 0U ||
            output_pause_bus.read32(DmaController::dicr_address, word) !=
                MemoryAccess::success ||
            (word & (1U << 29U)) == 0U ||
            (word & (1U << 31U)) == 0U ||
            output_pause_bus.dma_bus_owned() ||
            !output_pause_bus.cpu_bus_available())
            return fail(__LINE__);
    }
    {
        PsxBus input_pause_bus{};
        TestPioDmaEndpoint input_pause_pio{};
        constexpr std::uint32_t pause_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pause_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pause_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t pause_source = 0x00007E40U;
        constexpr std::uint32_t first_input = 0xC5A20001U;
        constexpr std::uint32_t second_input = 0xC5A20002U;
        input_pause_pio.accept_input = false;
        input_pause_bus.set_pio_dma_endpoint(&input_pause_pio);
        if (input_pause_bus.write32(pause_source, first_input) !=
                MemoryAccess::success ||
            input_pause_bus.write32(pause_source + 4U, second_input) !=
                MemoryAccess::success ||
            input_pause_bus.write32(DmaController::dpcr_address, 0x00800000U) !=
                MemoryAccess::success ||
            input_pause_bus.write32(pause_madr, pause_source) !=
                MemoryAccess::success ||
            input_pause_bus.write32(pause_bcr, 2U) != MemoryAccess::success ||
            input_pause_bus.write32(pause_chcr, 0x11000001U) !=
                MemoryAccess::success)
            return fail(__LINE__);
        input_pause_bus.advance_cpu_cycles(2U);
        std::uint32_t pause_status = 0U;
        if (!input_pause_pio.input_words.empty() ||
            input_pause_bus.read32(pause_chcr, pause_status) !=
                MemoryAccess::success ||
            (pause_status & (1U << 24U)) == 0U ||
            input_pause_bus.read32(pause_madr, word) != MemoryAccess::success ||
            word != pause_source || input_pause_bus.dma_bus_owned() ||
            !input_pause_bus.cpu_bus_available())
            return fail(__LINE__);

        input_pause_pio.accept_input = true;
        input_pause_bus.advance_cpu_cycles(1U);
        if (input_pause_pio.input_words.size() != 1U ||
            input_pause_pio.input_words[0] != first_input ||
            input_pause_bus.read32(pause_madr, word) != MemoryAccess::success ||
            word != pause_source + 4U)
            return fail(__LINE__);

        input_pause_pio.accept_input = false;
        input_pause_bus.advance_cpu_cycles(2U);
        if (input_pause_pio.input_words.size() != 1U ||
            input_pause_bus.read32(pause_chcr, pause_status) !=
                MemoryAccess::success ||
            (pause_status & (1U << 24U)) == 0U ||
            input_pause_bus.dma_bus_owned() ||
            !input_pause_bus.cpu_bus_available())
            return fail(__LINE__);

        input_pause_pio.accept_input = true;
        input_pause_bus.advance_cpu_cycles(1U);
        if (input_pause_pio.input_words.size() != 2U ||
            input_pause_pio.input_words[1] != second_input ||
            input_pause_bus.read32(pause_chcr, pause_status) !=
                MemoryAccess::success ||
            (pause_status & (1U << 24U)) != 0U ||
            input_pause_bus.dma_bus_owned() ||
            !input_pause_bus.cpu_bus_available())
            return fail(__LINE__);
    }

    // Equal-priority DMA5/PIO and DMA6/OTC requests alternate at each
    // completed word boundary once both requests become ready together.
    // Keep PIO starved during OTC startup so neither channel is served before
    // the first shared arbitration pick.
    {
        PsxBus rotation_bus{};
        TestPioDmaEndpoint rotation_pio{};
        constexpr std::uint32_t pio_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pio_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pio_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t pio_destination = 0x00007F80U;
        constexpr std::uint32_t otc_destination = 0x00007FA0U;
        constexpr std::uint32_t sentinel = 0xDEADC0DEU;
        constexpr std::array<std::uint32_t, 3U> pio_payload{
            0x51000001U, 0x51000002U, 0x51000003U};
        rotation_bus.set_pio_dma_endpoint(&rotation_pio);
        if (rotation_bus.write32(dicr, (1U << 21U) | (1U << 22U) |
                                       (1U << 23U)) != MemoryAccess::success ||
            rotation_bus.write32(pio_destination, sentinel) != MemoryAccess::success ||
            rotation_bus.write32(pio_destination + 4U, sentinel) != MemoryAccess::success ||
            rotation_bus.write32(pio_destination + 8U, sentinel) != MemoryAccess::success ||
            rotation_bus.write32(otc_destination, sentinel) != MemoryAccess::success ||
            rotation_bus.write32(otc_destination + 4U, sentinel) != MemoryAccess::success ||
            rotation_bus.write32(otc_destination + 8U, sentinel) != MemoryAccess::success ||
            rotation_bus.write32(pio_madr, pio_destination) != MemoryAccess::success ||
            rotation_bus.write32(pio_bcr, 3U) != MemoryAccess::success ||
            rotation_bus.write32(pio_chcr, 0x11000000U) != MemoryAccess::success ||
            rotation_bus.write32(otc_madr, otc_destination + 8U) != MemoryAccess::success ||
            rotation_bus.write32(otc_bcr, 3U) != MemoryAccess::success ||
            rotation_bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            // Equal priority 0, both channels enabled.
            rotation_bus.write32(dpcr, 0x08800000U) != MemoryAccess::success)
            return fail(__LINE__);

        rotation_bus.advance_cpu_cycles(3U);
        std::uint32_t pio_status = 0U, otc_status = 0U;
        if (rotation_pio.output_index != 0U ||
            rotation_bus.read32(pio_chcr, pio_status) != MemoryAccess::success ||
            (pio_status & (1U << 24U)) == 0U ||
            rotation_bus.read32(otc_chcr, otc_status) != MemoryAccess::success ||
            (otc_status & (1U << 24U)) == 0U)
            return fail(__LINE__);

        rotation_pio.output_words.assign(pio_payload.begin(), pio_payload.end());
        // Expected grants after readiness returns: OTC, PIO, OTC, PIO, OTC, PIO.
        for (std::uint32_t grant = 0U; grant < 6U; ++grant) {
            rotation_bus.advance_cpu_cycles(1U);
            const auto otc_words = (grant + 2U) / 2U;
            const auto pio_words = (grant + 1U) / 2U;
            for (std::uint32_t i = 0U; i < 3U; ++i) {
                std::uint32_t pio_word = 0U, otc_word = 0U;
                if (rotation_bus.read32(pio_destination + i * 4U, pio_word) !=
                        MemoryAccess::success ||
                    rotation_bus.read32(otc_destination + i * 4U, otc_word) !=
                        MemoryAccess::success)
                    return fail(__LINE__);
                const auto expected_pio = i < pio_words
                    ? pio_payload[i] : sentinel;
                const auto expected_otc = i >= 3U - otc_words
                    ? (i == 0U ? 0x00FFFFFFU
                       : otc_destination + (i - 1U) * 4U)
                    : sentinel;
                if (pio_word != expected_pio || otc_word != expected_otc)
                    return fail(__LINE__);
            }
            if (rotation_bus.read32(pio_madr, word) != MemoryAccess::success ||
                word != pio_destination + pio_words * 4U ||
                rotation_bus.read32(otc_madr, word) != MemoryAccess::success ||
                word != otc_destination + 8U ||
                rotation_bus.read32(pio_chcr, pio_status) != MemoryAccess::success ||
                rotation_bus.read32(otc_chcr, otc_status) != MemoryAccess::success ||
                (((pio_status & (1U << 24U)) == 0U) != (pio_words == 3U)) ||
                (((otc_status & (1U << 24U)) == 0U) != (otc_words == 3U)))
                return fail(__LINE__);
        }
        std::uint16_t rotation_irq = 0U;
        if (rotation_bus.read32(dicr, word) != MemoryAccess::success ||
            (word & (1U << 29U)) == 0U || (word & (1U << 30U)) == 0U ||
            (word & (1U << 31U)) == 0U ||
            rotation_bus.read16(0x1F801070U, rotation_irq) != MemoryAccess::success ||
            (rotation_irq & (1U << 3U)) == 0U ||
            rotation_bus.dma_bus_owned() || !rotation_bus.cpu_bus_available())
            return fail(__LINE__);
    }

    // A PIO endpoint that is not ready must not block a lower-priority
    // ready OTC request. Once PIO readiness returns, its pending transfer
    // must re-enter arbitration and complete from the unchanged MADR.
    {
        PsxBus paused_contention_bus{};
        TestPioDmaEndpoint paused_contention_pio{};
        constexpr std::uint32_t pio_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pio_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pio_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t pio_destination = 0x00007E80U;
        constexpr std::uint32_t otc_destination = 0x00007EA0U;
        constexpr std::uint32_t pio_payload = 0xC5A30001U;
        paused_contention_bus.set_pio_dma_endpoint(&paused_contention_pio);
        if (paused_contention_bus.write32(dicr, (1U << 21U) | (1U << 22U) |
                                                   (1U << 23U)) !=
                MemoryAccess::success ||
            paused_contention_bus.write32(pio_destination, 0xDEADC0DEU) !=
                MemoryAccess::success ||
            paused_contention_bus.write32(otc_destination, 0x12345678U) !=
                MemoryAccess::success ||
            paused_contention_bus.write32(pio_madr, pio_destination) !=
                MemoryAccess::success ||
            paused_contention_bus.write32(pio_bcr, 1U) != MemoryAccess::success ||
            paused_contention_bus.write32(pio_chcr, 0x11000000U) !=
                MemoryAccess::success ||
            paused_contention_bus.write32(otc_madr, otc_destination) !=
                MemoryAccess::success ||
            paused_contention_bus.write32(otc_bcr, 1U) != MemoryAccess::success ||
            paused_contention_bus.write32(otc_chcr, 0x11000000U) !=
                MemoryAccess::success ||
            // DMA5 priority 0; DMA6 priority 7. Both are enabled.
            paused_contention_bus.write32(dpcr, 0x0F800000U) !=
                MemoryAccess::success)
            return fail(__LINE__);

        std::uint32_t pio_status = 0U;
        std::uint32_t otc_status = 0U;
        std::uint16_t contention_irq = 0U;
        for (std::uint32_t cycle = 1U; cycle <= 3U; ++cycle) {
            paused_contention_bus.advance_cpu_cycles(1U);
            if (paused_contention_bus.read32(pio_chcr, pio_status) !=
                    MemoryAccess::success ||
                (pio_status & (1U << 24U)) == 0U ||
                paused_contention_bus.read32(pio_madr, word) !=
                    MemoryAccess::success || word != pio_destination ||
                paused_contention_bus.read32(otc_chcr, otc_status) !=
                    MemoryAccess::success ||
                (otc_status & (1U << 24U)) == 0U ||
                paused_contention_bus.read32(dicr, word) != MemoryAccess::success ||
                (word & ((1U << 29U) | (1U << 30U))) != 0U ||
                paused_contention_bus.read16(0x1F801070U, contention_irq) !=
                    MemoryAccess::success ||
                (contention_irq & (1U << 3U)) != 0U)
                return fail(__LINE__);
        }
        // The three-clock OTC startup window has elapsed. The fourth clock
        // grants the ready lower-priority OTC request despite stalled PIO.
        paused_contention_bus.advance_cpu_cycles(1U);
        if (paused_contention_bus.read32(pio_chcr, pio_status) !=
                MemoryAccess::success ||
            (pio_status & (1U << 24U)) == 0U ||
            paused_contention_bus.read32(pio_madr, word) !=
                MemoryAccess::success || word != pio_destination ||
            paused_contention_bus.read32(otc_chcr, otc_status) !=
                MemoryAccess::success ||
            (otc_status & (1U << 24U)) != 0U ||
            paused_contention_bus.read32(pio_destination, word) !=
                MemoryAccess::success || word != 0xDEADC0DEU ||
            paused_contention_bus.read32(otc_destination, word) !=
                MemoryAccess::success || word != 0x00FFFFFFU ||
            paused_contention_bus.read32(dicr, word) != MemoryAccess::success ||
            (word & (1U << 29U)) != 0U || (word & (1U << 30U)) == 0U ||
            (word & (1U << 31U)) == 0U ||
            paused_contention_bus.read16(0x1F801070U, contention_irq) !=
                MemoryAccess::success ||
            (contention_irq & (1U << 3U)) == 0U ||
            paused_contention_bus.dma_bus_owned() ||
            !paused_contention_bus.cpu_bus_available())
            return fail(__LINE__);

        paused_contention_pio.output_words.push_back(pio_payload);
        paused_contention_bus.advance_cpu_cycles(1U);
        if (paused_contention_bus.read32(pio_destination, word) !=
                MemoryAccess::success || word != pio_payload ||
            paused_contention_bus.read32(pio_madr, word) !=
                MemoryAccess::success || word != pio_destination + 4U ||
            paused_contention_bus.read32(pio_chcr, pio_status) !=
                MemoryAccess::success ||
            (pio_status & (1U << 24U)) != 0U ||
            paused_contention_bus.read32(dicr, word) != MemoryAccess::success ||
            (word & (1U << 29U)) == 0U || (word & (1U << 30U)) == 0U ||
            (word & (1U << 31U)) == 0U ||
            paused_contention_bus.dma_bus_owned() ||
            !paused_contention_bus.cpu_bus_available())
            return fail(__LINE__);
    }

    // DMA1 request mode: DREQ1 may deassert after a block starts while
    // the remaining FIFO words stay readable. Finish that programmed block,
    // then wait for a fresh request before starting the next one.
    {
        PsxBus request_bus{};
        TestMdecDmaEndpoint request_mdec{};
        constexpr std::uint32_t request_madr = DmaController::channel_base + 0x10U;
        constexpr std::uint32_t request_bcr = DmaController::channel_base + 0x14U;
        constexpr std::uint32_t request_chcr = DmaController::channel_base + 0x18U;
        constexpr std::uint32_t request_destination = 0x00009000U;
        constexpr std::uint32_t request_dicr = DmaController::dicr_address;
        request_mdec.output_words = {
            0xA1000001U, 0xA2000002U, 0xA3000003U, 0xA4000004U
        };
        request_bus.set_mdec_dma_endpoint(&request_mdec);
        if (request_bus.write32(request_dicr, (1U << 17U) | (1U << 23U)) !=
                MemoryAccess::success ||
            request_bus.write32(DmaController::dpcr_address, 0x80U) !=
                MemoryAccess::success ||
            request_bus.write32(request_madr, request_destination) !=
                MemoryAccess::success ||
            request_bus.write32(request_bcr, 0x00020002U) !=
                MemoryAccess::success ||
            request_bus.write32(request_chcr, 0x01000200U) !=
                MemoryAccess::success)
            return fail(__LINE__);

        request_bus.advance_cpu_cycles(2U);
        std::uint32_t request_chcr_value = 0U;
        if (request_mdec.output_index != 2U || request_mdec.output_request ||
            request_bus.read32(request_destination, word) != MemoryAccess::success ||
            word != 0xA1000001U ||
            request_bus.read32(request_destination + 4U, word) != MemoryAccess::success ||
            word != 0xA2000002U ||
            request_bus.read32(request_chcr, request_chcr_value) !=
                MemoryAccess::success ||
            (request_chcr_value & (1U << 24U)) == 0U ||
            request_bus.dma_bus_owned() || !request_bus.cpu_bus_available())
            return fail(__LINE__);

        // The second programmed block cannot start on FIFO non-empty alone.
        request_bus.advance_cpu_cycles(4U);
        if (request_mdec.output_index != 2U) return fail(__LINE__);

        request_mdec.output_request = true;
        request_bus.advance_cpu_cycles(2U);
        if (request_mdec.output_index != 4U ||
            request_bus.read32(request_destination + 8U, word) !=
                MemoryAccess::success || word != 0xA3000003U ||
            request_bus.read32(request_destination + 12U, word) !=
                MemoryAccess::success || word != 0xA4000004U ||
            request_bus.read32(request_chcr, request_chcr_value) !=
                MemoryAccess::success ||
            (request_chcr_value & (1U << 24U)) != 0U ||
            request_bus.read32(request_dicr, word) != MemoryAccess::success ||
            (word & (1U << 25U)) == 0U || (word & (1U << 31U)) == 0U)
            return fail(__LINE__);
        std::uint16_t request_irq = 0U;
        if (request_bus.read16(0x1F801070U, request_irq) != MemoryAccess::success ||
            (request_irq & (1U << 3U)) == 0U ||
            request_bus.dma_bus_owned() || !request_bus.cpu_bus_available())
            return fail(__LINE__);
    }

    // An active DMA1 request block also survives temporary FIFO starvation:
    // DREQ1 stays low, but the remaining words of the same block resume when
    // the producer refills the FIFO.
    {
        PsxBus fifo_pause_bus{};
        TestMdecDmaEndpoint fifo_pause_mdec{};
        constexpr std::uint32_t pause_madr = DmaController::channel_base + 0x10U;
        constexpr std::uint32_t pause_bcr = DmaController::channel_base + 0x14U;
        constexpr std::uint32_t pause_chcr = DmaController::channel_base + 0x18U;
        constexpr std::uint32_t pause_destination = 0x00009400U;
        fifo_pause_mdec.output_words = {0xB1000001U, 0xB2000002U};
        fifo_pause_bus.set_mdec_dma_endpoint(&fifo_pause_mdec);
        if (fifo_pause_bus.write32(DmaController::dpcr_address, 0x80U) !=
                MemoryAccess::success ||
            fifo_pause_bus.write32(pause_madr, pause_destination) !=
                MemoryAccess::success ||
            fifo_pause_bus.write32(pause_bcr, 0x00010004U) !=
                MemoryAccess::success ||
            fifo_pause_bus.write32(pause_chcr, 0x01000200U) !=
                MemoryAccess::success)
            return fail(__LINE__);
        fifo_pause_bus.advance_cpu_cycles(2U);
        std::uint32_t pause_status = 0U;
        if (fifo_pause_mdec.output_index != 2U ||
            fifo_pause_mdec.output_request ||
            fifo_pause_bus.read32(pause_chcr, pause_status) !=
                MemoryAccess::success ||
            (pause_status & (1U << 24U)) == 0U ||
            fifo_pause_bus.dma_bus_owned() || !fifo_pause_bus.cpu_bus_available())
            return fail(__LINE__);
        fifo_pause_mdec.output_words.push_back(0xB3000003U);
        fifo_pause_mdec.output_words.push_back(0xB4000004U);
        fifo_pause_bus.advance_cpu_cycles(2U);
        if (fifo_pause_mdec.output_index != 4U ||
            fifo_pause_bus.read32(pause_destination, word) != MemoryAccess::success ||
            word != 0xB1000001U ||
            fifo_pause_bus.read32(pause_destination + 4U, word) !=
                MemoryAccess::success || word != 0xB2000002U ||
            fifo_pause_bus.read32(pause_destination + 8U, word) !=
                MemoryAccess::success || word != 0xB3000003U ||
            fifo_pause_bus.read32(pause_destination + 12U, word) !=
                MemoryAccess::success || word != 0xB4000004U ||
            fifo_pause_bus.read32(pause_chcr, pause_status) !=
                MemoryAccess::success ||
            (pause_status & (1U << 24U)) != 0U ||
            fifo_pause_bus.dma_bus_owned() || !fifo_pause_bus.cpu_bus_available())
            return fail(__LINE__);
    }

    // DMA5/PIO output-to-RAM receives a per-cycle replay oracle in both
    // address directions. This complements the existing RAM-to-PIO contention
    // replay and checks the endpoint read cursor, destination memory, channel
    // registers, IRQ state, and bus grant at every transfer boundary.
    {
        constexpr std::uint32_t pio_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pio_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pio_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t interrupt_status = 0x1F801070U;
        constexpr std::uint32_t pio_destination = 0x00007F00U;
        constexpr std::uint32_t sentinel = 0xDEADC0DEU;
        constexpr std::array<std::uint32_t, 3U> payload{
            0x13579BDFU, 0x2468ACE0U, 0xA55A3CC3U};
        const auto configure = [&](PsxBus& replay_bus,
                                   TestPioDmaEndpoint& replay_pio,
                                   const bool decrement) {
            replay_pio.output_words.assign(payload.begin(), payload.end());
            replay_bus.set_pio_dma_endpoint(&replay_pio);
            for (std::uint32_t i = 0U; i < payload.size(); ++i) {
                if (replay_bus.write32(pio_destination + i * 4U, sentinel) !=
                    MemoryAccess::success) return false;
            }
            return replay_bus.write32(dicr, (1U << 21U) | (1U << 23U)) ==
                    MemoryAccess::success &&
                replay_bus.write32(pio_madr, decrement
                    ? pio_destination + 8U : pio_destination) == MemoryAccess::success &&
                replay_bus.write32(pio_bcr, 3U) == MemoryAccess::success &&
                replay_bus.write32(pio_chcr, decrement
                    ? 0x11000002U : 0x11000000U) == MemoryAccess::success &&
                replay_bus.write32(dpcr, 0x00800000U) == MemoryAccess::success;
        };

        for (const bool decrement : {false, true}) {
            PsxBus live_bus{};
            TestPioDmaEndpoint live_pio{};
            if (!configure(live_bus, live_pio, decrement)) return fail(__LINE__);

            for (std::uint32_t cycle = 1U; cycle <= payload.size(); ++cycle) {
                live_bus.advance_cpu_cycles(1U);

                PsxBus replay_bus{};
                TestPioDmaEndpoint replay_pio{};
                if (!configure(replay_bus, replay_pio, decrement))
                    return fail(__LINE__);
                replay_bus.advance_cpu_cycles(cycle);

                std::uint32_t live_madr = 0U, replay_madr = 0U;
                std::uint32_t live_bcr = 0U, replay_bcr = 0U;
                std::uint32_t live_chcr = 0U, replay_chcr = 0U;
                std::uint32_t live_dicr = 0U, replay_dicr = 0U;
                std::uint16_t live_irq = 0U, replay_irq = 0U;
                if (live_bus.read32(pio_madr, live_madr) != MemoryAccess::success ||
                    replay_bus.read32(pio_madr, replay_madr) != MemoryAccess::success ||
                    live_bus.read32(pio_bcr, live_bcr) != MemoryAccess::success ||
                    replay_bus.read32(pio_bcr, replay_bcr) != MemoryAccess::success ||
                    live_bus.read32(pio_chcr, live_chcr) != MemoryAccess::success ||
                    replay_bus.read32(pio_chcr, replay_chcr) != MemoryAccess::success ||
                    live_bus.read32(dicr, live_dicr) != MemoryAccess::success ||
                    replay_bus.read32(dicr, replay_dicr) != MemoryAccess::success ||
                    live_bus.read16(interrupt_status, live_irq) != MemoryAccess::success ||
                    replay_bus.read16(interrupt_status, replay_irq) != MemoryAccess::success ||
                    live_madr != replay_madr || live_bcr != replay_bcr ||
                    live_chcr != replay_chcr || live_dicr != replay_dicr ||
                    live_irq != replay_irq ||
                    live_pio.output_index != cycle ||
                    replay_pio.output_index != cycle ||
                    live_bus.dma_bus_owned() != replay_bus.dma_bus_owned() ||
                    live_bus.cpu_bus_available() != replay_bus.cpu_bus_available())
                    return fail(__LINE__);

                for (std::uint32_t i = 0U; i < payload.size(); ++i) {
                    const auto address = pio_destination + i * 4U;
                    std::uint32_t live_word = 0U, replay_word = 0U;
                    if (live_bus.read32(address, live_word) != MemoryAccess::success ||
                        replay_bus.read32(address, replay_word) != MemoryAccess::success ||
                        live_word != replay_word)
                        return fail(__LINE__);
                    const auto transferred_index = decrement
                        ? (2U - i) : i;
                    const auto transferred = decrement
                        ? i >= (3U - cycle) : i < cycle;
                    const auto expected = transferred
                        ? payload[transferred_index] : sentinel;
                    if (live_word != expected) return fail(__LINE__);
                }

                if (cycle < payload.size() &&
                    (live_chcr & (1U << 24U)) == 0U)
                    return fail(__LINE__);
                if (cycle == payload.size() &&
                    ((live_chcr & (1U << 24U)) != 0U ||
                     live_bus.dma_bus_owned() || !live_bus.cpu_bus_available() ||
                     (live_dicr & (1U << 29U)) == 0U ||
                     (live_dicr & (1U << 31U)) == 0U ||
                     (live_irq & (1U << 3U)) == 0U))
                    return fail(__LINE__);
            }
        }
    }

    // Reset during an active OTC transfer must release DMA bus ownership,
    // clear the DMA request/interrupt state, and restore channel registers.
    {
        PsxBus reset_bus{};
        constexpr std::uint32_t reset_destination = 0x00006000U;
        constexpr std::uint32_t dma_irq = 1U << 3U;
        if (reset_bus.write32(madr, reset_destination) != MemoryAccess::success ||
            reset_bus.write32(bcr, 0x1000U) != MemoryAccess::success ||
            reset_bus.write32(chcr, 0x11000000U) != MemoryAccess::success)
            return fail(__LINE__);
        // Arm OTC while DMA6 is disabled, then enable it. This matches the
        // established startup sequence and leaves the transfer in progress
        // after its first granted word.
        if (reset_bus.write32(dpcr, 0x08000000U) != MemoryAccess::success)
            return fail(__LINE__);
        reset_bus.advance_cpu_cycles(4U);
        // OTC releases the arbiter owner at every word boundary, so the
        // stable observable is CPU bus denial while CHCR remains busy.
        const auto reset_cpu_available = reset_bus.cpu_bus_available();
        if (reset_cpu_available ||
            reset_bus.read32(chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) == 0U)
            return fail(__LINE__);

        reset_bus.interrupts().write_mask(dma_irq);
        reset_bus.interrupts().request(dma_irq);
        if (!reset_bus.interrupts().pending()) return fail(__LINE__);
        reset_bus.reset_devices();

        std::uint16_t irq_status = 0xFFFFU;
        std::uint16_t irq_mask = 0xFFFFU;
        if (reset_bus.dma_bus_owned() || !reset_bus.cpu_bus_available() ||
            reset_bus.interrupts().pending() ||
            reset_bus.read16(0x1F801070U, irq_status) != MemoryAccess::success ||
            irq_status != 0U ||
            reset_bus.read16(0x1F801074U, irq_mask) != MemoryAccess::success ||
            irq_mask != 0U ||
            reset_bus.read32(chcr, word) != MemoryAccess::success ||
            (word & (1U << 24U)) != 0U ||
            reset_bus.read32(dicr, word) != MemoryAccess::success || word != 0U)
            return fail(__LINE__);
    }

    // DICR bit 2 requests an interrupt after each completed GPU linked-list
    // node, not only after the terminal node. The default-mode behavior above
    // remains covered by the preceding two-node fixture.
    {
        TestGpuDmaSink slice_sink{};
        PsxBus slice_bus{&slice_sink};
        constexpr std::uint32_t slice_node_a = 0x00003000U;
        constexpr std::uint32_t slice_node_b = 0x00003100U;
        constexpr std::uint32_t slice_dicr =
            (1U << 2U) | (1U << 18U) | (1U << 23U);
        if (slice_bus.write32(slice_node_a,
                (2U << 24U) | slice_node_b) != MemoryAccess::success ||
            slice_bus.write32(slice_node_a + 4U, 0xA1000001U) !=
                MemoryAccess::success ||
            slice_bus.write32(slice_node_a + 8U, 0xA1000002U) !=
                MemoryAccess::success ||
            slice_bus.write32(slice_node_b,
                (1U << 24U) | 0x00FFFFFFU) != MemoryAccess::success ||
            slice_bus.write32(slice_node_b + 4U, 0xA1000003U) !=
                MemoryAccess::success ||
            slice_bus.write32(dicr, slice_dicr) != MemoryAccess::success ||
            slice_bus.write32(gpu_madr, slice_node_a) != MemoryAccess::success ||
            slice_bus.write32(gpu_bcr, 0U) != MemoryAccess::success ||
            slice_bus.write32(dpcr, 1U << 11U) != MemoryAccess::success ||
            slice_bus.write32(gpu_chcr, 0x01000401U) != MemoryAccess::success)
            return fail(__LINE__);

        // Node A: ten setup clocks and two payload grants.
        slice_bus.advance_cpu_cycles(12U);
        std::uint32_t slice_dicr_value = 0U;
        std::uint32_t slice_chcr_value = 0U;
        std::uint16_t slice_irq_status = 0U;
        if (slice_bus.read32(dicr, slice_dicr_value) != MemoryAccess::success ||
            slice_bus.read32(gpu_chcr, slice_chcr_value) != MemoryAccess::success ||
            slice_bus.read16(0x1F801070U, slice_irq_status) !=
                MemoryAccess::success ||
            (slice_dicr_value & (1U << 26U)) == 0U ||
            (slice_dicr_value & (1U << 31U)) == 0U ||
            (slice_irq_status & (1U << 3U)) == 0U ||
            (slice_chcr_value & (1U << 24U)) == 0U ||
            slice_sink.words.size() != 2U ||
            slice_sink.words[0] != 0xA1000001U ||
            slice_sink.words[1] != 0xA1000002U)
            return fail(__LINE__);

        // The second node completes the list; its flag remains latched.
        slice_bus.advance_cpu_cycles(12U);
        if (slice_bus.read32(dicr, slice_dicr_value) != MemoryAccess::success ||
            slice_bus.read32(gpu_chcr, slice_chcr_value) != MemoryAccess::success ||
            (slice_dicr_value & (1U << 26U)) == 0U ||
            (slice_chcr_value & (1U << 24U)) != 0U ||
            slice_sink.words.size() != 3U ||
            slice_sink.words[2] != 0xA1000003U)
            return fail(__LINE__);
    }

    // Runtime DPCR rewrites during an active GPU linked-list transfer take
    // effect at the next node boundary, not in the middle of the current node.
    {
        TestGpuDmaSink dynamic_gpu_sink{};
        TestPioDmaEndpoint dynamic_gpu_pio{};
        auto dynamic_gpu_bus = std::make_unique<PsxBus>(&dynamic_gpu_sink);
        constexpr std::uint32_t node_a = 0x00003400U;
        constexpr std::uint32_t node_b = 0x00003500U;
        constexpr std::uint32_t pio_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pio_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pio_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t pio_destination = 0x00003600U;
        constexpr std::uint32_t first_gpu_word = 0xA2000001U;
        constexpr std::uint32_t second_gpu_word = 0xA2000002U;
        constexpr std::uint32_t pio_word = 0x5A5AA5A5U;
        dynamic_gpu_pio.output_words = {pio_word};
        dynamic_gpu_bus->set_pio_dma_endpoint(&dynamic_gpu_pio);
        if (dynamic_gpu_bus->write32(node_a,
                (1U << 24U) | node_b) != MemoryAccess::success ||
            dynamic_gpu_bus->write32(node_a + 4U, first_gpu_word) !=
                MemoryAccess::success ||
            dynamic_gpu_bus->write32(node_b,
                (1U << 24U) | 0x00FFFFFFU) != MemoryAccess::success ||
            dynamic_gpu_bus->write32(node_b + 4U, second_gpu_word) !=
                MemoryAccess::success ||
            dynamic_gpu_bus->write32(pio_madr, pio_destination) !=
                MemoryAccess::success ||
            dynamic_gpu_bus->write32(pio_bcr, 1U) != MemoryAccess::success ||
            dynamic_gpu_bus->write32(pio_chcr, 0x11000000U) !=
                MemoryAccess::success ||
            // GPU2 priority 0; PIO5 priority 7.
            dynamic_gpu_bus->write32(dpcr, 0x00F00800U) !=
                MemoryAccess::success ||
            dynamic_gpu_bus->write32(gpu_madr, node_a) != MemoryAccess::success ||
            dynamic_gpu_bus->write32(gpu_bcr, 0U) != MemoryAccess::success ||
            dynamic_gpu_bus->write32(gpu_chcr, 0x01000401U) !=
                MemoryAccess::success)
            return fail(__LINE__);

        // GPU owns the bus through node A's ten setup clocks and payload.
        // A pending PIO request must not split an in-progress linked-list node.
        dynamic_gpu_bus->advance_cpu_cycles(11U);
        std::uint32_t gpu_status = 0U;
        std::uint32_t pio_status = 0U;
        if (dynamic_gpu_sink.words.size() != 1U ||
            dynamic_gpu_sink.words[0] != first_gpu_word ||
            dynamic_gpu_pio.output_index != 0U ||
            dynamic_gpu_bus->read32(gpu_chcr, gpu_status) !=
                MemoryAccess::success ||
            (gpu_status & (1U << 24U)) == 0U)
            return fail(__LINE__);

        // At the node boundary, PIO becomes highest priority and takes the
        // available grant during GPU's one-clock inter-node CPU window.
        if (dynamic_gpu_bus->write32(dpcr, 0x00800F00U) !=
                MemoryAccess::success)
            return fail(__LINE__);
        dynamic_gpu_bus->advance_cpu_cycles(1U);
        if (dynamic_gpu_pio.output_index != 1U ||
            dynamic_gpu_bus->read32(pio_destination, word) !=
                MemoryAccess::success || word != pio_word ||
            dynamic_gpu_bus->read32(pio_chcr, pio_status) !=
                MemoryAccess::success ||
            (pio_status & (1U << 24U)) != 0U ||
            dynamic_gpu_sink.words.size() != 1U)
            return fail(__LINE__);

        // Restore GPU priority. Node B must then complete and terminate DMA2.
        if (dynamic_gpu_bus->write32(dpcr, 0x00F00800U) !=
                MemoryAccess::success)
            return fail(__LINE__);
        dynamic_gpu_bus->advance_cpu_cycles(12U);
        if (dynamic_gpu_sink.words.size() != 2U ||
            dynamic_gpu_sink.words[1] != second_gpu_word ||
            dynamic_gpu_bus->read32(gpu_chcr, gpu_status) !=
                MemoryAccess::success ||
            (gpu_status & (1U << 24U)) != 0U ||
            dynamic_gpu_bus->dma_bus_owned() ||
            !dynamic_gpu_bus->cpu_bus_available())
            return fail(__LINE__);
    }

    // MDEC0 re-arbitrates after each transferred word. A live DPCR rewrite
    // can therefore let PIO5 take the next word boundary, then return the bus
    // to MDEC0 when software reverses the priorities.
    {
        TestMdecDmaEndpoint dynamic_mdec{};
        TestPioDmaEndpoint dynamic_mdec_pio{};
        auto dynamic_mdec_bus = std::make_unique<PsxBus>();
        constexpr std::uint32_t mdec_madr = DmaController::channel_base;
        constexpr std::uint32_t mdec_bcr = DmaController::channel_base + 4U;
        constexpr std::uint32_t mdec_chcr = DmaController::channel_base + 8U;
        constexpr std::uint32_t pio_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pio_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pio_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t mdec_source = 0x00003700U;
        constexpr std::uint32_t pio_destination = 0x00003800U;
        constexpr std::uint32_t first_mdec_word = 0x1234ABCDU;
        constexpr std::uint32_t second_mdec_word = 0x5678EF01U;
        constexpr std::uint32_t pio_word = 0xC001D00DU;
        dynamic_mdec.output_words.clear();
        dynamic_mdec_pio.output_words = {pio_word};
        dynamic_mdec_bus->set_mdec_dma_endpoint(&dynamic_mdec);
        dynamic_mdec_bus->set_pio_dma_endpoint(&dynamic_mdec_pio);
        if (dynamic_mdec_bus->write32(mdec_source, first_mdec_word) !=
                MemoryAccess::success ||
            dynamic_mdec_bus->write32(mdec_source + 4U, second_mdec_word) !=
                MemoryAccess::success ||
            dynamic_mdec_bus->write32(mdec_madr, mdec_source) !=
                MemoryAccess::success ||
            dynamic_mdec_bus->write32(mdec_bcr, 2U) != MemoryAccess::success ||
            dynamic_mdec_bus->write32(mdec_chcr, 0x11000001U) !=
                MemoryAccess::success ||
            dynamic_mdec_bus->write32(pio_madr, pio_destination) !=
                MemoryAccess::success ||
            dynamic_mdec_bus->write32(pio_bcr, 1U) != MemoryAccess::success ||
            dynamic_mdec_bus->write32(pio_chcr, 0x11000000U) !=
                MemoryAccess::success ||
            // MDEC0 priority 0; PIO5 priority 7.
            dynamic_mdec_bus->write32(dpcr, 0x00F00008U) !=
                MemoryAccess::success)
            return fail(__LINE__);

        dynamic_mdec_bus->advance_cpu_cycles(1U);
        if (dynamic_mdec.input_words.size() != 1U ||
            dynamic_mdec.input_words[0] != first_mdec_word)
            return fail(__LINE__);

        // PIO5 becomes highest priority and receives the next word grant.
        if (dynamic_mdec_bus->write32(dpcr, 0x0080000FU) !=
                MemoryAccess::success)
            return fail(__LINE__);
        dynamic_mdec_bus->advance_cpu_cycles(1U);
        std::uint32_t mdec_status = 0U;
        std::uint32_t pio_status = 0U;
        if (dynamic_mdec_pio.output_index != 1U ||
            dynamic_mdec_bus->read32(pio_destination, word) !=
                MemoryAccess::success || word != pio_word ||
            dynamic_mdec.input_words.size() != 1U ||
            dynamic_mdec_bus->read32(mdec_chcr, mdec_status) !=
                MemoryAccess::success ||
            (mdec_status & (1U << 24U)) == 0U ||
            dynamic_mdec_bus->read32(pio_chcr, pio_status) !=
                MemoryAccess::success ||
            (pio_status & (1U << 24U)) != 0U)
            return fail(__LINE__);

        // MDEC0 wins the following word boundary after priorities reverse.
        if (dynamic_mdec_bus->write32(dpcr, 0x00F00008U) !=
                MemoryAccess::success)
            return fail(__LINE__);
        dynamic_mdec_bus->advance_cpu_cycles(1U);
        if (dynamic_mdec.input_words.size() != 2U ||
            dynamic_mdec.input_words[1] != second_mdec_word ||
            dynamic_mdec_bus->read32(mdec_chcr, mdec_status) !=
                MemoryAccess::success ||
            (mdec_status & (1U << 24U)) != 0U ||
            dynamic_mdec_bus->dma_bus_owned() ||
            !dynamic_mdec_bus->cpu_bus_available())
            return fail(__LINE__);
    }

    bus.reset_devices();
    if (bus.read32(dpcr, word) != MemoryAccess::success ||
        word != 0x07654321U) return fail(__LINE__);
    return bus.read32(dicr, word) == MemoryAccess::success && word == 0U;
}
