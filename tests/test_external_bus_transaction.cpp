#include <nemesis/mips/external_bus_transaction.hpp>
#include <nemesis/mips/cpu_load_transaction.hpp>
#include <nemesis/mips/cpu_load_dispatcher.hpp>
#include <nemesis/mips/cpu_load_execution.hpp>
#include <nemesis/mips/cpu_memory_operation.hpp>
#include <nemesis/mips/cpu_memory_load_transform.hpp>
#include <nemesis/mips/cpu_memory_load_preflight.hpp>
#include <nemesis/mips/cpu_shared_clock_scheduler.hpp>

#include <array>
#include <cstdint>

namespace {

struct CpuClockBusProbe final {
    std::uint32_t cycles{};
    std::array<std::uint8_t, 9U>* events{};
    std::uint32_t* event_count{};
    auto advance_cpu_cycles(std::uint32_t count) noexcept -> void {
        cycles += count;
        if (events != nullptr && event_count != nullptr) {
            if (*event_count < events->size()) (*events)[*event_count] = 1U;
            ++(*event_count);
        }
    }
};

struct CpuClockCpuProbe final {
    std::uint32_t cycles{};
    std::array<std::uint8_t, 9U>* events{};
    std::uint32_t* event_count{};
    auto advance_hilo_cycles(std::uint32_t count) noexcept -> void {
        cycles += count;
        if (events != nullptr && event_count != nullptr) {
            if (*event_count < events->size()) (*events)[*event_count] = 2U;
            ++(*event_count);
        }
    }
};

struct CpuLoadDispatcherReadProbe final {
    std::uint32_t value{};
    std::uint32_t calls{};
};

auto read_cpu_load_dispatch_probe(
    void* context, std::uint32_t& value) noexcept -> bool {
    auto& probe = *static_cast<CpuLoadDispatcherReadProbe*>(context);
    ++probe.calls;
    value = probe.value;
    return true;
}

} // namespace

