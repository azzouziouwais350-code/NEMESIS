#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// This is a deterministic transaction-shape description, not a timing model.
// Delay nibbles and COM fields are preserved as register values; no cycle
// formula or sampling/commit edge is inferred here.
enum class ExternalBusMaster : std::uint8_t { cpu, dma };
enum class ExternalBusIntent : std::uint8_t {
    instruction_fetch,
    data_read,
    data_write,
    cache_refill,
    dma_transfer
};
enum class ExternalBusDirection : std::uint8_t { read, write };
enum class ExternalBusRegion : std::uint8_t {
    bios_rom,
    expansion_1,
    expansion_2,
    expansion_3,
    unknown
};
enum class ExternalBusTransferWidth : std::uint8_t {
    bits8 = 8U,
    bits16 = 16U,
    bits32 = 32U
};
enum class ExternalDeviceBusWidth : std::uint8_t {
    bits8 = 8U,
    bits16 = 16U
};
enum class ExternalBusComPhase : std::uint8_t {
    com0_recovery = 0U,
    com1_hold = 1U,
    com2_floating_release = 2U,
    com3_pre_strobe = 3U
};
enum class ExternalBusStrobeKind : std::uint8_t { first, sequential };

struct ExternalBusTimingProfile final {
    std::uint32_t dev_delay_raw{};
    std::uint32_t com_delay_raw{};
    std::uint8_t write_delay_field{};
    std::uint8_t read_delay_field{};
    std::uint8_t com_phase_enable_mask{};
    std::uint8_t region_size_field{};
    ExternalDeviceBusWidth device_width{ExternalDeviceBusWidth::bits8};
    std::array<std::uint8_t, 4U> com_phase_delay_fields{};

    [[nodiscard]] constexpr auto com_phase_enabled(
        ExternalBusComPhase phase) const noexcept -> bool {
        const auto index = static_cast<std::uint8_t>(phase);
        return index < 4U &&
            (com_phase_enable_mask & (std::uint8_t{1U} << index)) != 0U;
    }
};

[[nodiscard]] constexpr auto decode_external_bus_timing_profile(
    std::uint32_t dev_delay, std::uint32_t com_delay) noexcept
    -> ExternalBusTimingProfile {
    return ExternalBusTimingProfile{
        dev_delay,
        com_delay,
        static_cast<std::uint8_t>(dev_delay & 0x0FU),
        static_cast<std::uint8_t>((dev_delay >> 4U) & 0x0FU),
        static_cast<std::uint8_t>((dev_delay >> 8U) & 0x0FU),
        static_cast<std::uint8_t>((dev_delay >> 16U) & 0x1FU),
        (dev_delay & (1U << 12U)) != 0U
            ? ExternalDeviceBusWidth::bits16
            : ExternalDeviceBusWidth::bits8,
        {
            static_cast<std::uint8_t>(com_delay & 0x0FU),
            static_cast<std::uint8_t>((com_delay >> 4U) & 0x0FU),
            static_cast<std::uint8_t>((com_delay >> 8U) & 0x0FU),
            static_cast<std::uint8_t>((com_delay >> 12U) & 0x0FU)
        }
    };
}

// COM1 (hold) is a write-side phase; COM2 (floating release) is a
// read-side phase. COM0 recovery and COM3 pre-strobe can apply to either
// direction when enabled in DEVn_DELAY. This selection intentionally does
// not combine phase durations into a guessed aggregate cycle count.
struct ExternalBusPhaseSelection final {
    ExternalBusDirection direction{ExternalBusDirection::read};
    std::uint8_t enabled_mask{};
    std::array<std::uint8_t, 4U> delay_cycles{};

    [[nodiscard]] constexpr auto enabled(
        ExternalBusComPhase phase) const noexcept -> bool {
        const auto index = static_cast<std::uint8_t>(phase);
        return index < 4U &&
            (enabled_mask & (std::uint8_t{1U} << index)) != 0U;
    }

    [[nodiscard]] constexpr auto cycles(
        ExternalBusComPhase phase) const noexcept -> std::uint8_t {
        const auto index = static_cast<std::uint8_t>(phase);
        return index < 4U ? delay_cycles[index] : 0U;
    }
};

