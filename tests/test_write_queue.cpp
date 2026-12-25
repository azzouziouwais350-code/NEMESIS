#include <nemesis/mips/write_queue.hpp>
#include <nemesis/mips/cpu_write_flush_timing.hpp>
#include <nemesis/mips/cpu_write_flush_progress.hpp>
#include <nemesis/mips/cpu_write_flush_cycle_driver.hpp>
#include <nemesis/mips/cpu_shared_clock_scheduler.hpp>
#include <nemesis/mips/cpu_write_buffer.hpp>
#include <nemesis/mips/psx_bus.hpp>
#include <nemesis/mips/cpu_state.hpp>

#include <cstdint>

auto test_write_queue() -> bool {
    using nemesis::mips::CpuWriteQueue;
    using nemesis::mips::CpuWriteQueueEntry;

    CpuWriteQueue queue{};
    if (!queue.empty() || queue.full() || queue.size() != 0U ||
        queue.front() != nullptr) return false;

    // Entry identities belong to logical FIFO writes, not ring-buffer slots.
    // They survive pop/refill and clear, so a resumed store cannot confuse a
    // newly reused slot with the entry it originally published.
    CpuWriteQueue identity_queue{};
    std::uint64_t first_id = 0U;
    std::uint64_t second_id = 0U;
    std::uint64_t third_id = 0U;
    if (!identity_queue.enqueue_with_id(0x1000U, 1U, 0x0FU, first_id) ||
        !identity_queue.enqueue_with_id(0x1004U, 2U, 0x0FU, second_id) ||
        first_id == 0U || second_id == 0U || first_id == second_id ||
        identity_queue.front() == nullptr ||
        identity_queue.front()->entry_id != first_id)
        return false;
    CpuWriteQueueEntry identity_entry{};
    if (!identity_queue.pop(identity_entry) ||
        identity_entry.entry_id != first_id ||
        !identity_queue.enqueue_with_id(0x1008U, 3U, 0x0FU, third_id) ||
        third_id == 0U || third_id == first_id || third_id == second_id ||
        !identity_queue.pop(identity_entry) ||
        identity_entry.entry_id != second_id ||
        !identity_queue.pop(identity_entry) ||
        identity_entry.entry_id != third_id)
        return false;
    identity_queue.clear();
    std::uint64_t after_clear_id = 0U;
    if (!identity_queue.enqueue_with_id(
            0x1000U, 4U, 0x0FU, after_clear_id) ||
        after_clear_id == first_id || after_clear_id == second_id ||
        after_clear_id == third_id ||
        identity_queue.front()->entry_id != after_clear_id)
        return false;

    if (!queue.enqueue(0x00001001U, 0x11223344U) ||
        !queue.enqueue(0x00001008U, 0x55667788U, 0x03U) ||
        !queue.enqueue(0x00001400U, 0xAABBCCDDU) ||
        !queue.enqueue(0x00001404U, 0x10203040U) ||
        !queue.full() || queue.size() != CpuWriteQueue::capacity) return false;

    if (queue.enqueue(0x00001408U, 0xFFFFFFFFU) ||
        queue.entries_through(0x00001001U) != 1U ||
        queue.entries_through(0x00001009U) != 2U ||
        queue.entries_through(0x00002000U) != 0U) return false;

    CpuWriteQueueEntry entry{};
    if (!queue.pop(entry) || entry.address != 0x00001000U ||
        entry.value != 0x11223344U || entry.byte_enable != 0x0FU) return false;
    if (!queue.enqueue(0x00001803U, 0xDEADBEEFU, 0x08U) ||
        !queue.full()) return false;

    constexpr std::uint32_t expected_addresses[] = {
        0x00001008U, 0x00001400U, 0x00001404U, 0x00001800U};
    constexpr std::uint8_t expected_lanes[] = {0x03U, 0x0FU, 0x0FU, 0x08U};
    for (std::size_t i = 0U; i < 4U; ++i) {
        if (!queue.pop(entry) || entry.address != expected_addresses[i] ||
            entry.byte_enable != expected_lanes[i]) return false;
    }
    if (!queue.empty() || queue.pop(entry)) return false;

    // A read must retire through the newest queued store to that word,
    // including any intervening stores, not merely the first match.
    if (!queue.enqueue(0x00002000U, 1U) ||
        !queue.enqueue(0x00002004U, 2U) ||
        !queue.enqueue(0x00002000U, 3U) ||
        queue.entries_through(0x00002000U) != 3U) return false;
    queue.clear();

    // The hardware read hazard is region-based, not exact-word based.
    if (!queue.enqueue(0x00002000U, 1U) ||
        queue.entries_through_64_byte_region(0x00002000U) != 1U)
        return false;
    queue.clear();
    if (!queue.enqueue(0x00002004U, 2U) ||
        queue.entries_through(0x00002000U) != 0U ||
        queue.entries_through_64_byte_region(0x00002000U) != 1U)
        return false;
    queue.clear();
    if (!queue.enqueue(0x00002040U, 3U) ||
        queue.entries_through_64_byte_region(0x00002000U) != 0U)
        return false;
    queue.clear();

    // A later conflicting store pulls all older FIFO entries through it,
    // including an intervening store from a different 64-byte region.
    if (!queue.enqueue(0x00002004U, 1U) ||
        !queue.enqueue(0x00002040U, 2U) ||
        !queue.enqueue(0x00002008U, 3U) ||
        !queue.enqueue(0x00002080U, 4U) ||
        queue.entries_through_64_byte_region(0x00002000U) != 3U)
        return false;
    queue.clear();

    // The caller canonicalizes 2 MiB RAM mirrors before querying the queue.
    constexpr std::uint32_t canonical_mirror_a = 0x00001000U & 0x001FFFFFU;
    constexpr std::uint32_t canonical_mirror_b = 0x00401000U & 0x001FFFFFU;
    if (!queue.enqueue(canonical_mirror_a + 4U, 0xAABBCCDDU) ||
        queue.entries_through_64_byte_region(canonical_mirror_b) != 1U)
        return false;
    queue.clear();

    if (queue.enqueue(0x00002000U, 1U, 0U)) return false;
    if (!queue.enqueue(0x00002000U, 1U) ||
        !queue.enqueue(0x00002004U, 2U)) return false;
    queue.clear();

    // Repeated partial drains and refills rotate both ring indices across
    // the physical end of the four-entry array.
    for (std::uint32_t round = 0U; round < 16U; ++round) {
        const auto base = 0x00003000U + round * 0x20U;
        if (!queue.enqueue(base, round + 1U) ||
            !queue.enqueue(base + 4U, round + 2U) ||
            !queue.enqueue(base + 8U, round + 3U) ||
            !queue.enqueue(base + 12U, round + 4U))
            return false;
        if (!queue.pop(entry) || entry.address != base ||
            !queue.pop(entry) || entry.address != base + 4U)
            return false;
        if (!queue.enqueue(base + 16U, round + 5U) ||
            !queue.enqueue(base + 20U, round + 6U) ||
            queue.size() != CpuWriteQueue::capacity)
            return false;
        constexpr std::uint32_t offsets[] = {8U, 12U, 16U, 20U};
        for (const auto offset : offsets) {
            if (!queue.pop(entry) || entry.address != base + offset)
                return false;
        }
        if (!queue.empty()) return false;
    }

    // The 64-byte hazard scan must preserve FIFO positions when the ring
    // wraps and the matching entry is not stored at a contiguous array index.
    queue.clear();
    if (!queue.enqueue(0x00005000U, 1U) ||
        !queue.enqueue(0x00005040U, 2U) ||
        !queue.enqueue(0x00005004U, 3U) ||
        !queue.enqueue(0x00005080U, 4U))
        return false;
    if (!queue.pop(entry) || !queue.pop(entry) || !queue.pop(entry))
        return false;
    if (!queue.enqueue(0x00005008U, 5U) ||
        !queue.enqueue(0x000050C0U, 6U) ||
        !queue.enqueue(0x0000500CU, 7U) ||
        !queue.full() ||
        queue.entries_through_64_byte_region(0x00005000U) != 4U)
        return false;
    queue.clear();

    using nemesis::mips::CpuWriteFlushTimingProfileId;
    using nemesis::mips::cpu_write_flush_cumulative_cycles;
    using nemesis::mips::cpu_write_flush_incremental_cycles;
    using nemesis::mips::cpu_write_ram_page_index;

    // Preserve the two Sony source tables independently. These are pure
    // reference profiles and are not wired into production retirement.
    constexpr std::uint8_t sony_1996_expected[] = {4U, 5U, 6U, 7U};
    constexpr std::uint8_t sony_1998_expected[] = {4U, 6U, 8U, 10U};
    constexpr std::uint8_t sony_1996_incremental[] = {4U, 1U, 1U, 1U};
    constexpr std::uint8_t sony_1998_incremental[] = {4U, 2U, 2U, 2U};
    for (std::uint8_t count = 1U; count <= 4U; ++count) {
        const auto old_profile = cpu_write_flush_cumulative_cycles(
            CpuWriteFlushTimingProfileId::sony_1996_consecutive_writes, count);
        const auto new_profile = cpu_write_flush_cumulative_cycles(
            CpuWriteFlushTimingProfileId::sony_1998_same_1k_page, count);
        const auto old_increment = cpu_write_flush_incremental_cycles(
            CpuWriteFlushTimingProfileId::sony_1996_consecutive_writes, count);
        const auto new_increment = cpu_write_flush_incremental_cycles(
            CpuWriteFlushTimingProfileId::sony_1998_same_1k_page, count);
        if (!old_profile || *old_profile != sony_1996_expected[count - 1U] ||
            !new_profile || *new_profile != sony_1998_expected[count - 1U] ||
            !old_increment ||
            *old_increment != sony_1996_incremental[count - 1U] ||
            !new_increment ||
            *new_increment != sony_1998_incremental[count - 1U])
            return false;
    }
    if (cpu_write_flush_cumulative_cycles(
            CpuWriteFlushTimingProfileId::sony_1996_consecutive_writes, 0U) ||
        cpu_write_flush_cumulative_cycles(
            CpuWriteFlushTimingProfileId::sony_1998_same_1k_page, 5U) ||
        cpu_write_flush_incremental_cycles(
            CpuWriteFlushTimingProfileId::sony_1996_consecutive_writes, 0U) ||
        cpu_write_flush_incremental_cycles(
            CpuWriteFlushTimingProfileId::sony_1998_same_1k_page, 5U))
        return false;

    // The documented page granularity is 1 KiB; the caller supplies
    // canonical physical RAM addresses rather than virtual aliases.
    if (cpu_write_ram_page_index(0x000003FFU) != 0U ||
        cpu_write_ram_page_index(0x00000400U) != 1U ||
        cpu_write_ram_page_index(0x000007FFU) != 1U ||
        cpu_write_ram_page_index(0x00000800U) != 2U)
        return false;

    using nemesis::mips::CpuWriteFlushAdvanceResult;
    using nemesis::mips::CpuWriteFlushProgress;
    using nemesis::mips::CpuWriteFlushProgressState;

    // The progress tracker consumes time only when the caller grants the bus.
    // It is independent of the interpreter and does not commit RAM itself.
    CpuWriteFlushProgress progress{};
    if (progress.state() != CpuWriteFlushProgressState::idle ||
        progress.remaining_cycles() != 0U ||
        progress.advance_cycle(true) !=
            CpuWriteFlushAdvanceResult::no_request ||
        progress.mark_committed())
        return false;

    if (!progress.request(0x00001203U, 3U) ||
        progress.active_address() != 0x00001200U ||
        progress.remaining_cycles() != 3U ||
        progress.state() != CpuWriteFlushProgressState::waiting_for_bus ||
        progress.request(0x00002000U, 1U) ||
        progress.request(0x00002000U, 0U))
        return false;

    if (progress.advance_cycle(false) !=
            CpuWriteFlushAdvanceResult::waiting_for_bus ||
        progress.remaining_cycles() != 3U ||
        progress.state() != CpuWriteFlushProgressState::waiting_for_bus)
        return false;

    if (progress.advance_cycle(true) !=
            CpuWriteFlushAdvanceResult::cycle_consumed ||
        progress.remaining_cycles() != 2U ||
        progress.state() != CpuWriteFlushProgressState::transferring)
        return false;

    if (progress.advance_cycle(false) !=
            CpuWriteFlushAdvanceResult::waiting_for_bus ||
        progress.remaining_cycles() != 2U)
        return false;

    if (progress.advance_cycle(true) !=
            CpuWriteFlushAdvanceResult::cycle_consumed ||
        progress.remaining_cycles() != 1U ||
        progress.advance_cycle(true) !=
            CpuWriteFlushAdvanceResult::commit_ready ||
        progress.remaining_cycles() != 0U ||
        progress.state() != CpuWriteFlushProgressState::commit_ready)
        return false;

    // A ready entry remains ready until its owner confirms the RAM commit.
    if (progress.advance_cycle(false) !=
            CpuWriteFlushAdvanceResult::commit_ready ||
        progress.advance_cycle(true) !=
            CpuWriteFlushAdvanceResult::commit_ready ||
        progress.remaining_cycles() != 0U ||
        progress.mark_committed() == false ||
        progress.state() != CpuWriteFlushProgressState::complete ||
        progress.mark_committed() ||
        progress.advance_cycle(true) !=
            CpuWriteFlushAdvanceResult::no_request)
        return false;

    // A completed entry can be followed by the next FIFO entry.
    if (!progress.request(0x00003400U, 1U) ||
        progress.active_address() != 0x00003400U ||
        progress.advance_cycle(true) !=
            CpuWriteFlushAdvanceResult::commit_ready ||
        !progress.mark_committed() ||
        progress.state() != CpuWriteFlushProgressState::complete)
        return false;

    // The active flush cursor belongs to CpuState, not a short-lived
    // CpuWriteBuffer adapter. It survives adapter-scope boundaries and reset
    // explicitly cancels it alongside the architectural write queue.
    nemesis::mips::CpuState flush_owner{};
    auto& owned_progress = flush_owner.cpu_write_flush_progress();
    if (!owned_progress.request(0x00006000U, 2U) ||
        owned_progress.advance_cycle(false) !=
            CpuWriteFlushAdvanceResult::waiting_for_bus ||
        flush_owner.cpu_write_flush_progress().active_address() !=
            0x00006000U ||
        flush_owner.cpu_write_flush_progress().remaining_cycles() != 2U)
        return false;
    flush_owner.reset();
    if (flush_owner.cpu_write_flush_progress().state() !=
            CpuWriteFlushProgressState::idle ||
        flush_owner.cpu_write_flush_progress().remaining_cycles() != 0U)
        return false;

    // Exercise the real shared-clock scheduler through the flush-cycle
    // adapter. Denied grants still advance peripherals, HI/LO and IRQ once;
    // granted slots additionally consume one flush-transfer cycle.
    struct FlushTestBus final {
        bool grant{};
        std::uint32_t bus_cycles{};
        [[nodiscard]] auto cpu_bus_available_for(
            std::uint32_t, bool) const noexcept -> bool { return grant; }
        auto advance_cpu_cycles(std::uint32_t cycles) noexcept -> void {
            bus_cycles += cycles;
        }
    };
    struct FlushTestCpu final {
        std::uint32_t hilo_cycles{};
        auto advance_hilo_cycles(std::uint32_t cycles) noexcept -> void {
            hilo_cycles += cycles;
        }
    };
    using nemesis::mips::CpuWriteFlushCycleResult;
    using nemesis::mips::advance_cpu_write_flush_cycle;
    FlushTestBus flush_bus{};
    FlushTestCpu flush_cpu{};
    nemesis::mips::CpuSharedClockScheduler flush_scheduler{};
    std::uint32_t irq_syncs = 0U;
    auto sync_irq = [&irq_syncs]() noexcept { ++irq_syncs; };
    CpuWriteFlushProgress scheduled_progress{};
    if (!scheduled_progress.request(0x00004003U, 2U) ||
        advance_cpu_write_flush_cycle(
            scheduled_progress, flush_bus, flush_cpu, flush_scheduler,
            sync_irq) != CpuWriteFlushCycleResult::waiting_for_bus ||
        scheduled_progress.remaining_cycles() != 2U ||
        flush_bus.bus_cycles != 1U || flush_cpu.hilo_cycles != 1U ||
        irq_syncs != 1U)
        return false;

    flush_bus.grant = true;
    if (advance_cpu_write_flush_cycle(
            scheduled_progress, flush_bus, flush_cpu, flush_scheduler,
            sync_irq) != CpuWriteFlushCycleResult::cycle_consumed ||
        scheduled_progress.remaining_cycles() != 1U ||
        flush_bus.bus_cycles != 2U || flush_cpu.hilo_cycles != 2U ||
        irq_syncs != 2U)
        return false;

    flush_bus.grant = false;
    if (advance_cpu_write_flush_cycle(
            scheduled_progress, flush_bus, flush_cpu, flush_scheduler,
            sync_irq) != CpuWriteFlushCycleResult::waiting_for_bus ||
        scheduled_progress.remaining_cycles() != 1U ||
        flush_bus.bus_cycles != 3U || flush_cpu.hilo_cycles != 3U ||
        irq_syncs != 3U)
        return false;

    flush_bus.grant = true;
    if (advance_cpu_write_flush_cycle(
            scheduled_progress, flush_bus, flush_cpu, flush_scheduler,
            sync_irq) != CpuWriteFlushCycleResult::commit_ready ||
        scheduled_progress.remaining_cycles() != 0U ||
        flush_bus.bus_cycles != 4U || flush_cpu.hilo_cycles != 4U ||
        irq_syncs != 4U ||
        flush_scheduler.ledger().total_cycles != 4U ||
        flush_scheduler.ledger().bus_cycles != 4U ||
        flush_scheduler.ledger().hilo_cycles != 4U ||
        flush_scheduler.ledger().irq_sync_points != 4U)
        return false;

    // commit_ready is stable and must not consume another shared clock.
    if (advance_cpu_write_flush_cycle(
            scheduled_progress, flush_bus, flush_cpu, flush_scheduler,
            sync_irq) != CpuWriteFlushCycleResult::commit_ready ||
        flush_bus.bus_cycles != 4U || !scheduled_progress.mark_committed())
        return false;

    // A ready flush remains stable until the caller acknowledges the commit.
    CpuWriteFlushProgress ready_progress{};
    if (!ready_progress.request(0x00001000U, 1U) ||
        ready_progress.advance_cycle(true) !=
            CpuWriteFlushAdvanceResult::commit_ready ||
        ready_progress.state() != CpuWriteFlushProgressState::commit_ready ||
        ready_progress.remaining_cycles() != 0U ||
        ready_progress.advance_cycle(false) !=
            CpuWriteFlushAdvanceResult::commit_ready ||
        !ready_progress.mark_committed() ||
        ready_progress.state() != CpuWriteFlushProgressState::complete ||
        ready_progress.mark_committed())
        return false;

    nemesis::mips::DecodedInstruction store_instruction{};
    store_instruction.raw = 0xAC220000U;
    store_instruction.operation = nemesis::mips::Operation::sw;
    store_instruction.rs = 1U;
    store_instruction.rt = 2U;

    // Every live-store payload must use the same lane positioning as
    // CpuBusMemory::write8/write16/write32/write_masked32. In particular,
    // SH at byte offset 2 drives the halfword on lanes 2-3, not 0-1.
    constexpr nemesis::mips::Operation store_operations[]{
        nemesis::mips::Operation::sb,
        nemesis::mips::Operation::sh,
        nemesis::mips::Operation::sw,
        nemesis::mips::Operation::swl,
        nemesis::mips::Operation::swr};
    constexpr std::uint32_t store_source = 0xA1B2C3D4U;
    for (const auto operation : store_operations) {
        for (std::uint32_t offset = 0U; offset < 4U; ++offset) {
            auto decoded_store = store_instruction;
            decoded_store.operation = operation;
            nemesis::mips::CpuStoreContinuationState staged_store{};
            if (!nemesis::mips::begin_cpu_store_continuation(
                    decoded_store, 0x80006000U, 0x80006004U, false,
                    0x00002000U + offset, 0x00002000U, store_source,
                    staged_store))
                return false;
            const bool should_validate =
                (operation != nemesis::mips::Operation::sh || (offset & 1U) == 0U) &&
                (operation != nemesis::mips::Operation::sw || offset == 0U);
            if (nemesis::mips::validate_cpu_store_continuation(staged_store) !=
                should_validate)
                return false;
            if (!should_validate) continue;
            if (!nemesis::mips::stage_cpu_store_continuation_payload(staged_store))
                return false;

            std::uint32_t expected_address = 0x00002000U + offset;
            std::uint32_t expected_value = store_source;
            std::uint8_t expected_enable = 0x0FU;
            switch (operation) {
            case nemesis::mips::Operation::sb:
                expected_value = (store_source & 0xFFU) << (offset * 8U);
                expected_enable = static_cast<std::uint8_t>(1U << offset);
                break;
            case nemesis::mips::Operation::sh:
                expected_value = (store_source & 0xFFFFU) << ((offset & 2U) * 8U);
                expected_enable = static_cast<std::uint8_t>(3U << (offset & 2U));
                break;
            case nemesis::mips::Operation::sw:
                break;
            case nemesis::mips::Operation::swl:
                expected_address &= ~3U;
                expected_value = offset == 0U ? store_source >> 24U :
                    offset == 1U ? store_source >> 16U :
                    offset == 2U ? store_source >> 8U : store_source;
                expected_enable = offset == 0U ? 0x01U :
                    offset == 1U ? 0x03U : offset == 2U ? 0x07U : 0x0FU;
                break;
            case nemesis::mips::Operation::swr:
                expected_address &= ~3U;
                expected_value = offset == 0U ? store_source :
                    offset == 1U ? store_source << 8U :
                    offset == 2U ? store_source << 16U : store_source << 24U;
                expected_enable = offset == 0U ? 0x0FU :
                    offset == 1U ? 0x0EU : offset == 2U ? 0x0CU : 0x08U;
                break;
            default:
                return false;
            }
            if (staged_store.bus_address != expected_address ||
                staged_store.bus_value != expected_value ||
                staged_store.byte_enable != expected_enable)
                return false;
        }
    }

    // A full queue cannot partially publish a prepared continuation.
    nemesis::mips::CpuWriteQueue full_queue{};
    for (std::uint32_t index = 0U; index < 4U; ++index) {
        if (!full_queue.enqueue(0x00007000U + index * 4U, index + 1U))
            return false;
    }
    nemesis::mips::CpuStoreContinuationState blocked_store{};
    if (!nemesis::mips::begin_cpu_store_continuation(
            store_instruction, 0x80002000U, 0x80002004U, false,
            0x00008000U, 0x00008000U, 0x12345678U, blocked_store) ||
        !nemesis::mips::validate_cpu_store_continuation(blocked_store) ||
        !nemesis::mips::stage_cpu_store_continuation_payload(blocked_store) ||
        nemesis::mips::publish_cpu_store_continuation(full_queue, blocked_store) ||
        blocked_store.phase !=
            nemesis::mips::CpuStoreContinuationPhase::payload_staged ||
        full_queue.size() != nemesis::mips::CpuWriteQueue::capacity ||
        full_queue.front() == nullptr ||
        full_queue.front()->address != 0x00007000U ||
        full_queue.front()->value != 1U)
        return false;
    nemesis::mips::CpuWriteQueueEntry freed_slot{};
    if (!full_queue.pop(freed_slot) ||
        !nemesis::mips::publish_cpu_store_continuation(full_queue, blocked_store) ||
        blocked_store.phase != nemesis::mips::CpuStoreContinuationPhase::enqueued ||
        full_queue.size() != nemesis::mips::CpuWriteQueue::capacity)
        return false;

    // The real retirement adapter acknowledges the suspended guest store
    // only when its matching FIFO identity reaches the head and commits.
    nemesis::mips::PsxBus retirement_bus{};
    nemesis::mips::CpuState retirement_cpu{};
    nemesis::mips::CpuSharedClockScheduler retirement_scheduler{};
    auto& store_continuation = retirement_cpu.cpu_store_continuation();
    std::uint64_t older_entry_id = 0U;
    if (!retirement_cpu.write_queue().enqueue_with_id(
            0x00000FF0U, 0x11223344U, 0x0FU, older_entry_id) ||
        !nemesis::mips::begin_cpu_store_continuation(
            store_instruction, 0x80001000U, 0x80001004U, false,
            0x00001000U, 0x00001000U, 0xAABBCCDDU, store_continuation) ||
        !nemesis::mips::validate_cpu_store_continuation(store_continuation) ||
        !nemesis::mips::stage_cpu_store_continuation_payload(store_continuation) ||
        !nemesis::mips::publish_cpu_store_continuation(
            retirement_cpu.write_queue(), store_continuation) ||
        older_entry_id == store_continuation.queue_entry_id)
        return false;

    nemesis::mips::CpuWriteBuffer retirement_buffer{
        retirement_bus, retirement_cpu, retirement_scheduler};
    if (retirement_buffer.advance_retirement() !=
            nemesis::mips::CpuWriteFlushStepResult::committed ||
        store_continuation.phase !=
            nemesis::mips::CpuStoreContinuationPhase::enqueued ||
        retirement_buffer.advance_retirement() !=
            nemesis::mips::CpuWriteFlushStepResult::committed ||
        store_continuation.phase !=
            nemesis::mips::CpuStoreContinuationPhase::retired)
        return false;
    std::uint32_t retired_store_value = 0U;
    if (retirement_bus.read32(0x00001000U, retired_store_value) !=
            nemesis::mips::MemoryAccess::success ||
        retired_store_value != 0xAABBCCDDU)
        return false;

    // The guest-instruction continuation slot is released immediately after
    // successful enqueue, while the W-buffer owns the queued write. A second
    // store can then be captured before the first entry reaches RAM.
    nemesis::mips::PsxBus residency_bus{};
    nemesis::mips::CpuState residency_cpu{};
    nemesis::mips::CpuSharedClockScheduler residency_scheduler{};
    auto& reusable_continuation = residency_cpu.cpu_store_continuation();
    if (!nemesis::mips::begin_cpu_store_continuation(
            store_instruction, 0x80003000U, 0x80003004U, false,
            0x00002000U, 0x00002000U, 0x11223344U, reusable_continuation) ||
        !nemesis::mips::validate_cpu_store_continuation(reusable_continuation) ||
        !nemesis::mips::stage_cpu_store_continuation_payload(reusable_continuation) ||
        !nemesis::mips::publish_cpu_store_continuation(
            residency_cpu.write_queue(), reusable_continuation))
        return false;
    const auto first_resident_id = reusable_continuation.queue_entry_id;
    if (!nemesis::mips::release_cpu_store_continuation_after_enqueue(
            reusable_continuation) ||
        reusable_continuation.phase !=
            nemesis::mips::CpuStoreContinuationPhase::idle ||
        !nemesis::mips::begin_cpu_store_continuation(
            store_instruction, 0x80003004U, 0x80003008U, false,
            0x00002004U, 0x00002004U, 0x55667788U, reusable_continuation) ||
        !nemesis::mips::validate_cpu_store_continuation(reusable_continuation) ||
        !nemesis::mips::stage_cpu_store_continuation_payload(reusable_continuation) ||
        !nemesis::mips::publish_cpu_store_continuation(
            residency_cpu.write_queue(), reusable_continuation) ||
        reusable_continuation.queue_entry_id == first_resident_id)
        return false;

    nemesis::mips::CpuWriteBuffer residency_buffer{
        residency_bus, residency_cpu, residency_scheduler};
    if (residency_buffer.advance_retirement() !=
            nemesis::mips::CpuWriteFlushStepResult::committed ||
        reusable_continuation.phase !=
            nemesis::mips::CpuStoreContinuationPhase::enqueued ||
        residency_buffer.advance_retirement() !=
            nemesis::mips::CpuWriteFlushStepResult::committed ||
        reusable_continuation.phase !=
            nemesis::mips::CpuStoreContinuationPhase::retired)
        return false;
    std::uint32_t first_resident_value = 0U;
    std::uint32_t second_resident_value = 0U;
    if (residency_bus.read32(0x00002000U, first_resident_value) !=
            nemesis::mips::MemoryAccess::success ||
        residency_bus.read32(0x00002004U, second_resident_value) !=
            nemesis::mips::MemoryAccess::success ||
        first_resident_value != 0x11223344U ||
        second_resident_value != 0x55667788U)
        return false;

    // A suspended store now has an explicit architectural guard for the
    // pending-load tuple as well as PC/next-PC, delay-slot and source operands.
    // Any mutation while waiting is detected before the instruction can resume.
    nemesis::mips::CpuStoreContinuationState guarded_store{};
    if (!nemesis::mips::begin_cpu_store_continuation(
            store_instruction, 0x80004000U, 0x80004004U, true,
            0x00009000U, 0x00009000U, 0xCAFEBABEU, guarded_store) ||
        !nemesis::mips::capture_cpu_store_architectural_guard(
            0x80004000U, 0x80004004U, true, true, 3U, 0x13572468U,
            guarded_store) ||
        !nemesis::mips::cpu_store_architectural_guard_matches(
            guarded_store, 0x80004000U, 0x80004004U, true,
            0x00009000U, 0xCAFEBABEU, true, 3U, 0x13572468U) ||
        nemesis::mips::cpu_store_architectural_guard_matches(
            guarded_store, 0x80004000U, 0x80004004U, true,
            0x00009000U, 0xCAFEBABEU, true, 3U, 0x13572469U) ||
        nemesis::mips::cpu_store_architectural_guard_matches(
            guarded_store, 0x80004000U, 0x80004004U, true,
            0x00009000U, 0xCAFEBABFU, true, 3U, 0x13572468U) ||
        nemesis::mips::cpu_store_architectural_guard_matches(
            guarded_store, 0x80004004U, 0x80004008U, true,
            0x00009000U, 0xCAFEBABEU, true, 3U, 0x13572468U) ||
        nemesis::mips::cpu_store_architectural_guard_matches(
            guarded_store, 0x80004000U, 0x80004004U, false,
            0x00009000U, 0xCAFEBABEU, true, 3U, 0x13572468U) ||
        !nemesis::mips::validate_cpu_store_continuation(guarded_store) ||
        !nemesis::mips::stage_cpu_store_continuation_payload(guarded_store) ||
        !nemesis::mips::cpu_store_architectural_guard_matches(
            guarded_store, 0x80004000U, 0x80004004U, true,
            0x00009000U, 0xCAFEBABEU, true, 3U, 0x13572468U))
        return false;

    // The live interpreter masks CP0 Status to the two store-semantic bits
    // before comparing the guard. Both IsC and KUc mutations must conflict.
    if (nemesis::mips::cpu_store_architectural_guard_matches(
            guarded_store, 0x80004000U, 0x80004004U, true, false, 0U,
            1U << 16U, 0x00009000U, 0xCAFEBABEU, true, 3U, 0x13572468U) ||
        nemesis::mips::cpu_store_architectural_guard_matches(
            guarded_store, 0x80004000U, 0x80004004U, true, false, 0U,
            1U << 1U, 0x00009000U, 0xCAFEBABEU, true, 3U, 0x13572468U) ||
        !nemesis::mips::cpu_store_architectural_guard_matches(
            guarded_store, 0x80004000U, 0x80004004U, true, false, 0U,
            0U, 0x00009000U, 0xCAFEBABEU, true, 3U, 0x13572468U))
        return false;

    // Reject malformed delayed-load snapshots at capture time. A valid
    // pending load can never target $zero, and an absent pending load must
    // carry the canonical zero register/value tuple.
    nemesis::mips::CpuStoreContinuationState invalid_guard_store{};
    if (!nemesis::mips::begin_cpu_store_continuation(
            store_instruction, 0x80005000U, 0x80005004U, false,
            0x0000A000U, 0x0000A000U, 0x12345678U,
            invalid_guard_store) ||
        nemesis::mips::capture_cpu_store_architectural_guard(
            0x80005000U, 0x80005004U, false, true, 0U, 0x12345678U,
            invalid_guard_store) ||
        invalid_guard_store.architectural_guard.valid)
        return false;

    nemesis::mips::CpuStoreContinuationState absent_load_guard_store{};
    if (!nemesis::mips::begin_cpu_store_continuation(
            store_instruction, 0x80005000U, 0x80005004U, false,
            0x0000A000U, 0x0000A000U, 0x12345678U,
            absent_load_guard_store) ||
        nemesis::mips::capture_cpu_store_architectural_guard(
            0x80005000U, 0x80005004U, false, false, 0U, 0x12345678U,
            absent_load_guard_store) ||
        absent_load_guard_store.architectural_guard.valid)
        return false;

    nemesis::mips::CpuStoreContinuationState valid_no_load_guard_store{};
    if (!nemesis::mips::begin_cpu_store_continuation(
            store_instruction, 0x80005000U, 0x80005004U, false,
            0x0000A000U, 0x0000A000U, 0x12345678U,
            valid_no_load_guard_store) ||
        !nemesis::mips::capture_cpu_store_architectural_guard(
            0x80005000U, 0x80005004U, false, false, 0U, 0U,
            valid_no_load_guard_store) ||
        !nemesis::mips::cpu_store_architectural_guard_matches(
            valid_no_load_guard_store, 0x80005000U, 0x80005004U, false,
            0x0000A000U, 0x12345678U, false, 0U, 0U))
        return false;

    return queue.empty() && queue.size() == 0U && queue.front() == nullptr;
}