auto test_external_bus_transaction() -> bool {
    using namespace nemesis::mips;

    // Preflight snapshots all issue-time operands and dispatcher context
    // without mutating CPU state or touching the bus.
    CpuState preflight_cpu{};
    preflight_cpu.set_pc(0x80001000U);
    preflight_cpu.set_next_pc(0x80001004U);
    preflight_cpu.set_in_delay_slot(true);
    preflight_cpu.write_gpr(3U, 0x00002000U);
    preflight_cpu.write_gpr(7U, 0x11223344U);
    preflight_cpu.schedule_load(5U, 0x55667788U);
    DecodedInstruction preflight_instruction{};
    preflight_instruction.raw = 0x8C670004U;
    preflight_instruction.operation = Operation::lw;
    preflight_instruction.rs = 3U;
    preflight_instruction.rt = 7U;
    preflight_instruction.immediate = 4;
    CpuMemoryLoadRequest preflight_request{};
    if (prepare_cpu_memory_load(preflight_cpu, preflight_instruction,
            preflight_request) != CpuMemoryLoadPreflight::ready ||
        preflight_request.instruction_pc != 0x80001000U ||
        preflight_request.instruction_word != 0x8C670004U ||
        preflight_request.virtual_address != 0x00002004U ||
        preflight_request.destination_value_before != 0x11223344U ||
        preflight_request.destination_register != 7U ||
        preflight_request.transfer_bytes != 4U ||
        preflight_request.merges_destination ||
        preflight_request.next_pc != 0x80001004U ||
        preflight_request.pending_load_value != 0x55667788U ||
        preflight_request.pending_load_register != 5U ||
        !preflight_request.pending_load_valid ||
        !preflight_request.in_delay_slot ||
        preflight_cpu.pc() != 0x80001000U ||
        !preflight_cpu.has_pending_load())
        return false;

    auto merge_instruction = preflight_instruction;
    merge_instruction.operation = Operation::lwl;
    merge_instruction.immediate = 1;
    if (prepare_cpu_memory_load(preflight_cpu, merge_instruction,
            preflight_request) != CpuMemoryLoadPreflight::ready ||
        preflight_request.virtual_address != 0x00002001U ||
        preflight_request.transfer_bytes != 4U ||
        !preflight_request.merges_destination ||
        preflight_request.destination_value_before != 0x11223344U)
        return false;

    auto misaligned_instruction = preflight_instruction;
    misaligned_instruction.immediate = 1;
    const auto request_before_misaligned = preflight_request;
    if (prepare_cpu_memory_load(preflight_cpu, misaligned_instruction,
            preflight_request) != CpuMemoryLoadPreflight::address_error ||
        preflight_request.virtual_address != request_before_misaligned.virtual_address ||
        preflight_request.destination_value_before != request_before_misaligned.destination_value_before)
        return false;

    auto not_load_instruction = preflight_instruction;
    not_load_instruction.operation = Operation::addu;
    const auto request_before_non_load = preflight_request;
    if (prepare_cpu_memory_load(preflight_cpu, not_load_instruction,
            preflight_request) != CpuMemoryLoadPreflight::not_load ||
        preflight_request.virtual_address != request_before_non_load.virtual_address)
        return false;

    std::uint32_t transformed = 0xDEADBEEFU;
    if (!transform_cpu_memory_load(Operation::lb, 0U, 0x00000080U,
            0U, transformed) || transformed != 0xFFFFFF80U)
        return false;
    if (!transform_cpu_memory_load(Operation::lbu, 0U, 0x000001FEU,
            0U, transformed) || transformed != 0x000000FEU)
        return false;
    if (!transform_cpu_memory_load(Operation::lh, 0U, 0x00008001U,
            0U, transformed) || transformed != 0xFFFF8001U)
        return false;
    if (!transform_cpu_memory_load(Operation::lhu, 2U, 0x1234ABCDU,
            0U, transformed) || transformed != 0x0000ABCDU)
        return false;
    if (!transform_cpu_memory_load(Operation::lw, 0U, 0x89ABCDEFU,
            0U, transformed) || transformed != 0x89ABCDEFU)
        return false;
    constexpr std::array<std::uint32_t, 4U> lwl_expected{
        0xDD223344U, 0xCCDD3344U, 0xBBCCDD44U, 0xAABBCCDDU};
    constexpr std::array<std::uint32_t, 4U> lwr_expected{
        0xAABBCCDDU, 0x11AABBCCU, 0x1122AABBU, 0x112233AAU};
    for (std::uint32_t offset = 0U; offset < 4U; ++offset) {
        if (!transform_cpu_memory_load(Operation::lwl, offset,
                0xAABBCCDDU, 0x11223344U, transformed) ||
            transformed != lwl_expected[offset])
            return false;
        if (!transform_cpu_memory_load(Operation::lwr, offset,
                0xAABBCCDDU, 0x11223344U, transformed) ||
            transformed != lwr_expected[offset])
            return false;
    }
    transformed = 0xDEADBEEFU;
    if (transform_cpu_memory_load(Operation::lh, 1U, 0x1234U,
            0U, transformed) || transformed != 0xDEADBEEFU)
        return false;
    if (transform_cpu_memory_load(Operation::lw, 2U, 0x12345678U,
            0U, transformed) || transformed != 0xDEADBEEFU)
        return false;
    if (transform_cpu_memory_load(Operation::sw, 0U, 0U, 0U, transformed))
        return false;

    constexpr auto bios_profile = decode_external_bus_timing_profile(
        0x0013243FU, 0x00031125U);
    if (bios_profile.dev_delay_raw != 0x0013243FU ||
        bios_profile.com_delay_raw != 0x00031125U ||
        bios_profile.write_delay_field != 0x0FU ||
        bios_profile.read_delay_field != 0x03U ||
        bios_profile.com_phase_enable_mask != 0x04U ||
        bios_profile.region_size_field != 0x13U ||
        bios_profile.device_width != ExternalDeviceBusWidth::bits8 ||
        bios_profile.com_phase_delay_fields[0] != 5U ||
        bios_profile.com_phase_delay_fields[1] != 2U ||
        bios_profile.com_phase_delay_fields[2] != 1U ||
        bios_profile.com_phase_delay_fields[3] != 1U ||
        !bios_profile.com_phase_enabled(ExternalBusComPhase::com2_floating_release) ||
        bios_profile.com_phase_enabled(ExternalBusComPhase::com0_recovery))
        return false;

    // DEVn_DELAY bits 16-20 encode the address-line count. Enforce
    // the documented maximum window size separately for each region.
    std::uint32_t region_size = 0U;
    if (!external_bus_region_size_bytes(
            bios_profile, ExternalBusRegion::bios_rom, region_size) ||
        region_size != 0x00080000U ||
        !external_bus_region_size_bytes(
            bios_profile, ExternalBusRegion::expansion_1, region_size) ||
        region_size != 0x00080000U)
        return false;
    constexpr auto expansion_2_profile = decode_external_bus_timing_profile(
        0x00070777U, 0x00001325U);
    constexpr auto expansion_3_profile = decode_external_bus_timing_profile(
        0x00003022U, 0x00001325U);
    if (!external_bus_region_size_bytes(
            expansion_2_profile, ExternalBusRegion::expansion_2, region_size) ||
        region_size != 0x00000080U ||
        !external_bus_region_size_bytes(
            expansion_3_profile, ExternalBusRegion::expansion_3, region_size) ||
        region_size != 1U)
        return false;
    auto oversized_bios_profile = bios_profile;
    oversized_bios_profile.region_size_field = 0x17U;
    region_size = 0x1234U;
    if (external_bus_region_size_bytes(
            oversized_bios_profile, ExternalBusRegion::bios_rom, region_size) ||
        region_size != 0x1234U ||
        external_bus_region_size_bytes(
            expansion_2_profile, ExternalBusRegion::unknown, region_size) ||
        external_bus_region_size_bytes(
            expansion_3_profile, static_cast<ExternalBusRegion>(0xFFU),
            region_size))
        return false;

    // Region decoding consumes caller-resolved physical windows. The
    // normal PS1 map covers DEV0, DEV8, DEV1 and the 512 KiB BIOS window.
    constexpr std::array<ExternalBusRegionWindow, 4U> normal_windows{{
        {ExternalBusRegion::expansion_1, 0x1F000000U, 0x00080000U, true},
        {ExternalBusRegion::expansion_2, 0x1F802000U, 0x00002000U, true},
        {ExternalBusRegion::expansion_3, 0x1FA00000U, 0x00200000U, true},
        {ExternalBusRegion::bios_rom, 0x1FC00000U, 0x00080000U, true}
    }};
    ExternalBusRegion decoded_region = ExternalBusRegion::unknown;
    if (!decode_external_bus_region(
            0x1F000000U, normal_windows, decoded_region) ||
        decoded_region != ExternalBusRegion::expansion_1 ||
        !decode_external_bus_region(
            0x1F07FFFFU, normal_windows, decoded_region) ||
        decoded_region != ExternalBusRegion::expansion_1 ||
        !decode_external_bus_region(
            0x1F802000U, normal_windows, decoded_region) ||
        decoded_region != ExternalBusRegion::expansion_2 ||
        !decode_external_bus_region(
            0x1FA00000U, normal_windows, decoded_region) ||
        decoded_region != ExternalBusRegion::expansion_3 ||
        !decode_external_bus_region(
            0x1FC7FFFFU, normal_windows, decoded_region) ||
        decoded_region != ExternalBusRegion::bios_rom)
        return false;

    // The upper boundary is exclusive. A miss and an ambiguous overlap
    // both fail closed without modifying the caller's previous result.
    decoded_region = ExternalBusRegion::expansion_3;
    if (decode_external_bus_region(
            0x1FC80000U, normal_windows, decoded_region) ||
        decoded_region != ExternalBusRegion::expansion_3)
        return false;
    auto overlapping_windows = normal_windows;
    overlapping_windows[0].base_address = 0x1FC00000U;
    if (decode_external_bus_region(
            0x1FC00000U, overlapping_windows, decoded_region) ||
        decoded_region != ExternalBusRegion::expansion_3)
        return false;

    auto invalid_windows = normal_windows;
    invalid_windows[0].base_address = 0x1F000001U;
    if (decode_external_bus_region(
            0x1F000000U, invalid_windows, decoded_region))
        return false;
    invalid_windows = normal_windows;
    invalid_windows[0].size_bytes = 0x00070000U;
    if (decode_external_bus_region(
            0x1F000000U, invalid_windows, decoded_region))
        return false;

    // Expansion 1 can be remapped by the memory-control base register;
    // the decoder must not bake in the default 1F000000h address.
    auto remapped_windows = normal_windows;
    remapped_windows[0].base_address = 0x1F400000U;
    if (!decode_external_bus_region(
            0x1F400000U, remapped_windows, decoded_region) ||
        decoded_region != ExternalBusRegion::expansion_1 ||
        decode_external_bus_region(
            0x1F000000U, remapped_windows, decoded_region))
        return false;

    // Derive the active physical windows from the memory-control snapshot.
    // The returned array is immutable transaction input; later register writes
    // must produce a new array rather than mutate an in-flight plan.
    constexpr auto dev0_profile = decode_external_bus_timing_profile(
        0x0013243FU, 0x00031125U);
    constexpr auto dev1_profile = decode_external_bus_timing_profile(
        0x00003022U, 0x00031125U);
    constexpr auto bios_window_profile = decode_external_bus_timing_profile(
        0x0013243FU, 0x00031125U);
    constexpr auto dev8_profile = decode_external_bus_timing_profile(
        0x00070777U, 0x00031125U);
    std::array<ExternalBusRegionWindow, 4U> derived_windows{};
    if (!make_external_bus_region_windows(
            0x1F000000U, 0x1F802000U, dev0_profile, dev1_profile,
            bios_window_profile, dev8_profile, derived_windows) ||
        derived_windows[0].base_address != 0x1F000000U ||
        derived_windows[0].size_bytes != 0x00080000U ||
        !derived_windows[0].enabled ||
        derived_windows[1].base_address != 0x1F802000U ||
        derived_windows[1].size_bytes != 0x00000080U ||
        !derived_windows[1].enabled ||
        derived_windows[2].base_address != 0x1FA00000U ||
        derived_windows[2].size_bytes != 1U ||
        !derived_windows[2].enabled ||
        derived_windows[3].base_address != 0x1FC00000U ||
        derived_windows[3].size_bytes != 0x00080000U ||
        !derived_windows[3].enabled)
        return false;

    // DEV0 masks its base to the configured region-size boundary.
    std::array<ExternalBusRegionWindow, 4U> remapped_derived_windows{};
    if (!make_external_bus_region_windows(
            0x1F480123U, 0x1F802000U, dev0_profile, dev1_profile,
            bios_window_profile, dev8_profile, remapped_derived_windows) ||
        remapped_derived_windows[0].base_address != 0x1F480000U ||
        remapped_derived_windows[0].size_bytes != 0x00080000U)
        return false;

    // DEV8's observed decoder is fixed at 1F802000h; a different base value
    // disables that window instead of relocating it.
    if (!make_external_bus_region_windows(
            0x1F000000U, 0x1F803000U, dev0_profile, dev1_profile,
            bios_window_profile, dev8_profile, remapped_derived_windows) ||
        remapped_derived_windows[1].enabled)
        return false;

    // Invalid size fields fail atomically and preserve the previous snapshot.
    auto invalid_dev8_profile = dev8_profile;
    invalid_dev8_profile.region_size_field = 0x0EU;
    const auto preserved_windows = remapped_derived_windows;
    if (make_external_bus_region_windows(
            0x1F000000U, 0x1F802000U, dev0_profile, dev1_profile,
            bios_window_profile, invalid_dev8_profile, remapped_derived_windows))
        return false;
    for (std::size_t index = 0U; index < remapped_derived_windows.size(); ++index) {
        const auto& actual = remapped_derived_windows[index];
        const auto& expected = preserved_windows[index];
        if (actual.region != expected.region ||
            actual.base_address != expected.base_address ||
            actual.size_bytes != expected.size_bytes ||
            actual.enabled != expected.enabled)
            return false;
    }

    // COM1 is selected for writes; COM2 is selected for reads.
    // COM0 and COM3 remain direction-independent when enabled.
    constexpr auto all_phases = decode_external_bus_timing_profile(
        0x00000F00U, 0x00004321U);
    constexpr auto read_phases = select_external_bus_phases(
        all_phases, ExternalBusDirection::read);
    constexpr auto write_phases = select_external_bus_phases(
        all_phases, ExternalBusDirection::write);
    if (read_phases.enabled_mask != 0x0DU ||
        write_phases.enabled_mask != 0x0BU ||
        !read_phases.enabled(ExternalBusComPhase::com0_recovery) ||
        read_phases.enabled(ExternalBusComPhase::com1_hold) ||
        !read_phases.enabled(ExternalBusComPhase::com2_floating_release) ||
        !read_phases.enabled(ExternalBusComPhase::com3_pre_strobe) ||
        !write_phases.enabled(ExternalBusComPhase::com0_recovery) ||
        !write_phases.enabled(ExternalBusComPhase::com1_hold) ||
        write_phases.enabled(ExternalBusComPhase::com2_floating_release) ||
        !write_phases.enabled(ExternalBusComPhase::com3_pre_strobe) ||
        read_phases.cycles(ExternalBusComPhase::com0_recovery) != 1U ||
        read_phases.cycles(ExternalBusComPhase::com1_hold) != 2U ||
        read_phases.cycles(ExternalBusComPhase::com2_floating_release) != 3U ||
        read_phases.cycles(ExternalBusComPhase::com3_pre_strobe) != 4U)
        return false;
    const auto invalid_phase_direction = select_external_bus_phases(
        all_phases, static_cast<ExternalBusDirection>(2U));
    if (invalid_phase_direction.enabled_mask != 0U)
        return false;

    // The strobe waveform keeps setup, active pulse, release and the
    // inter-unit gap distinct. It is not a total CPU access latency.
    ExternalBusStrobeTiming bios_read_timing{};
    if (!make_external_bus_strobe_timing(
            bios_profile, ExternalBusDirection::read, bios_read_timing) ||
        bios_read_timing.access_delay_field != 3U ||
        bios_read_timing.chip_select_setup_cycles != 1U ||
        bios_read_timing.pre_strobe_delay_cycles != 0U ||
        bios_read_timing.strobe_active_cycles != 4U ||
        bios_read_timing.post_strobe_release_cycles != 1U ||
        bios_read_timing.inter_strobe_gap_cycles != 2U ||
        bios_read_timing.post_write_recovery_cycles != 0U)
        return false;

    ExternalBusStrobeTiming bios_write_timing{};
    if (!make_external_bus_strobe_timing(
            bios_profile, ExternalBusDirection::write, bios_write_timing) ||
        bios_write_timing.access_delay_field != 15U ||
        bios_write_timing.strobe_active_cycles != 16U ||
        bios_write_timing.post_strobe_release_cycles != 0U ||
        bios_write_timing.inter_strobe_gap_cycles != 1U ||
        bios_write_timing.post_write_recovery_cycles != 1U)
        return false;

    // SPU-style read: COM0 recovery + COM2 floating release produce
    // the documented 7-cycle gap between 16-bit units.
    constexpr auto spu_profile = decode_external_bus_timing_profile(
        0x200935E1U, 0x00031125U);
    ExternalBusStrobeTiming spu_read_timing{};
    if (!make_external_bus_strobe_timing(
            spu_profile, ExternalBusDirection::read, spu_read_timing) ||
        spu_read_timing.strobe_active_cycles != 15U ||
        spu_read_timing.post_strobe_release_cycles != 1U ||
        spu_read_timing.inter_strobe_gap_cycles != 7U)
        return false;

    // Maximum decoded COM0 + COM2 phase values must remain representable
    // in the compact uint8_t waveform fields (15 + 15 + one setup gap).
    constexpr auto maximum_phase_profile = decode_external_bus_timing_profile(
        0x000005F0U, 0x00000F0FU);
    ExternalBusStrobeTiming maximum_phase_timing{};
    if (!make_external_bus_strobe_timing(
            maximum_phase_profile, ExternalBusDirection::read,
            maximum_phase_timing) ||
        maximum_phase_timing.strobe_active_cycles != 16U ||
        maximum_phase_timing.post_strobe_release_cycles != 15U ||
        maximum_phase_timing.inter_strobe_gap_cycles != 31U)
        return false;

    // Pre-strobe delays the active edge and shortens the pulse, but
    // never reduces the active strobe below one cycle.
    ExternalBusStrobeTiming pre_strobe_timing{};
    if (!make_external_bus_strobe_timing(
            all_phases, ExternalBusDirection::read, pre_strobe_timing) ||
        pre_strobe_timing.pre_strobe_delay_cycles != 4U ||
        pre_strobe_timing.strobe_active_cycles != 1U ||
        pre_strobe_timing.post_strobe_release_cycles != 3U ||
        pre_strobe_timing.inter_strobe_gap_cycles != 5U)
        return false;
    if (make_external_bus_strobe_timing(
            all_phases, static_cast<ExternalBusDirection>(2U),
            pre_strobe_timing))
        return false;

    // Published 1ST/SEQ estimate for the normal BIOS profile:
    // 7 + 3*6 = 25 bus cycles. The reference leaves 0..4 uncached
    // execution cycles as a separate variable; +2 reproduces its 27-cycle
    // BIOS observation without hiding that environment-dependent overhead.
    ExternalBusReadTimingEstimate bios_estimate{};
    if (!make_external_bus_read_timing_estimate(
            bios_profile, ExternalBusTransferWidth::bits32, 0U, bios_estimate) ||
        bios_estimate.first_access_cycles != 7U ||
        bios_estimate.sequential_access_cycles != 6U ||
        bios_estimate.access_count != 4U ||
        bios_estimate.total_cycles != 25U ||
        !bios_estimate.uses_approximate_reference_formula)
        return false;
    if (!make_external_bus_read_timing_estimate(
            bios_profile, ExternalBusTransferWidth::bits32, 2U, bios_estimate) ||
        bios_estimate.total_cycles != 27U ||
        bios_estimate.uncached_execution_overhead != 2U)
        return false;

    // After the BIOS CD-ROM path changes COM_DELAY to 0000132Ch,
    // the same 8-bit BIOS word read is estimated at 9 + 3*8 = 33.
    constexpr auto bios_slow_com = decode_external_bus_timing_profile(
        0x0013243FU, 0x0000132CU);
    if (!make_external_bus_read_timing_estimate(
            bios_slow_com, ExternalBusTransferWidth::bits32, 0U, bios_estimate) ||
        bios_estimate.first_access_cycles != 9U ||
        bios_estimate.sequential_access_cycles != 8U ||
        bios_estimate.total_cycles != 33U)
        return false;

    // A 16-bit device needs two accesses for a word, not four.
    constexpr auto bios_16bit_timing_profile = decode_external_bus_timing_profile(
        0x0013343FU, 0x00031125U);
    if (!make_external_bus_read_timing_estimate(
            bios_16bit_timing_profile, ExternalBusTransferWidth::bits32,
            0U, bios_estimate) ||
        bios_estimate.access_count != 2U ||
        bios_estimate.total_cycles != 13U)
        return false;
    if (make_external_bus_read_timing_estimate(
            bios_profile, ExternalBusTransferWidth::bits32, 5U, bios_estimate))
        return false;

    const ExternalBusTransactionRequest bios_lw{
        ExternalBusMaster::cpu,
        ExternalBusIntent::data_read,
        ExternalBusDirection::read,
        ExternalBusRegion::bios_rom,
        0xBFC00000U,
        0x1FC00000U,
        ExternalBusTransferWidth::bits32,
        false
    };
    ExternalBusTransactionPlan plan{};
    if (!make_external_bus_transaction_plan(bios_lw, bios_profile, plan) ||
        plan.strobe_count != 4U || plan.request.physical_address != 0x1FC00000U ||
        plan.profile.com_delay_raw != 0x00031125U)
        return false;
    for (std::uint8_t index = 0U; index < plan.strobe_count; ++index) {
        const auto& strobe = plan.strobes[index];
        const auto expected_kind = index == 0U
            ? ExternalBusStrobeKind::first
            : ExternalBusStrobeKind::sequential;
        if (strobe.byte_offset != index || strobe.payload_bits != 8U ||
            strobe.kind != expected_kind)
            return false;
    }

    // The isolated waveform sequencer consumes one and only one clock per
    // call. It walks the four BIOS byte strobes but performs no memory access.
    ExternalBusWaveformState read_waveform{};
    if (!begin_external_bus_waveform(plan, bios_read_timing, read_waveform) ||
        read_waveform.phase != ExternalBusWaveformPhase::chip_select_setup ||
        read_waveform.remaining_phase_cycles != 1U)
        return false;
    std::uint32_t read_waveform_cycles = 0U;
    // A mid-flight profile change must be rejected atomically. The
    // transaction continues only with the exact timing snapshot it began with.
    auto changed_timing = bios_read_timing;
    ++changed_timing.strobe_active_cycles;
    const auto state_before_rejected_change = read_waveform;
    if (advance_external_bus_waveform_one_cycle(
            plan, changed_timing, read_waveform) ||
        read_waveform.phase != state_before_rejected_change.phase ||
        read_waveform.remaining_phase_cycles !=
            state_before_rejected_change.remaining_phase_cycles ||
        read_waveform.elapsed_cycles != state_before_rejected_change.elapsed_cycles)
        return false;

    while (read_waveform.active && read_waveform_cycles < 64U) {
        const auto previous_cycles = read_waveform.elapsed_cycles;
        if (!advance_external_bus_waveform_one_cycle(
                plan, bios_read_timing, read_waveform) ||
            read_waveform.elapsed_cycles != previous_cycles + 1U)
            return false;
        ++read_waveform_cycles;
    }
    if (read_waveform.active ||
        read_waveform.phase != ExternalBusWaveformPhase::complete ||
        read_waveform.strobe_index != 3U ||
        read_waveform.elapsed_cycles != 27U ||
        advance_external_bus_waveform_one_cycle(
            plan, bios_read_timing, read_waveform))
        return false;

    // Invalid timing metadata cannot replace a caller's existing state.
    auto preserved_waveform = read_waveform;
    auto mismatched_timing = bios_read_timing;
    mismatched_timing.direction = ExternalBusDirection::write;
    if (begin_external_bus_waveform(plan, mismatched_timing, read_waveform) ||
        read_waveform.phase != preserved_waveform.phase ||
        read_waveform.elapsed_cycles != preserved_waveform.elapsed_cycles)
        return false;

    // The write path adds its explicit final recovery interval.
    auto write_request = bios_lw;
    write_request.intent = ExternalBusIntent::data_write;
    write_request.direction = ExternalBusDirection::write;
    ExternalBusTransactionPlan write_plan{};
    if (!make_external_bus_transaction_plan(
            write_request, bios_profile, write_plan) ||
        !begin_external_bus_waveform(
            write_plan, bios_write_timing, read_waveform))
        return false;
    std::uint32_t write_waveform_cycles = 0U;
    while (read_waveform.active && write_waveform_cycles < 96U) {
        if (!advance_external_bus_waveform_one_cycle(
                write_plan, bios_write_timing, read_waveform))
            return false;
        ++write_waveform_cycles;
    }
    if (read_waveform.active ||
        read_waveform.phase != ExternalBusWaveformPhase::complete ||
        read_waveform.strobe_index != 3U ||
        read_waveform.elapsed_cycles != 69U ||
        write_waveform_cycles != 69U)
        return false;

    // The DEV2 width bit selects a 16-bit device bus: a 32-bit transfer
    // has two beats. The planner records shape only, not cycle counts.
    const auto bios_16bit = decode_external_bus_timing_profile(
        0x0013343FU, 0x00031125U);
    if (bios_16bit.device_width != ExternalDeviceBusWidth::bits16 ||
        !make_external_bus_transaction_plan(bios_lw, bios_16bit, plan) ||
        plan.strobe_count != 2U ||
        plan.strobes[0].byte_offset != 0U ||
        plan.strobes[0].payload_bits != 16U ||
        plan.strobes[0].kind != ExternalBusStrobeKind::first ||
        plan.strobes[1].byte_offset != 2U ||
        plan.strobes[1].payload_bits != 16U ||
        plan.strobes[1].kind != ExternalBusStrobeKind::sequential)
        return false;

    auto halfword = bios_lw;
    halfword.transfer_width = ExternalBusTransferWidth::bits16;
    if (!make_external_bus_transaction_plan(halfword, bios_profile, plan) ||
        plan.strobe_count != 2U || plan.strobes[1].byte_offset != 1U)
        return false;

    auto byte_access = bios_lw;
    byte_access.transfer_width = ExternalBusTransferWidth::bits8;
    if (!make_external_bus_transaction_plan(byte_access, bios_16bit, plan) ||
        plan.strobe_count != 1U || plan.strobes[0].payload_bits != 8U)
        return false;

    auto sequential = bios_lw;
    sequential.continues_sequential_burst = true;
    if (!make_external_bus_transaction_plan(sequential, bios_profile, plan) ||
        plan.strobe_count != 4U)
        return false;
    for (std::uint8_t index = 0U; index < plan.strobe_count; ++index) {
        if (plan.strobes[index].kind != ExternalBusStrobeKind::sequential)
            return false;
    }

    ExternalBusWaveformState sequential_waveform{};
    if (!begin_external_bus_waveform(
            plan, bios_read_timing, sequential_waveform))
        return false;
    std::uint32_t sequential_waveform_cycles = 0U;
    while (sequential_waveform.active && sequential_waveform_cycles < 64U) {
        if (!advance_external_bus_waveform_one_cycle(
                plan, bios_read_timing, sequential_waveform))
            return false;
        ++sequential_waveform_cycles;
    }
    if (sequential_waveform.active ||
        sequential_waveform.strobe_index != 3U ||
        sequential_waveform.elapsed_cycles != 27U)
        return false;

    auto write = bios_lw;
    write.intent = ExternalBusIntent::data_write;
    write.direction = ExternalBusDirection::write;
    if (!make_external_bus_transaction_plan(write, bios_profile, plan))
        return false;
    write.direction = ExternalBusDirection::read;
    if (make_external_bus_transaction_plan(write, bios_profile, plan))
        return false;

    auto dma = bios_lw;
    dma.master = ExternalBusMaster::dma;
    dma.intent = ExternalBusIntent::dma_transfer;
    if (!make_external_bus_transaction_plan(dma, bios_profile, plan))
        return false;
    dma.master = ExternalBusMaster::cpu;
    if (make_external_bus_transaction_plan(dma, bios_profile, plan))
        return false;

    auto invalid_region = bios_lw;
    invalid_region.region = ExternalBusRegion::unknown;
    if (make_external_bus_transaction_plan(invalid_region, bios_profile, plan))
        return false;
    auto invalid_width = bios_lw;
    invalid_width.transfer_width = static_cast<ExternalBusTransferWidth>(24U);
    if (make_external_bus_transaction_plan(invalid_width, bios_profile, plan))
        return false;
    auto invalid_device_width = bios_profile;
    invalid_device_width.device_width = static_cast<ExternalDeviceBusWidth>(32U);
    if (make_external_bus_transaction_plan(bios_lw, invalid_device_width, plan))
        return false;
    auto invalid_direction = bios_lw;
    invalid_direction.direction = static_cast<ExternalBusDirection>(2U);
    if (make_external_bus_transaction_plan(invalid_direction, bios_profile, plan))
        return false;
    auto invalid_master = bios_lw;
    invalid_master.master = static_cast<ExternalBusMaster>(2U);
    if (make_external_bus_transaction_plan(invalid_master, bios_profile, plan))
        return false;
    auto invalid_region_value = bios_lw;
    invalid_region_value.region = static_cast<ExternalBusRegion>(0xFFU);
    if (make_external_bus_transaction_plan(invalid_region_value, bios_profile, plan))
        return false;

    // The isolated arbiter grants one owner at a time and only
    // re-arbitrates after an explicit transaction-boundary release.
    ExternalBusArbiterState arbiter{};
    if (!request_external_bus_cpu(arbiter) ||
        !request_external_bus_dma(arbiter, 2U, 4U) ||
        !request_external_bus_dma(arbiter, 6U, 4U) ||
        !request_external_bus_dma(arbiter, 1U, 1U))
        return false;
    if (!grant_external_bus(arbiter) ||
        arbiter.owner != ExternalBusOwner::dma || arbiter.dma_channel != 1U ||
        grant_external_bus(arbiter))
        return false;
    // A higher-priority request arriving mid-transaction cannot preempt.
    if (!request_external_bus_dma(arbiter, 0U, 0U) ||
        arbiter.owner != ExternalBusOwner::dma ||
        !release_external_bus_at_boundary(
            arbiter, ExternalBusOwner::dma, 1U) ||
        !grant_external_bus(arbiter) ||
        arbiter.owner != ExternalBusOwner::dma || arbiter.dma_channel != 0U)
        return false;
    if (!release_external_bus_at_boundary(
            arbiter, ExternalBusOwner::dma, 0U) ||
        !grant_external_bus(arbiter) ||
        arbiter.owner != ExternalBusOwner::dma || arbiter.dma_channel != 6U)
        return false;
    if (!release_external_bus_at_boundary(
            arbiter, ExternalBusOwner::dma, 6U) ||
        !grant_external_bus(arbiter) ||
        arbiter.owner != ExternalBusOwner::dma || arbiter.dma_channel != 2U)
        return false;
    if (!release_external_bus_at_boundary(
            arbiter, ExternalBusOwner::dma, 2U) ||
        !grant_external_bus(arbiter) ||
        arbiter.owner != ExternalBusOwner::cpu ||
        !release_external_bus_at_boundary(arbiter, ExternalBusOwner::cpu) ||
        grant_external_bus(arbiter))
        return false;

    ExternalBusArbiterState invalid_arbiter{};
    if (request_external_bus_dma(invalid_arbiter, 7U, 0U) ||
        request_external_bus_dma(invalid_arbiter, 0U, 8U) ||
        release_external_bus_at_boundary(
            invalid_arbiter, ExternalBusOwner::cpu))
        return false;


    // The session layer couples a granted owner to one immutable waveform,
    // then releases the arbiter only after the final waveform clock.
    ExternalBusTransactionRequest session_request{
        ExternalBusMaster::cpu, ExternalBusIntent::data_read,
        ExternalBusDirection::read, ExternalBusRegion::bios_rom,
        0xBFC00000U, 0x1FC00000U, ExternalBusTransferWidth::bits32, false};
    ExternalBusTransactionPlan session_plan{};
    ExternalBusStrobeTiming session_timing{};
    if (!make_external_bus_transaction_plan(
            session_request, bios_profile, session_plan) ||
        !make_external_bus_strobe_timing(
            bios_profile, ExternalBusDirection::read, session_timing))
        return false;

    ExternalBusArbiterState session_arbiter{};
    ExternalBusTransactionSession session{};
    if (!request_external_bus_cpu(session_arbiter) ||
        !grant_external_bus(session_arbiter) ||
        !begin_external_bus_transaction_session(
            session_arbiter, session_plan, session_timing, session))
        return false;
    // A DMA request arriving during the CPU waveform cannot preempt it.
    if (!request_external_bus_dma(session_arbiter, 2U, 0U) ||
        session_arbiter.owner != ExternalBusOwner::cpu ||
        begin_external_bus_transaction_session(
            ExternalBusArbiterState{}, session_plan, session_timing, session))
        return false;

    std::uint32_t session_clocks = 0U;
    while (session.active && session_clocks < 64U) {
        if (!advance_external_bus_transaction_session_one_cycle(
                session_arbiter, session_plan, session_timing, session))
            return false;
        ++session_clocks;
    }
    if (session.active || session_clocks == 0U ||
        session_arbiter.owner != ExternalBusOwner::none ||
        !grant_external_bus(session_arbiter) ||
        session_arbiter.owner != ExternalBusOwner::dma ||
        session_arbiter.dma_channel != 2U)
        return false;

    auto dma_session_request = session_request;
    dma_session_request.master = ExternalBusMaster::dma;
    dma_session_request.intent = ExternalBusIntent::dma_transfer;
    ExternalBusTransactionPlan dma_session_plan{};
    ExternalBusStrobeTiming dma_session_timing{};
    if (!make_external_bus_transaction_plan(
            dma_session_request, bios_profile, dma_session_plan) ||
        !make_external_bus_strobe_timing(
            bios_profile, ExternalBusDirection::read, dma_session_timing))
        return false;
    ExternalBusTransactionSession dma_session{};
    if (!begin_external_bus_transaction_session(
            session_arbiter, dma_session_plan, dma_session_timing, dma_session))
        return false;
    std::uint32_t dma_session_clocks = 0U;
    while (dma_session.active && dma_session_clocks < 64U) {
        if (!advance_external_bus_transaction_session_one_cycle(
                session_arbiter, dma_session_plan, dma_session_timing,
                dma_session))
            return false;
        ++dma_session_clocks;
    }
    if (dma_session.active || dma_session_clocks == 0U ||
        session_arbiter.owner != ExternalBusOwner::none)
        return false;

    // A mutated waveform is rejected without releasing its owner's grant.
    if (!request_external_bus_cpu(session_arbiter) ||
        !grant_external_bus(session_arbiter) ||
        !begin_external_bus_transaction_session(
            session_arbiter, session_plan, session_timing, session))
        return false;
    auto changed_session_timing = session_timing;
    ++changed_session_timing.strobe_active_cycles;
    if (advance_external_bus_transaction_session_one_cycle(
            session_arbiter, session_plan, changed_session_timing, session) ||
        session_arbiter.owner != ExternalBusOwner::cpu ||
        !session.active)
        return false;

    // The transfer shape and address identity are also immutable mid-waveform.
    auto changed_plan = session_plan;
    ++changed_plan.strobes[0].payload_bits;
    if (advance_external_bus_transaction_session_one_cycle(
            session_arbiter, changed_plan, session_timing, session) ||
        session_arbiter.owner != ExternalBusOwner::cpu ||
        !session.active)
        return false;


    // The prepared instruction request can be bound to a resolved bus
    // plan without performing a read or granting bus ownership.
    CpuMemoryLoadRequest prepared_memory_load{};
    prepared_memory_load.instruction_pc = 0x80001000U;
    prepared_memory_load.instruction_word = 0x8C080000U;
    prepared_memory_load.virtual_address = 0xBFC00000U;
    prepared_memory_load.destination_value_before = 0x12345678U;
    prepared_memory_load.destination_register = 8U;
    prepared_memory_load.transfer_bytes = 4U;
    prepared_memory_load.next_pc = 0x80001004U;
    ExternalBusTransactionPlan bridge_plan{};
    if (!make_external_bus_transaction_plan(bios_lw, bios_profile, bridge_plan))
        return false;
    CpuLoadTransactionState bridged_load{};
    if (!begin_cpu_load_transaction_from_memory_request(
            prepared_memory_load, bridge_plan, bridged_load) ||
        bridged_load.phase != CpuLoadTransactionPhase::issued ||
        bridged_load.request.virtual_address != 0xBFC00000U ||
        bridged_load.request.physical_address != 0x1FC00000U ||
        bridged_load.request.transfer_width != ExternalBusTransferWidth::bits32 ||
        bridged_load.request.destination_value_before != 0x12345678U ||
        bridged_load.request.destination_register != 8U ||
        bridged_load.sample_valid)
        return false;

    CpuMemoryLoadState pipeline_memory_state{};
    CpuLoadTransactionState pipeline_bus_state{};
    if (!begin_cpu_memory_load_pipeline(
            prepared_memory_load, bridge_plan,
            pipeline_memory_state, pipeline_bus_state) ||
        pipeline_memory_state.phase != CpuMemoryOperationPhase::issued ||
        pipeline_bus_state.phase != CpuLoadTransactionPhase::issued ||
        pipeline_memory_state.request.instruction_pc != 0x80001000U ||
        pipeline_memory_state.request.destination_value_before != 0x12345678U ||
        pipeline_bus_state.request.physical_address != 0x1FC00000U)
        return false;

    auto rejected_pipeline_request = prepared_memory_load;
    rejected_pipeline_request.virtual_address += 4U;
    CpuMemoryLoadState rejected_pipeline_memory{};
    CpuLoadTransactionState rejected_pipeline_bus{};
    if (begin_cpu_memory_load_pipeline(
            rejected_pipeline_request, bridge_plan,
            rejected_pipeline_memory, rejected_pipeline_bus) ||
        rejected_pipeline_memory.phase != CpuMemoryOperationPhase::idle ||
        rejected_pipeline_bus.phase != CpuLoadTransactionPhase::idle)
        return false;

    auto mismatched_prepared_load = prepared_memory_load;
    mismatched_prepared_load.virtual_address = 0xBFC00004U;
    CpuLoadTransactionState rejected_bridge{};
    if (begin_cpu_load_transaction_from_memory_request(
            mismatched_prepared_load, bridge_plan, rejected_bridge) ||
        rejected_bridge.phase != CpuLoadTransactionPhase::idle)
        return false;

    auto invalid_width_prepared_load = prepared_memory_load;
    invalid_width_prepared_load.transfer_bytes = 3U;
    if (begin_cpu_load_transaction_from_memory_request(
            invalid_width_prepared_load, bridge_plan, rejected_bridge) ||
        rejected_bridge.phase != CpuLoadTransactionPhase::idle)
        return false;

    // A CPU load may acquire a waveform session only when the granted
    // bus plan exactly matches its virtual/physical address and width.
    CpuLoadTransactionState session_load{};
    const CpuLoadTransactionRequest session_load_request{
        0xBFC00000U, 0x1FC00000U, 0xA5A5A5A5U, 8U,
        ExternalBusTransferWidth::bits32, false};
    ExternalBusArbiterState load_arbiter{};
    ExternalBusTransactionSession load_session{};
    if (!begin_cpu_load_transaction(session_load_request, session_load) ||
        !request_external_bus_cpu(load_arbiter) ||
        !grant_external_bus(load_arbiter) ||
        !begin_cpu_load_transaction_session(
            load_arbiter, session_plan, session_timing,
            session_load, load_session) ||
        session_load.phase != CpuLoadTransactionPhase::granted ||
        !load_session.active || load_session.owner != ExternalBusOwner::cpu ||
        session_load.sample_valid)
        return false;

    // The waveform completes and releases ownership, but does not sample the
    // peripheral or mark the load complete: sampling remains a separate gate.
    std::uint32_t load_session_clocks = 0U;
    while (load_session.active && load_session_clocks < 64U) {
        if (!advance_cpu_load_transaction_session_one_cycle(
                load_arbiter, session_plan, session_timing,
                session_load, load_session))
            return false;
        ++load_session_clocks;
    }
    if (load_session.active || load_session_clocks == 0U ||
        load_arbiter.owner != ExternalBusOwner::none ||
        session_load.phase != CpuLoadTransactionPhase::granted ||
        session_load.sample_valid)
        return false;

    // A mismatched address cannot acquire ownership or mutate either state.
    CpuLoadTransactionState mismatched_load{};
    auto mismatched_request = session_load_request;
    mismatched_request.virtual_address += 4U;
    ExternalBusArbiterState mismatched_arbiter{};
    ExternalBusTransactionSession mismatched_session{};
    if (!begin_cpu_load_transaction(mismatched_request, mismatched_load) ||
        !request_external_bus_cpu(mismatched_arbiter) ||
        !grant_external_bus(mismatched_arbiter) ||
        begin_cpu_load_transaction_session(
            mismatched_arbiter, session_plan, session_timing,
            mismatched_load, mismatched_session) ||
        mismatched_load.phase != CpuLoadTransactionPhase::issued ||
        mismatched_session.active ||
        mismatched_arbiter.owner != ExternalBusOwner::cpu)
        return false;

    // Persistent dispatcher owns the complete CPU load lifecycle. The
    // value is sampled once on the final active read strobe, the waveform is
    // still clocked to release, and architectural transform/consume follow.
    CpuLoadDispatcherState dispatcher{};
    ExternalBusArbiterState dispatcher_arbiter{};
    if (!begin_cpu_load_dispatch(
            prepared_memory_load, bridge_plan, dispatcher) ||
        !request_external_bus_cpu(dispatcher_arbiter) ||
        !grant_external_bus(dispatcher_arbiter) ||
        !start_cpu_load_dispatch_session(
            dispatcher_arbiter, bridge_plan, session_timing, dispatcher) ||
        dispatcher.memory.phase != CpuMemoryOperationPhase::pending ||
        dispatcher.bus.phase != CpuLoadTransactionPhase::granted ||
        !dispatcher.session.active)
        return false;

    bool dispatcher_sampled = false;
    std::uint32_t dispatcher_clocks = 0U;
    CpuLoadDispatcherReadProbe dispatcher_reader{0x89ABCDEFU, 0U};
    while (dispatcher.session.active && dispatcher_clocks < 64U) {
        if (!dispatcher_sampled &&
            dispatcher.session.waveform.phase ==
                ExternalBusWaveformPhase::active_strobe &&
            dispatcher.session.waveform.strobe_index + 1U ==
                dispatcher.session.waveform.strobe_count_snapshot) {
            auto stale_dispatch_plan = bridge_plan;
            ++stale_dispatch_plan.request.virtual_address;
            if (read_cpu_load_dispatch_at_active_strobe(
                    &dispatcher_reader, read_cpu_load_dispatch_probe,
                    dispatcher_arbiter, stale_dispatch_plan,
                    session_timing, dispatcher) ||
                dispatcher_reader.calls != 0U ||
                !read_cpu_load_dispatch_at_active_strobe(
                    &dispatcher_reader, read_cpu_load_dispatch_probe,
                    dispatcher_arbiter, bridge_plan,
                    session_timing, dispatcher) ||
                read_cpu_load_dispatch_at_active_strobe(
                    &dispatcher_reader, read_cpu_load_dispatch_probe,
                    dispatcher_arbiter, bridge_plan,
                    session_timing, dispatcher) ||
                dispatcher_reader.calls != 1U ||
                dispatcher.bus.sampled_value != 0x89ABCDEFU)
                return false;
            dispatcher_sampled = true;
        }
        if (!advance_cpu_load_dispatch_one_cycle(
                dispatcher_arbiter, bridge_plan, session_timing, dispatcher))
            return false;
        ++dispatcher_clocks;
    }
    if (!dispatcher_sampled || dispatcher.session.active ||
        dispatcher_arbiter.owner != ExternalBusOwner::none ||
        dispatcher.bus.phase != CpuLoadTransactionPhase::sampled ||
        !complete_cpu_load_dispatch(0x76543210U, dispatcher))
        return false;

    CpuMemoryLoadPipelineResult dispatcher_result{};
    if (!consume_cpu_load_dispatch(dispatcher, dispatcher_result) ||
        dispatcher.memory.phase != CpuMemoryOperationPhase::idle ||
        dispatcher.bus.phase != CpuLoadTransactionPhase::idle ||
        dispatcher.session.active ||
        dispatcher_result.memory.value != 0x76543210U ||
        dispatcher_result.bus.value != 0x89ABCDEFU ||
        dispatcher_result.memory.instruction_pc !=
            prepared_memory_load.instruction_pc ||
        dispatcher_result.memory.in_delay_slot)
        return false;

    // An issued request may be cancelled before the arbiter grants a session.
    CpuLoadDispatcherState unstarted_dispatcher{};
    if (!begin_cpu_load_dispatch(
            prepared_memory_load, bridge_plan, unstarted_dispatcher) ||
        !cancel_unstarted_cpu_load_dispatch(unstarted_dispatcher) ||
        unstarted_dispatcher.memory.phase != CpuMemoryOperationPhase::idle ||
        unstarted_dispatcher.bus.phase != CpuLoadTransactionPhase::idle)
        return false;

    // CPU bus-result lifecycle is separate from the architectural load delay.
    // No read may be sampled before grant or more than once.
    CpuLoadTransactionState load_transaction{};
    const CpuLoadTransactionRequest load_request{
        0x80001203U, 0x00001203U, 0xAABBCCDDU, 9U,
        ExternalBusTransferWidth::bits32, true};
    CpuLoadTransactionResult load_result{31U, 0xDEADBEEFU, 0x12345678U, false};
    
    if (sample_cpu_load_transaction(0x11223344U, load_transaction) ||
        complete_cpu_load_transaction(load_transaction) ||
        !begin_cpu_load_transaction(load_request, load_transaction) ||
        load_transaction.phase != CpuLoadTransactionPhase::issued ||
        load_transaction.request.destination_value_before != 0xAABBCCDDU ||
        load_transaction.request.virtual_address != 0x80001203U ||
        !grant_cpu_load_transaction(load_transaction) ||
        !sample_cpu_load_transaction(0x11223344U, load_transaction) ||
        load_transaction.phase != CpuLoadTransactionPhase::sampled ||
        !load_transaction.sample_valid ||
        load_transaction.sampled_value != 0x11223344U)
        return false;
    const auto sampled_snapshot = load_transaction;
    if (sample_cpu_load_transaction(0x55667788U, load_transaction) ||
        load_transaction.phase != sampled_snapshot.phase ||
        load_transaction.sampled_value != sampled_snapshot.sampled_value ||
        !complete_cpu_load_transaction(load_transaction) ||
        load_transaction.phase != CpuLoadTransactionPhase::completed ||
        !consume_cpu_load_transaction(load_transaction, load_result) ||
        load_result.destination_register != 9U ||
        load_result.value != 0x11223344U ||
        load_result.destination_value_before != 0xAABBCCDDU ||
        !load_result.merges_destination ||
        load_transaction.phase != CpuLoadTransactionPhase::idle ||
        load_transaction.sample_valid ||
        consume_cpu_load_transaction(load_transaction, load_result))
        return false;
    const auto result_before_invalid_transitions = load_result;

    // Invalid requests and out-of-order transitions fail without changing
    // either the lifecycle state or the caller's previous result.
    // $zero is a legal load destination: the bus read and its side effects
    // still occur even though architectural retirement discards the value.
    auto zero_load_request = load_request;
    zero_load_request.destination_register = 0U;
    CpuLoadTransactionState zero_load{};
    CpuLoadTransactionResult zero_result{};
    if (!begin_cpu_load_transaction(zero_load_request, zero_load) ||
        !grant_cpu_load_transaction(zero_load) ||
        !sample_cpu_load_transaction(0xFEEDBEEFU, zero_load) ||
        !complete_cpu_load_transaction(zero_load) ||
        !consume_cpu_load_transaction(zero_load, zero_result) ||
        zero_result.destination_register != 0U ||
        zero_result.value != 0xFEEDBEEFU ||
        zero_load.phase != CpuLoadTransactionPhase::idle)
        return false;

    auto invalid_load_request = load_request;
    invalid_load_request.destination_register = 32U;
    if (begin_cpu_load_transaction(invalid_load_request, load_transaction))
        return false;
    invalid_load_request = load_request;
    invalid_load_request.transfer_width = static_cast<ExternalBusTransferWidth>(24U);
    if (begin_cpu_load_transaction(invalid_load_request, load_transaction))
        return false;
    if (!begin_cpu_load_transaction(load_request, load_transaction) ||
        begin_cpu_load_transaction(load_request, load_transaction) ||
        sample_cpu_load_transaction(0xCAFEBABEU, load_transaction) ||
        complete_cpu_load_transaction(load_transaction) ||
        consume_cpu_load_transaction(load_transaction, load_result) ||
        load_result.destination_register != result_before_invalid_transitions.destination_register ||
        load_result.value != result_before_invalid_transitions.value ||
        load_result.destination_value_before != result_before_invalid_transitions.destination_value_before ||
        load_result.merges_destination != result_before_invalid_transitions.merges_destination)
        return false;
    if (!grant_cpu_load_transaction(load_transaction) ||
        !sample_cpu_load_transaction(0xCAFEBABEU, load_transaction) ||
        !complete_cpu_load_transaction(load_transaction) ||
        !consume_cpu_load_transaction(load_transaction, load_result) ||
        load_result.destination_register != 9U ||
        load_result.value != 0xCAFEBABEU ||
        !load_result.merges_destination)
        return false;
    // Cancellation is permitted only before the irreversible sample.
    // Once sampled, the raw value must survive until it is consumed.
    CpuLoadTransactionState cancelled_load{};
    CpuLoadTransactionResult retained_cancel_result{};
    if (cancel_cpu_load_transaction(cancelled_load) ||
        !begin_cpu_load_transaction(load_request, cancelled_load) ||
        !cancel_cpu_load_transaction(cancelled_load) ||
        cancelled_load.phase != CpuLoadTransactionPhase::idle ||
        cancelled_load.sample_valid ||
        !begin_cpu_load_transaction(load_request, cancelled_load) ||
        !grant_cpu_load_transaction(cancelled_load) ||
        !cancel_cpu_load_transaction(cancelled_load) ||
        cancelled_load.phase != CpuLoadTransactionPhase::idle ||
        !begin_cpu_load_transaction(load_request, cancelled_load) ||
        !grant_cpu_load_transaction(cancelled_load) ||
        !sample_cpu_load_transaction(0x13579BDFU, cancelled_load) ||
        cancel_cpu_load_transaction(cancelled_load) ||
        cancelled_load.phase != CpuLoadTransactionPhase::sampled ||
        !cancelled_load.sample_valid ||
        cancelled_load.sampled_value != 0x13579BDFU ||
        !complete_cpu_load_transaction(cancelled_load) ||
        cancel_cpu_load_transaction(cancelled_load) ||
        !consume_cpu_load_transaction(cancelled_load, retained_cancel_result) ||
        retained_cancel_result.value != 0x13579BDFU ||
        cancelled_load.phase != CpuLoadTransactionPhase::idle)
        return false;


    // Resumable load-operation contract: preserve the instruction and old
    // destination across a pending bus service, then consume one sampled value.
    CpuMemoryLoadState resumable_load{};
    const CpuMemoryLoadRequest resumable_request{
        0x80001000U, 0x8C280004U, 0x00002004U, 0xAABBCCDDU, 8U, 4U, false,
        0x80001008U, 0xCAFEBABEU, 7U, true, true};
    CpuMemoryLoadResult resumable_result{};
    if (!begin_cpu_memory_load(resumable_request, resumable_load) ||
        resumable_load.phase != CpuMemoryOperationPhase::issued ||
        !mark_cpu_memory_load_pending(resumable_load) ||
        mark_cpu_memory_load_pending(resumable_load) ||
        complete_cpu_memory_load(0x12345678U, resumable_load) == false ||
        resumable_load.phase != CpuMemoryOperationPhase::completed ||
        complete_cpu_memory_load(0x87654321U, resumable_load) ||
        !consume_cpu_memory_load(resumable_load, resumable_result) ||
        resumable_load.phase != CpuMemoryOperationPhase::idle ||
        resumable_result.instruction_pc != 0x80001000U ||
        resumable_result.instruction_word != 0x8C280004U ||
        resumable_result.virtual_address != 0x00002004U ||
        resumable_result.value != 0x12345678U ||
        resumable_result.destination_value_before != 0xAABBCCDDU ||
        resumable_result.destination_register != 8U ||
        resumable_result.merges_destination ||
        resumable_result.next_pc != 0x80001008U ||
        resumable_result.pending_load_value != 0xCAFEBABEU ||
        resumable_result.pending_load_register != 7U ||
        !resumable_result.in_delay_slot ||
        !resumable_result.pending_load_valid)
        return false;

    // LWL/LWR continuation retains the pre-load rt value, and a fault is
    // consumed separately from a completed read result.
    CpuMemoryLoadState merge_load{};
    const CpuMemoryLoadRequest merge_request{
        0x80002000U, 0x98290001U, 0x00003001U, 0x11223344U, 9U, 1U, true};
    CpuMemoryFault observed_fault = CpuMemoryFault::none;
    if (!begin_cpu_memory_load(merge_request, merge_load) ||
        !fault_cpu_memory_load(CpuMemoryFault::bus_error, merge_load) ||
        complete_cpu_memory_load(0xFFFFFFFFU, merge_load) ||
        !consume_cpu_memory_load_fault(merge_load, observed_fault) ||
        observed_fault != CpuMemoryFault::bus_error ||
        merge_load.phase != CpuMemoryOperationPhase::idle ||
        !begin_cpu_memory_load(merge_request, merge_load) ||
        !mark_cpu_memory_load_pending(merge_load) ||
        !complete_cpu_memory_load(0x55667788U, merge_load) ||
        !consume_cpu_memory_load(merge_load, resumable_result) ||
        !resumable_result.merges_destination ||
        resumable_result.destination_value_before != 0x11223344U ||
        resumable_result.value != 0x55667788U)
        return false;

    // A load to $zero remains a real memory operation; only the final
    // architectural GPR write is discarded by the interpreter.
    CpuMemoryLoadState zero_destination_load{};
    auto zero_destination_request = resumable_request;
    zero_destination_request.destination_register = 0U;
    CpuMemoryLoadResult zero_destination_result{};
    if (!begin_cpu_memory_load(zero_destination_request, zero_destination_load) ||
        !complete_cpu_memory_load(0x0BADF00DU, zero_destination_load) ||
        !consume_cpu_memory_load(zero_destination_load, zero_destination_result) ||
        zero_destination_result.destination_register != 0U ||
        zero_destination_result.value != 0x0BADF00DU ||
        zero_destination_load.phase != CpuMemoryOperationPhase::idle)
        return false;

    // Invalid architectural continuation metadata must not be captured.
    CpuMemoryLoadState invalid_context_load{};
    auto invalid_context_request = resumable_request;
    invalid_context_request.pending_load_valid = true;
    invalid_context_request.pending_load_register = 0U;
    if (begin_cpu_memory_load(invalid_context_request, invalid_context_load) ||
        invalid_context_load.phase != CpuMemoryOperationPhase::idle)
        return false;

    // Invalid widths and duplicate issue leave the previous state unchanged.
    CpuMemoryLoadState invalid_load{};
    const CpuMemoryLoadRequest invalid_request{
        0x80003000U, 0x8C2A0000U, 0x00004000U, 0U, 10U, 3U, false};
    if (begin_cpu_memory_load(invalid_request, invalid_load) ||
        invalid_load.phase != CpuMemoryOperationPhase::idle ||
        !begin_cpu_memory_load(resumable_request, invalid_load) ||
        begin_cpu_memory_load(merge_request, invalid_load) ||
        !cancel_cpu_memory_load(invalid_load) ||
        invalid_load.phase != CpuMemoryOperationPhase::idle ||
        cancel_cpu_memory_load(invalid_load))
        return false;

    CpuMemoryLoadState completed_cancel_guard{};
    if (!begin_cpu_memory_load(resumable_request, completed_cancel_guard) ||
        !complete_cpu_memory_load(0xC001D00DU, completed_cancel_guard) ||
        cancel_cpu_memory_load(completed_cancel_guard) ||
        completed_cancel_guard.phase != CpuMemoryOperationPhase::completed ||
        completed_cancel_guard.result_value != 0xC001D00DU ||
        !consume_cpu_memory_load(completed_cancel_guard, resumable_result) ||
        resumable_result.value != 0xC001D00DU)
        return false;


    // Paired pipeline progression: grant -> pending -> exactly one sample ->
    // waveform completion -> transformed architectural result -> atomic consume.
    CpuMemoryLoadState paired_memory{};
    CpuLoadTransactionState paired_bus{};
    const CpuLoadTransactionRequest paired_bus_request{
        resumable_request.virtual_address, 0x00002004U,
        resumable_request.destination_value_before,
        resumable_request.destination_register,
        ExternalBusTransferWidth::bits32,
        resumable_request.merges_destination};
    if (!begin_cpu_memory_load(resumable_request, paired_memory) ||
        !begin_cpu_load_transaction(paired_bus_request, paired_bus) ||
        !grant_cpu_load_transaction(paired_bus) ||
        !mark_cpu_memory_load_pipeline_pending(paired_memory, paired_bus) ||
        paired_memory.phase != CpuMemoryOperationPhase::pending ||
        sample_cpu_memory_load_pipeline(0x89ABCDEFU, paired_memory, paired_bus) == false ||
        paired_bus.phase != CpuLoadTransactionPhase::sampled ||
        sample_cpu_memory_load_pipeline(0x11111111U, paired_memory, paired_bus) ||
        !complete_cpu_load_transaction(paired_bus) ||
        !complete_cpu_memory_load_pipeline(0x76543210U, paired_memory, paired_bus))
        return false;

    CpuMemoryLoadPipelineResult paired_result{};
    if (!consume_cpu_memory_load_pipeline(
            paired_memory, paired_bus, paired_result) ||
        paired_memory.phase != CpuMemoryOperationPhase::idle ||
        paired_bus.phase != CpuLoadTransactionPhase::idle ||
        paired_result.memory.value != 0x76543210U ||
        paired_result.bus.value != 0x89ABCDEFU ||
        paired_result.memory.instruction_pc != resumable_request.instruction_pc ||
        paired_result.bus.destination_register != resumable_request.destination_register)
        return false;

    // Paired cancellation is safe before sampling, but must preserve both
    // halves once a read has been captured.
    CpuMemoryLoadState cancelled_pipeline_memory{};
    CpuLoadTransactionState cancelled_pipeline_bus{};
    if (!begin_cpu_memory_load(resumable_request, cancelled_pipeline_memory) ||
        !begin_cpu_load_transaction(paired_bus_request, cancelled_pipeline_bus) ||
        !cancel_cpu_memory_load_pipeline(
            cancelled_pipeline_memory, cancelled_pipeline_bus) ||
        cancelled_pipeline_memory.phase != CpuMemoryOperationPhase::idle ||
        cancelled_pipeline_bus.phase != CpuLoadTransactionPhase::idle ||
        !begin_cpu_memory_load(resumable_request, cancelled_pipeline_memory) ||
        !begin_cpu_load_transaction(paired_bus_request, cancelled_pipeline_bus) ||
        !grant_cpu_load_transaction(cancelled_pipeline_bus) ||
        !mark_cpu_memory_load_pipeline_pending(
            cancelled_pipeline_memory, cancelled_pipeline_bus) ||
        !sample_cpu_memory_load_pipeline(
            0xDEADC0DEU, cancelled_pipeline_memory, cancelled_pipeline_bus) ||
        cancel_cpu_memory_load_pipeline(
            cancelled_pipeline_memory, cancelled_pipeline_bus) ||
        cancelled_pipeline_memory.phase != CpuMemoryOperationPhase::pending ||
        cancelled_pipeline_bus.phase != CpuLoadTransactionPhase::sampled ||
        !cancelled_pipeline_bus.sample_valid ||
        !complete_cpu_load_transaction(cancelled_pipeline_bus) ||
        !complete_cpu_memory_load_pipeline(
            0xDEADC0DEU, cancelled_pipeline_memory, cancelled_pipeline_bus))
        return false;
    CpuMemoryLoadPipelineResult retained_pipeline_result{};
    if (!consume_cpu_memory_load_pipeline(
            cancelled_pipeline_memory, cancelled_pipeline_bus,
            retained_pipeline_result) ||
        retained_pipeline_result.bus.value != 0xDEADC0DEU ||
        retained_pipeline_result.memory.value != 0xDEADC0DEU)
        return false;

    // A pre-sample bus fault preserves the architectural fault while
    // discarding the uncompleted bus request; no value is fabricated.
    CpuMemoryLoadState faulted_pipeline_memory{};
    CpuLoadTransactionState faulted_pipeline_bus{};
    CpuMemoryFault pipeline_fault = CpuMemoryFault::none;
    if (!begin_cpu_memory_load(resumable_request, faulted_pipeline_memory) ||
        !begin_cpu_load_transaction(paired_bus_request, faulted_pipeline_bus) ||
        !grant_cpu_load_transaction(faulted_pipeline_bus) ||
        !mark_cpu_memory_load_pipeline_pending(
            faulted_pipeline_memory, faulted_pipeline_bus) ||
        !fault_cpu_memory_load_pipeline(
            CpuMemoryFault::bus_error,
            faulted_pipeline_memory, faulted_pipeline_bus) ||
        faulted_pipeline_memory.phase != CpuMemoryOperationPhase::faulted ||
        faulted_pipeline_bus.phase != CpuLoadTransactionPhase::idle ||
        faulted_pipeline_bus.sample_valid ||
        !consume_cpu_memory_load_fault(faulted_pipeline_memory, pipeline_fault) ||
        pipeline_fault != CpuMemoryFault::bus_error ||
        faulted_pipeline_memory.phase != CpuMemoryOperationPhase::idle)
        return false;

    // A mismatched CPU/bus pair cannot advance or partially consume either side.
    CpuMemoryLoadState mismatched_memory{};
    CpuLoadTransactionState mismatched_bus{};
    auto mismatched_bus_request = paired_bus_request;
    mismatched_bus_request.virtual_address += 4U;
    if (!begin_cpu_memory_load(resumable_request, mismatched_memory) ||
        !begin_cpu_load_transaction(mismatched_bus_request, mismatched_bus) ||
        !grant_cpu_load_transaction(mismatched_bus) ||
        mark_cpu_memory_load_pipeline_pending(mismatched_memory, mismatched_bus) ||
        mismatched_memory.phase != CpuMemoryOperationPhase::issued ||
        mismatched_bus.phase != CpuLoadTransactionPhase::granted)
        return false;


    // Composite coordinator joins decoded instruction, memory request and
    // bus transaction. It rejects mismatched identity without partial issue.
    CpuLoadExecutionState execution{};
    CpuLoadExecutionRequest execution_request{};
    execution_request.instruction = decode(0x8C670004U);
    execution_request.instruction_pc = 0x80004000U;
    execution_request.next_pc = 0x80004004U;
    execution_request.rs_value = 0x1F000000U;
    execution_request.rt_value = 0x11223344U;
    execution_request.effective_address = 0x1F000004U;
    execution_request.memory.instruction_pc = execution_request.instruction_pc;
    execution_request.memory.instruction_word = execution_request.instruction.raw;
    execution_request.memory.virtual_address = execution_request.effective_address;
    execution_request.memory.destination_value_before = execution_request.rt_value;
    execution_request.memory.destination_register = 7U;
    execution_request.memory.transfer_bytes = 4U;
    execution_request.memory.next_pc = execution_request.next_pc;

    ExternalBusTransactionRequest execution_bus_request{};
    execution_bus_request.master = ExternalBusMaster::cpu;
    execution_bus_request.intent = ExternalBusIntent::data_read;
    execution_bus_request.direction = ExternalBusDirection::read;
    execution_bus_request.region = ExternalBusRegion::expansion_1;
    execution_bus_request.virtual_address = execution_request.effective_address;
    execution_bus_request.physical_address = execution_request.effective_address;
    execution_bus_request.transfer_width = ExternalBusTransferWidth::bits32;
    ExternalBusTimingProfile execution_profile{};
    execution_profile.device_width = ExternalDeviceBusWidth::bits16;
    ExternalBusTransactionPlan execution_plan{};
    if (!make_external_bus_transaction_plan(
            execution_bus_request, execution_profile, execution_plan))
        return false;

    auto mismatched_execution_request = execution_request;
    mismatched_execution_request.memory.destination_register = 8U;
    if (begin_cpu_load_execution(
            mismatched_execution_request, execution_plan, execution) ||
        execution.instruction.phase != CpuInstructionContinuationPhase::idle ||
        execution.dispatch.memory.phase != CpuMemoryOperationPhase::idle ||
        execution.dispatch.bus.phase != CpuLoadTransactionPhase::idle ||
        !begin_cpu_load_execution(execution_request, execution_plan, execution) ||
        !cpu_load_execution_is_coherent(execution))
        return false;

    auto invalid_issued_execution = execution;
    invalid_issued_execution.dispatch.memory.phase = CpuMemoryOperationPhase::pending;
    if (cpu_load_execution_is_coherent(invalid_issued_execution)) return false;

    auto invalid_phase_execution = execution;
    invalid_phase_execution.dispatch.bus.phase = CpuLoadTransactionPhase::sampled;
    invalid_phase_execution.dispatch.bus.sample_valid = true;
    if (cpu_load_execution_is_coherent(invalid_phase_execution)) return false;

    ExternalBusArbiterState execution_arbiter{};
    execution_arbiter.owner = ExternalBusOwner::cpu;
    ExternalBusStrobeTiming execution_timing{};
    execution_timing.direction = ExternalBusDirection::read;
    execution_timing.chip_select_setup_cycles = 1U;
    execution_timing.strobe_active_cycles = 1U;
    if (!start_cpu_load_execution(
            execution_arbiter, execution_plan, execution_timing, execution) ||
        !cpu_load_execution_is_coherent(execution))
        return false;
    auto invalid_granted_execution = execution;
    invalid_granted_execution.dispatch.memory.phase = CpuMemoryOperationPhase::issued;
    if (cpu_load_execution_is_coherent(invalid_granted_execution)) return false;
    const auto active_execution_snapshot = execution;
    if (reset_cpu_load_execution_after_bus_reset(
            execution_arbiter, execution) ||
        execution.instruction.phase != active_execution_snapshot.instruction.phase ||
        !execution.dispatch.session.active)
        return false;

    // Walk the waveform to the final read strobe, then sample exactly once.
    for (unsigned cycle = 0U;
         cycle < 16U &&
             (execution.dispatch.session.waveform.phase !=
                  ExternalBusWaveformPhase::active_strobe ||
              execution.dispatch.session.waveform.strobe_index + 1U !=
                  execution.dispatch.session.waveform.strobe_count_snapshot);
         ++cycle) {
        if (!advance_cpu_load_execution_one_cycle(
                execution_arbiter, execution_plan, execution_timing, execution))
            return false;
    }
    CpuLoadDispatcherReadProbe execution_probe{0xA1B2C3D4U, 0U};
    if (execution.dispatch.session.waveform.phase !=
            ExternalBusWaveformPhase::active_strobe ||
        !read_cpu_load_execution_at_active_strobe(
            &execution_probe, read_cpu_load_dispatch_probe,
            execution_arbiter, execution_plan, execution_timing, execution) ||
        execution_probe.calls != 1U ||
        !execution.instruction.sample_valid ||
        execution.instruction.sampled_value != 0xA1B2C3D4U ||
        read_cpu_load_execution_at_active_strobe(
            &execution_probe, read_cpu_load_dispatch_probe,
            execution_arbiter, execution_plan, execution_timing, execution) ||
        execution_probe.calls != 1U ||
        !cpu_load_execution_is_coherent(execution))
        return false;
    auto invalid_sampled_execution = execution;
    invalid_sampled_execution.instruction.sample_valid = false;
    if (cpu_load_execution_is_coherent(invalid_sampled_execution)) return false;

    for (unsigned cycle = 0U;
         cycle < 16U && execution.dispatch.session.active;
         ++cycle) {
        if (!advance_cpu_load_execution_one_cycle(
                execution_arbiter, execution_plan, execution_timing, execution))
            return false;
    }
    if (execution.dispatch.session.active ||
        !complete_cpu_load_execution(0xA1B2C3D4U, execution) ||
        !cpu_load_execution_is_coherent(execution))
        return false;
    auto invalid_completed_execution = execution;
    invalid_completed_execution.dispatch.session.active = true;
    if (cpu_load_execution_is_coherent(invalid_completed_execution)) return false;

    CpuMemoryLoadPipelineResult execution_result{};
    if (!consume_cpu_load_execution(execution_result, execution) ||
        !execution.result_consumed ||
        execution_result.memory.instruction_pc != execution_request.instruction_pc ||
        execution_result.memory.instruction_word != execution_request.instruction.raw ||
        execution_result.memory.destination_register != 7U ||
        execution_result.memory.value != 0xA1B2C3D4U ||
        execution.instruction.result_value != 0xA1B2C3D4U ||
        !cpu_load_execution_is_coherent(execution))
        return false;
    auto invalid_consumed_execution = execution;
    invalid_consumed_execution.instruction.result_valid = false;
    if (cpu_load_execution_is_coherent(invalid_consumed_execution) ||
        !retire_cpu_load_execution(execution) ||
        execution.instruction.phase != CpuInstructionContinuationPhase::idle)
        return false;

    CpuLoadExecutionState reset_execution{};
    if (!begin_cpu_load_execution(
            execution_request, execution_plan, reset_execution) ||
        !cpu_load_execution_is_coherent(reset_execution) ||
        !reset_cpu_load_execution_after_bus_reset(
            execution_arbiter, reset_execution) ||
        reset_execution.instruction.phase != CpuInstructionContinuationPhase::idle ||
        reset_execution.dispatch.memory.phase != CpuMemoryOperationPhase::idle ||
        reset_execution.dispatch.bus.phase != CpuLoadTransactionPhase::idle)
        return false;

    // Shared clock advances bus and HI/LO once per cycle, then syncs IRQ.
    CpuSharedClockScheduler clock_scheduler{};
    CpuClockBusProbe clock_bus{};
    CpuClockCpuProbe clock_cpu{};
    std::array<std::uint8_t, 9U> clock_events{};
    std::uint32_t clock_event_count = 0U;
    clock_bus.events = &clock_events;
    clock_bus.event_count = &clock_event_count;
    clock_cpu.events = &clock_events;
    clock_cpu.event_count = &clock_event_count;
    std::uint32_t irq_syncs = 0U;
    if (!clock_scheduler.advance_cycles(
            clock_bus, clock_cpu, 3U, [&]() noexcept {
                if (clock_bus.cycles != clock_cpu.cycles) return;
                ++irq_syncs;
                if (clock_event_count < clock_events.size())
                    clock_events[clock_event_count] = 3U;
                ++clock_event_count;
            }) ||
        clock_bus.cycles != 3U || clock_cpu.cycles != 3U ||
        irq_syncs != 3U || clock_event_count != clock_events.size() ||
        clock_events != std::array<std::uint8_t, 9U>{
            1U, 2U, 3U, 1U, 2U, 3U, 1U, 2U, 3U} ||
        clock_scheduler.ledger().total_cycles != 3U ||
        clock_scheduler.ledger().bus_cycles != 3U ||
        clock_scheduler.ledger().hilo_cycles != 3U ||
        clock_scheduler.ledger().irq_sync_points != 3U)
        return false;
    if (!clock_scheduler.advance_cycles(
            clock_bus, clock_cpu, 0U, [&]() noexcept { ++irq_syncs; }) ||
        irq_syncs != 3U)
        return false;
    // Cycles belonging to a newly-started MULT/DIV advance peripherals and
    // IRQ state but must not consume the operation's newly-created HI/LO latency.
    CpuSharedClockScheduler start_clock_scheduler{};
    CpuClockBusProbe start_clock_bus{};
    std::array<std::uint8_t, 9U> start_clock_events{};
    std::uint32_t start_clock_event_count = 0U;
    start_clock_bus.events = &start_clock_events;
    start_clock_bus.event_count = &start_clock_event_count;
    std::uint32_t start_irq_syncs = 0U;
    if (!start_clock_scheduler.advance_bus_cycles(
            start_clock_bus, 3U, [&]() noexcept {
                ++start_irq_syncs;
                if (start_clock_event_count < start_clock_events.size())
                    start_clock_events[start_clock_event_count] = 3U;
                ++start_clock_event_count;
            }) ||
        start_clock_bus.cycles != 3U || start_irq_syncs != 3U ||
        start_clock_event_count != 6U ||
        start_clock_events != std::array<std::uint8_t, 9U>{
            1U, 3U, 1U, 3U, 1U, 3U, 0U, 0U, 0U} ||
        start_clock_scheduler.ledger().total_cycles != 3U ||
        start_clock_scheduler.ledger().bus_cycles != 3U ||
        start_clock_scheduler.ledger().hilo_cycles != 0U ||
        start_clock_scheduler.ledger().irq_sync_points != 3U)
        return false;

    clock_scheduler.reset_ledger();
    if (clock_scheduler.ledger().total_cycles != 0U ||
        clock_scheduler.ledger().bus_cycles != 0U ||
        clock_scheduler.ledger().hilo_cycles != 0U ||
        clock_scheduler.ledger().irq_sync_points != 0U)
        return false;

    return true;
}