[[nodiscard]] constexpr auto select_external_bus_phases(
    const ExternalBusTimingProfile& profile,
    ExternalBusDirection direction) noexcept -> ExternalBusPhaseSelection {
    const auto valid_direction =
        direction == ExternalBusDirection::read ||
        direction == ExternalBusDirection::write;
    if (!valid_direction) return {};
    auto mask = static_cast<std::uint8_t>(
        profile.com_phase_enable_mask &
        ((std::uint8_t{1U} << 0U) | (std::uint8_t{1U} << 3U)));
    if (direction == ExternalBusDirection::write) {
        mask = static_cast<std::uint8_t>(
            mask | (profile.com_phase_enable_mask & (std::uint8_t{1U} << 1U)));
    } else {
        mask = static_cast<std::uint8_t>(
            mask | (profile.com_phase_enable_mask & (std::uint8_t{1U} << 2U)));
    }
    return ExternalBusPhaseSelection{direction, mask, profile.com_phase_delay_fields};
}

// A waveform fragment for one device-width strobe. This deliberately
// exposes signal phases rather than collapsing them into a single access
// latency: the CPU-side issue/retirement overhead is not part of this value.
struct ExternalBusStrobeTiming final {
    ExternalBusDirection direction{ExternalBusDirection::read};
    std::uint8_t access_delay_field{};
    std::uint8_t chip_select_setup_cycles{1U};
    std::uint8_t pre_strobe_delay_cycles{};
    std::uint8_t strobe_active_cycles{};
    std::uint8_t post_strobe_release_cycles{};
    std::uint8_t inter_strobe_gap_cycles{1U};
    std::uint8_t post_write_recovery_cycles{};
};

[[nodiscard]] constexpr auto make_external_bus_strobe_timing(
    const ExternalBusTimingProfile& profile,
    ExternalBusDirection direction,
    ExternalBusStrobeTiming& output) noexcept -> bool {
    if (direction != ExternalBusDirection::read &&
        direction != ExternalBusDirection::write)
        return false;

    const auto phases = select_external_bus_phases(profile, direction);
    const auto access_delay = direction == ExternalBusDirection::read
        ? profile.read_delay_field : profile.write_delay_field;
    const auto pre_strobe = static_cast<std::uint8_t>(
        phases.enabled(ExternalBusComPhase::com3_pre_strobe)
            ? phases.cycles(ExternalBusComPhase::com3_pre_strobe) : 0U);
    const auto base_strobe_cycles = static_cast<std::uint8_t>(access_delay + 1U);
    const auto shortened = static_cast<std::uint8_t>(
        pre_strobe >= base_strobe_cycles
            ? 1U : base_strobe_cycles - pre_strobe);
    const auto release_phase = direction == ExternalBusDirection::read
        ? ExternalBusComPhase::com2_floating_release
        : ExternalBusComPhase::com1_hold;
    const auto release_cycles = static_cast<std::uint8_t>(
        phases.enabled(release_phase) ? phases.cycles(release_phase) : 0U);
    const auto recovery_enabled =
        phases.enabled(ExternalBusComPhase::com0_recovery);
    const auto recovery_cycles = static_cast<std::uint8_t>(
        recovery_enabled
            ? phases.cycles(ExternalBusComPhase::com0_recovery) : 1U);
    const auto pre_strobe_gap = static_cast<std::uint8_t>(
        phases.enabled(ExternalBusComPhase::com3_pre_strobe) ? 1U : 0U);
    // With COM0 enabled, a read floating-release or write hold interval
    // also includes the one-cycle strobe setup gap between device units.
    // Without COM0, the default one-cycle recovery already supplies that
    // gap; COM2/COM1 is simply added to it.
    const auto phase_setup_gap =
        recovery_enabled && release_cycles != 0U &&
        !phases.enabled(ExternalBusComPhase::com3_pre_strobe)
            ? std::uint8_t{1U} : std::uint8_t{0U};

    ExternalBusStrobeTiming timing{};
    timing.direction = direction;
    timing.access_delay_field = access_delay;
    timing.chip_select_setup_cycles = 1U;
    timing.pre_strobe_delay_cycles = pre_strobe;
    timing.strobe_active_cycles = shortened;
    timing.post_strobe_release_cycles = release_cycles;
    timing.inter_strobe_gap_cycles = static_cast<std::uint8_t>(
        recovery_cycles + release_cycles + pre_strobe_gap + phase_setup_gap);
    timing.post_write_recovery_cycles = direction == ExternalBusDirection::write
        ? recovery_cycles : std::uint8_t{0U};
    output = timing;
    return true;
}

