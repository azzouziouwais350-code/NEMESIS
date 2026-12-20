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

} // namespace nemesis::mips