// Read-side estimate from the published 1ST/SEQ approximation. The
// reference explicitly warns that the COM0 contribution to 1ST is imperfect
// and that uncached execution can add 0..4 cycles. Keep that overhead explicit
// rather than silently folding a guessed value into the bus schedule.
struct ExternalBusReadTimingEstimate final {
    std::uint8_t first_access_cycles{};
    std::uint8_t sequential_access_cycles{};
    std::uint8_t access_count{};
    std::uint8_t uncached_execution_overhead{};
    std::uint16_t total_cycles{};
    bool uses_approximate_reference_formula{true};
};

[[nodiscard]] constexpr auto make_external_bus_read_timing_estimate(
    const ExternalBusTimingProfile& profile,
    ExternalBusTransferWidth transfer_width,
    std::uint8_t uncached_execution_overhead,
    ExternalBusReadTimingEstimate& output) noexcept -> bool {
    const auto transfer_bits = static_cast<std::uint8_t>(transfer_width);
    const auto device_bits = static_cast<std::uint8_t>(profile.device_width);
    if ((transfer_bits != 8U && transfer_bits != 16U && transfer_bits != 32U) ||
        (device_bits != 8U && device_bits != 16U) ||
        uncached_execution_overhead > 4U)
        return false;

    // The published equation is an approximation. Signed intermediates are
    // required because an enabled COM0 with a zero nibble contributes -1.
    std::int32_t first = 0;
    std::int32_t sequential = 0;
    std::int32_t minimum = 0;
    const auto phases = select_external_bus_phases(
        profile, ExternalBusDirection::read);
    if (phases.enabled(ExternalBusComPhase::com0_recovery)) {
        const auto recovery = static_cast<std::int32_t>(
            phases.cycles(ExternalBusComPhase::com0_recovery));
        first += recovery - 1;
        sequential += recovery - 1;
    }
    if (phases.enabled(ExternalBusComPhase::com2_floating_release)) {
        const auto floating = static_cast<std::int32_t>(
            phases.cycles(ExternalBusComPhase::com2_floating_release));
        first += floating;
        sequential += floating;
    }
    if (phases.enabled(ExternalBusComPhase::com3_pre_strobe))
        minimum = phases.cycles(ExternalBusComPhase::com3_pre_strobe);

    if (first < 6) ++first;
    const auto access_time = static_cast<std::int32_t>(profile.read_delay_field);
    first += access_time + 2;
    sequential += access_time + 2;
    first = first < minimum + 6 ? minimum + 6 : first;
    sequential = sequential < minimum + 2 ? minimum + 2 : sequential;

    const auto access_count = static_cast<std::uint8_t>(
        (transfer_bits + device_bits - 1U) / device_bits);
    const auto total = first + sequential * (access_count - 1) +
        static_cast<std::int32_t>(uncached_execution_overhead);
    if (first < 0 || sequential < 0 || total < 0 ||
        first > 255 || sequential > 255 || total > 65535)
        return false;

    output = ExternalBusReadTimingEstimate{
        static_cast<std::uint8_t>(first),
        static_cast<std::uint8_t>(sequential),
        access_count,
        uncached_execution_overhead,
        static_cast<std::uint16_t>(total),
        true
    };
    return true;
}

struct ExternalBusTransactionRequest final {
    ExternalBusMaster master{ExternalBusMaster::cpu};
    ExternalBusIntent intent{ExternalBusIntent::data_read};
    ExternalBusDirection direction{ExternalBusDirection::read};
    ExternalBusRegion region{ExternalBusRegion::unknown};
    std::uint32_t virtual_address{};
    std::uint32_t physical_address{};
    ExternalBusTransferWidth transfer_width{ExternalBusTransferWidth::bits8};
    // True when this request follows an already granted sequential burst.
    bool continues_sequential_burst{};
};

struct ExternalBusStrobe final {
    std::uint8_t byte_offset{};
    std::uint8_t payload_bits{};
    ExternalBusStrobeKind kind{ExternalBusStrobeKind::first};
};

struct ExternalBusTransactionPlan final {
    ExternalBusTransactionRequest request{};
    ExternalBusTimingProfile profile{};
    std::array<ExternalBusStrobe, 4U> strobes{};
    std::uint8_t strobe_count{};
};

// A deterministic clock-stepper for the already-derived waveform fragment.
// It does not arbitrate ownership, access memory, sample/commit data, or model
// CPU issue/retirement. It is intentionally not the live PS1 bus executor.
enum class ExternalBusWaveformPhase : std::uint8_t {
    idle,
    chip_select_setup,
    pre_strobe,
    active_strobe,
    post_strobe_release,
    inter_strobe_gap,
    post_write_recovery,
    complete
};

struct ExternalBusWaveformState final {
    ExternalBusWaveformPhase phase{ExternalBusWaveformPhase::idle};
    std::uint8_t strobe_index{};
    std::uint8_t strobe_count_snapshot{};
    ExternalBusDirection direction_snapshot{ExternalBusDirection::read};
    ExternalBusStrobeTiming timing_snapshot{};
    ExternalBusTransactionRequest request_snapshot{};
    std::array<ExternalBusStrobe, 4U> strobes_snapshot{};
    std::uint32_t remaining_phase_cycles{};
    std::uint32_t elapsed_cycles{};
    bool active{};
};

[[nodiscard]] constexpr auto external_bus_strobe_timing_matches(
    const ExternalBusStrobeTiming& lhs,
    const ExternalBusStrobeTiming& rhs) noexcept -> bool {
    return lhs.direction == rhs.direction &&
        lhs.access_delay_field == rhs.access_delay_field &&
        lhs.chip_select_setup_cycles == rhs.chip_select_setup_cycles &&
        lhs.pre_strobe_delay_cycles == rhs.pre_strobe_delay_cycles &&
        lhs.strobe_active_cycles == rhs.strobe_active_cycles &&
        lhs.post_strobe_release_cycles == rhs.post_strobe_release_cycles &&
        lhs.inter_strobe_gap_cycles == rhs.inter_strobe_gap_cycles &&
        lhs.post_write_recovery_cycles == rhs.post_write_recovery_cycles;
}

[[nodiscard]] constexpr auto begin_external_bus_waveform(
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    ExternalBusWaveformState& output) noexcept -> bool {
    if (plan.strobe_count == 0U || plan.strobe_count > plan.strobes.size() ||
        timing.direction != plan.request.direction ||
        (timing.direction != ExternalBusDirection::read &&
         timing.direction != ExternalBusDirection::write) ||
        timing.chip_select_setup_cycles == 0U ||
        timing.strobe_active_cycles == 0U)
        return false;

    for (std::uint8_t i = 0U; i < plan.strobe_count; ++i) {
        if ((plan.strobes[i].payload_bits != 8U &&
             plan.strobes[i].payload_bits != 16U) ||
            (i == 0U && !plan.request.continues_sequential_burst &&
             plan.strobes[i].kind != ExternalBusStrobeKind::first) ||
            (i == 0U && plan.request.continues_sequential_burst &&
             plan.strobes[i].kind != ExternalBusStrobeKind::sequential) ||
            (i != 0U && plan.strobes[i].kind != ExternalBusStrobeKind::sequential))
            return false;
    }

    ExternalBusWaveformState state{};
    state.phase = ExternalBusWaveformPhase::chip_select_setup;
    state.strobe_count_snapshot = plan.strobe_count;
    state.direction_snapshot = timing.direction;
    state.timing_snapshot = timing;
    state.request_snapshot = plan.request;
    state.strobes_snapshot = plan.strobes;
    state.remaining_phase_cycles = timing.chip_select_setup_cycles;
    state.active = true;
    output = state;
    return true;
}

// Consumes exactly one waveform clock. Zero-length optional phases are skipped
// without consuming a clock. False means the waveform is already complete.
[[nodiscard]] constexpr auto advance_external_bus_waveform_one_cycle(
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    ExternalBusWaveformState& state) noexcept -> bool {
    // A transaction uses the timing and transfer shape captured at begin.
    // Reject caller-side mutation before consuming a clock or changing state.
    if (!state.active || state.phase == ExternalBusWaveformPhase::complete ||
        state.remaining_phase_cycles == 0U ||
        plan.strobe_count != state.strobe_count_snapshot ||
        plan.request.master != state.request_snapshot.master ||
        plan.request.intent != state.request_snapshot.intent ||
        plan.request.direction != state.request_snapshot.direction ||
        plan.request.region != state.request_snapshot.region ||
        plan.request.virtual_address != state.request_snapshot.virtual_address ||
        plan.request.physical_address != state.request_snapshot.physical_address ||
        plan.request.transfer_width != state.request_snapshot.transfer_width ||
        plan.request.continues_sequential_burst !=
            state.request_snapshot.continues_sequential_burst ||
        plan.strobes[0].byte_offset != state.strobes_snapshot[0].byte_offset ||
        plan.strobes[0].payload_bits != state.strobes_snapshot[0].payload_bits ||
        plan.strobes[0].kind != state.strobes_snapshot[0].kind ||
        plan.strobes[1].byte_offset != state.strobes_snapshot[1].byte_offset ||
        plan.strobes[1].payload_bits != state.strobes_snapshot[1].payload_bits ||
        plan.strobes[1].kind != state.strobes_snapshot[1].kind ||
        plan.strobes[2].byte_offset != state.strobes_snapshot[2].byte_offset ||
        plan.strobes[2].payload_bits != state.strobes_snapshot[2].payload_bits ||
        plan.strobes[2].kind != state.strobes_snapshot[2].kind ||
        plan.strobes[3].byte_offset != state.strobes_snapshot[3].byte_offset ||
        plan.strobes[3].payload_bits != state.strobes_snapshot[3].payload_bits ||
        plan.strobes[3].kind != state.strobes_snapshot[3].kind ||
        timing.direction != state.direction_snapshot ||
        !external_bus_strobe_timing_matches(timing, state.timing_snapshot))
        return false;

    --state.remaining_phase_cycles;
    ++state.elapsed_cycles;
    if (state.remaining_phase_cycles != 0U) return true;

    for (;;) {
        switch (state.phase) {
        case ExternalBusWaveformPhase::chip_select_setup:
            state.phase = ExternalBusWaveformPhase::pre_strobe;
            state.remaining_phase_cycles = timing.pre_strobe_delay_cycles;
            break;
        case ExternalBusWaveformPhase::pre_strobe:
            state.phase = ExternalBusWaveformPhase::active_strobe;
            state.remaining_phase_cycles = timing.strobe_active_cycles;
            break;
        case ExternalBusWaveformPhase::active_strobe:
            state.phase = ExternalBusWaveformPhase::post_strobe_release;
            state.remaining_phase_cycles = timing.post_strobe_release_cycles;
            break;
        case ExternalBusWaveformPhase::post_strobe_release:
            if (static_cast<std::uint8_t>(state.strobe_index + 1U) < plan.strobe_count) {
                state.phase = ExternalBusWaveformPhase::inter_strobe_gap;
                state.remaining_phase_cycles = timing.inter_strobe_gap_cycles;
            } else if (timing.direction == ExternalBusDirection::write &&
                       timing.post_write_recovery_cycles != 0U) {
                state.phase = ExternalBusWaveformPhase::post_write_recovery;
                state.remaining_phase_cycles = timing.post_write_recovery_cycles;
            } else {
                state.phase = ExternalBusWaveformPhase::complete;
                state.active = false;
                state.remaining_phase_cycles = 0U;
                return true;
            }
            break;
        case ExternalBusWaveformPhase::inter_strobe_gap:
            ++state.strobe_index;
            state.phase = ExternalBusWaveformPhase::pre_strobe;
            state.remaining_phase_cycles = timing.pre_strobe_delay_cycles;
            break;
        case ExternalBusWaveformPhase::post_write_recovery:
            state.phase = ExternalBusWaveformPhase::complete;
            state.active = false;
            state.remaining_phase_cycles = 0U;
            return true;
        case ExternalBusWaveformPhase::idle:
        case ExternalBusWaveformPhase::complete:
            state.active = false;
            state.remaining_phase_cycles = 0U;
            return true;
        }
        if (state.remaining_phase_cycles != 0U) return true;
    }
}

[[nodiscard]] constexpr auto is_valid_external_bus_region(
    ExternalBusRegion region) noexcept -> bool {
    switch (region) {
    case ExternalBusRegion::bios_rom:
    case ExternalBusRegion::expansion_1:
    case ExternalBusRegion::expansion_2:
    case ExternalBusRegion::expansion_3:
        return true;
    case ExternalBusRegion::unknown:
        return false;
    }
    return false;
}

// A caller supplies the currently active physical windows. Keeping the base
// and size explicit avoids assuming that expansion hardware uses BIOS defaults.
struct ExternalBusRegionWindow final {
    ExternalBusRegion region{ExternalBusRegion::unknown};
    std::uint32_t base_address{};
    std::uint32_t size_bytes{};
    bool enabled{};
};

// Converts the DEVn_DELAY address-line count into a byte window size.
// Region-specific maxima prevent impossible configurations from being treated
// as valid windows. The caller still supplies the active region base address.
[[nodiscard]] constexpr auto external_bus_region_size_bytes(
    const ExternalBusTimingProfile& profile,
    ExternalBusRegion region,
    std::uint32_t& output) noexcept -> bool {
    std::uint8_t maximum_address_bits = 0U;
    switch (region) {
    case ExternalBusRegion::expansion_1: maximum_address_bits = 0x17U; break;
    case ExternalBusRegion::expansion_2: maximum_address_bits = 0x0DU; break;
    case ExternalBusRegion::expansion_3: maximum_address_bits = 0x15U; break;
    case ExternalBusRegion::bios_rom: maximum_address_bits = 0x16U; break;
    case ExternalBusRegion::unknown: return false;
    default: return false;
    }
    if (profile.region_size_field > maximum_address_bits) return false;
    output = std::uint32_t{1U} << profile.region_size_field;
    return true;
}

[[nodiscard]] constexpr auto is_power_of_two(std::uint32_t value) noexcept -> bool {
    return value != 0U && (value & (value - 1U)) == 0U;
}

// Resolves a physical address only when exactly one configured window matches.
// Invalid or overlapping windows fail closed and leave output unchanged.
// Address translation (KUSEG/KSEG0/KSEG1) is deliberately the caller's job.
[[nodiscard]] constexpr auto decode_external_bus_region(
    std::uint32_t physical_address,
    const std::array<ExternalBusRegionWindow, 4U>& windows,
    ExternalBusRegion& output) noexcept -> bool {
    bool found = false;
    ExternalBusRegion resolved = ExternalBusRegion::unknown;
    for (const auto& window : windows) {
        if (!window.enabled) continue;
        if (!is_valid_external_bus_region(window.region) ||
            !is_power_of_two(window.size_bytes) ||
            (window.base_address & (window.size_bytes - 1U)) != 0U)
            return false;
        if (physical_address < window.base_address ||
            physical_address - window.base_address >= window.size_bytes)
            continue;
        if (found) return false;
        found = true;
        resolved = window.region;
    }
    if (!found) return false;
    output = resolved;
    return true;
}

// Builds the four CPU-visible expansion/BIOS windows from the memory-control
// register snapshot. DEV0's base is size-aligned; DEV8 is only decoded at its
// documented fixed address; DEV1 and BIOS use fixed physical bases. This is a
// pure snapshot helper: callers must retain the returned array for any
// transaction already in flight.
[[nodiscard]] constexpr auto make_external_bus_region_windows(
    std::uint32_t dev0_base_register,
    std::uint32_t dev8_base_register,
    const ExternalBusTimingProfile& dev0_profile,
    const ExternalBusTimingProfile& dev1_profile,
    const ExternalBusTimingProfile& bios_profile,
    const ExternalBusTimingProfile& dev8_profile,
    std::array<ExternalBusRegionWindow, 4U>& output) noexcept -> bool {
    constexpr std::uint32_t dev1_base = 0x1FA00000U;
    constexpr std::uint32_t dev8_base = 0x1F802000U;
    constexpr std::uint32_t bios_base = 0x1FC00000U;

    std::uint32_t dev0_size = 0U;
    std::uint32_t dev1_size = 0U;
    std::uint32_t bios_size = 0U;
    std::uint32_t dev8_size = 0U;
    if (!external_bus_region_size_bytes(
            dev0_profile, ExternalBusRegion::expansion_1, dev0_size) ||
        !external_bus_region_size_bytes(
            dev1_profile, ExternalBusRegion::expansion_3, dev1_size) ||
        !external_bus_region_size_bytes(
            bios_profile, ExternalBusRegion::bios_rom, bios_size) ||
        !external_bus_region_size_bytes(
            dev8_profile, ExternalBusRegion::expansion_2, dev8_size))
        return false;

    const auto dev0_low = dev0_base_register & 0x00FFFFFFU;
    const auto aligned_dev0_low = dev0_low & ~(dev0_size - 1U);
    const auto dev0_base = 0x1F000000U | aligned_dev0_low;
    const bool dev8_enabled =
        (dev8_base_register & 0x00FFFFFFU) == 0x00802000U;

    const std::array<ExternalBusRegionWindow, 4U> windows{{
        {ExternalBusRegion::expansion_1, dev0_base, dev0_size, true},
        {ExternalBusRegion::expansion_2, dev8_base, dev8_size, dev8_enabled},
        {ExternalBusRegion::expansion_3, dev1_base, dev1_size, true},
        {ExternalBusRegion::bios_rom, bios_base, bios_size, true}
    }};
    output = windows;
    return true;
}

[[nodiscard]] constexpr auto external_bus_intent_matches_direction(
    ExternalBusIntent intent, ExternalBusDirection direction) noexcept -> bool {
    switch (intent) {
    case ExternalBusIntent::instruction_fetch:
    case ExternalBusIntent::data_read:
    case ExternalBusIntent::cache_refill:
        return direction == ExternalBusDirection::read;
    case ExternalBusIntent::data_write:
        return direction == ExternalBusDirection::write;
    case ExternalBusIntent::dma_transfer:
        return true;
    }
    return false;
}

// Builds only the width/burst shape. Device lane selection for accesses
// narrower than the configured device bus, COM timing arithmetic, and actual
// bus ownership remain executor responsibilities and are intentionally absent.
[[nodiscard]] constexpr auto make_external_bus_transaction_plan(
    const ExternalBusTransactionRequest& request,
    const ExternalBusTimingProfile& profile,
    ExternalBusTransactionPlan& output) noexcept -> bool {
    const auto transfer_bits =
        static_cast<std::uint8_t>(request.transfer_width);
    const auto device_bits = static_cast<std::uint8_t>(profile.device_width);
    const bool valid_direction =
        request.direction == ExternalBusDirection::read ||
        request.direction == ExternalBusDirection::write;
    const bool valid_master =
        request.master == ExternalBusMaster::cpu ||
        request.master == ExternalBusMaster::dma;
    if ((transfer_bits != 8U && transfer_bits != 16U && transfer_bits != 32U) ||
        (device_bits != 8U && device_bits != 16U) ||
        !is_valid_external_bus_region(request.region) ||
        !valid_direction || !valid_master ||
        !external_bus_intent_matches_direction(request.intent, request.direction))
        return false;
    if ((request.master == ExternalBusMaster::dma) !=
        (request.intent == ExternalBusIntent::dma_transfer))
        return false;

    ExternalBusTransactionPlan plan{};
    plan.request = request;
    plan.profile = profile;
    const auto beat_count = static_cast<std::uint8_t>(
        (transfer_bits + device_bits - 1U) / device_bits);
    if (beat_count == 0U || beat_count > plan.strobes.size()) return false;

    std::uint8_t remaining_bits = transfer_bits;
    std::uint8_t byte_offset = 0U;
    for (std::uint8_t index = 0U; index < beat_count; ++index) {
        const auto payload_bits = remaining_bits < device_bits
            ? remaining_bits : device_bits;
        const auto kind = index == 0U && !request.continues_sequential_burst
            ? ExternalBusStrobeKind::first
            : ExternalBusStrobeKind::sequential;
        plan.strobes[index] = ExternalBusStrobe{
            byte_offset, payload_bits, kind
        };
        remaining_bits = static_cast<std::uint8_t>(remaining_bits - payload_bits);
        byte_offset = static_cast<std::uint8_t>(byte_offset + payload_bits / 8U);
    }
    if (remaining_bits != 0U) return false;
    plan.strobe_count = beat_count;
    output = plan;
    return true;
}

enum class ExternalBusOwner : std::uint8_t { none, cpu, dma };

struct ExternalBusArbiterRequest final {
    bool cpu_pending{};
    std::array<bool, 7U> dma_pending{};
    std::array<std::uint8_t, 7U> dma_priority{};
};

struct ExternalBusArbiterState final {
    ExternalBusArbiterRequest requests{};
    ExternalBusOwner owner{ExternalBusOwner::none};
    std::uint8_t dma_channel{0xFFU};
};

// Requests are latched until granted. DMA priority uses the PS1 DPCR
// convention: lower numeric priority wins; equal priorities prefer the
// higher channel number. CPU is considered only when no DMA request is ready.
// This isolated arbiter does not know device readiness or timing.
[[nodiscard]] constexpr auto request_external_bus_cpu(
    ExternalBusArbiterState& state) noexcept -> bool {
    if (state.requests.cpu_pending) return false;
    state.requests.cpu_pending = true;
    return true;
}

[[nodiscard]] constexpr auto request_external_bus_dma(
    ExternalBusArbiterState& state,
    std::uint8_t channel,
    std::uint8_t priority) noexcept -> bool {
    if (channel >= state.requests.dma_pending.size() || priority > 7U ||
        state.requests.dma_pending[channel])
        return false;
    state.requests.dma_pending[channel] = true;
    state.requests.dma_priority[channel] = priority;
    return true;
}

// A grant is stable until the current owner explicitly releases at a
// transaction boundary. No request can preempt an in-flight transaction.
[[nodiscard]] constexpr auto grant_external_bus(
    ExternalBusArbiterState& state) noexcept -> bool {
    if (state.owner != ExternalBusOwner::none) return false;
    std::uint8_t selected = 0xFFU;
    for (std::uint8_t channel = 0U;
         channel < state.requests.dma_pending.size(); ++channel) {
        if (!state.requests.dma_pending[channel]) continue;
        if (selected == 0xFFU ||
            state.requests.dma_priority[channel] <
                state.requests.dma_priority[selected] ||
            (state.requests.dma_priority[channel] ==
                 state.requests.dma_priority[selected] &&
             channel > selected))
            selected = channel;
    }
    if (selected != 0xFFU) {
        state.requests.dma_pending[selected] = false;
        state.owner = ExternalBusOwner::dma;
        state.dma_channel = selected;
        return true;
    }
    if (state.requests.cpu_pending) {
        state.requests.cpu_pending = false;
        state.owner = ExternalBusOwner::cpu;
        state.dma_channel = 0xFFU;
        return true;
    }
    return false;
}

[[nodiscard]] constexpr auto release_external_bus_at_boundary(
    ExternalBusArbiterState& state,
    ExternalBusOwner owner,
    std::uint8_t dma_channel = 0xFFU) noexcept -> bool {
    if (state.owner != owner || owner == ExternalBusOwner::none ||
        (owner == ExternalBusOwner::dma && state.dma_channel != dma_channel) ||
        (owner == ExternalBusOwner::cpu && dma_channel != 0xFFU))
        return false;
    state.owner = ExternalBusOwner::none;
    state.dma_channel = 0xFFU;
    return true;
}


// A transaction session couples the isolated arbiter grant to the waveform
// sequencer. It performs no memory access or peripheral work; its only runtime
// effect is to retain exclusive ownership until the waveform boundary.
struct ExternalBusTransactionSession final {
    ExternalBusWaveformState waveform{};
    ExternalBusOwner owner{ExternalBusOwner::none};
    std::uint8_t dma_channel{0xFFU};
    bool active{};
};

[[nodiscard]] constexpr auto external_bus_session_matches_owner(
    const ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionSession& session) noexcept -> bool {
    return session.active && arbiter.owner == session.owner &&
        (session.owner == ExternalBusOwner::cpu
            ? session.dma_channel == 0xFFU && arbiter.dma_channel == 0xFFU
            : session.owner == ExternalBusOwner::dma &&
                session.dma_channel < arbiter.requests.dma_pending.size() &&
                arbiter.dma_channel == session.dma_channel);
}

// Begin only after grant_external_bus() has selected an owner. The plan's
// master must agree with that owner; DMA plans must explicitly identify a DMA
// transfer. Failure leaves the caller's session unchanged.
[[nodiscard]] constexpr auto begin_external_bus_transaction_session(
    const ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    ExternalBusTransactionSession& output) noexcept -> bool {
    if (arbiter.owner == ExternalBusOwner::none) return false;
    if ((arbiter.owner == ExternalBusOwner::cpu &&
         (arbiter.dma_channel != 0xFFU ||
          plan.request.master != ExternalBusMaster::cpu ||
          plan.request.intent == ExternalBusIntent::dma_transfer)) ||
        (arbiter.owner == ExternalBusOwner::dma &&
         (arbiter.dma_channel >= arbiter.requests.dma_pending.size() ||
          plan.request.master != ExternalBusMaster::dma ||
          plan.request.intent != ExternalBusIntent::dma_transfer)) ||
        (arbiter.owner != ExternalBusOwner::cpu &&
         arbiter.owner != ExternalBusOwner::dma))
        return false;

    ExternalBusTransactionSession session{};
    session.owner = arbiter.owner;
    session.dma_channel = arbiter.dma_channel;
    if (!begin_external_bus_waveform(plan, timing, session.waveform))
        return false;
    session.active = true;
    output = session;
    return true;
}

// One successful call consumes exactly one waveform clock. The arbiter is
// released automatically at the final waveform boundary, ready for the
// caller to re-arbitrate. A rejected/mutated waveform keeps ownership intact.
[[nodiscard]] constexpr auto advance_external_bus_transaction_session_one_cycle(
    ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    ExternalBusTransactionSession& session) noexcept -> bool {
    if (!external_bus_session_matches_owner(arbiter, session)) return false;
    if (!advance_external_bus_waveform_one_cycle(
            plan, timing, session.waveform))
        return false;
    if (session.waveform.phase == ExternalBusWaveformPhase::complete) {
        if (!release_external_bus_at_boundary(
                arbiter, session.owner, session.dma_channel))
            return false;
        session.active = false;
    }
    return true;
}


} // namespace nemesis::mips
