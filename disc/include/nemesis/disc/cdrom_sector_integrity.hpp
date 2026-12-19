#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace nemesis::disc {

enum class CdromSectorKind : std::uint8_t { mode1, mode2_form1, mode2_form2 };
enum class CdromSectorIntegrity : std::uint8_t {
    valid, invalid_size, invalid_sync, wrong_mode, invalid_subheader,
    form2_not_supported, edc_mismatch, reserved_bytes_nonzero, ecc_mismatch
};

namespace detail {
[[nodiscard]] constexpr auto make_edc_table() noexcept
    -> std::array<std::uint32_t, 256U> {
    std::array<std::uint32_t, 256U> table{};
    for (std::uint32_t i = 0U; i < 256U; ++i) {
        auto value = i;
        for (unsigned bit = 0U; bit < 8U; ++bit)
            value = (value >> 1U) ^ ((value & 1U) != 0U ? 0xD8018001U : 0U);
        table[i] = value;
    }
    return table;
}
inline constexpr auto edc_table = make_edc_table();

[[nodiscard]] constexpr auto make_ecc_forward() noexcept
    -> std::array<std::uint8_t, 256U> {
    std::array<std::uint8_t, 256U> table{};
    for (unsigned i = 0U; i < 256U; ++i) {
        auto value = static_cast<unsigned>(i << 1U);
        if ((i & 0x80U) != 0U) value ^= 0x11DU;
        table[i] = static_cast<std::uint8_t>(value);
    }
    return table;
}
inline constexpr auto ecc_forward = make_ecc_forward();

[[nodiscard]] constexpr auto make_ecc_backward() noexcept
    -> std::array<std::uint8_t, 256U> {
    std::array<std::uint8_t, 256U> table{};
    for (unsigned i = 0U; i < 256U; ++i)
        table[i ^ ecc_forward[i]] = static_cast<std::uint8_t>(i);
    return table;
}
inline constexpr auto ecc_backward = make_ecc_backward();

[[nodiscard]] inline auto edc(std::span<const std::uint8_t> bytes) noexcept
    -> std::uint32_t {
    std::uint32_t value = 0U;
    for (const auto byte : bytes)
        value = (value >> 8U) ^ edc_table[(value ^ byte) & 0xFFU];
    return value;
}

[[nodiscard]] inline auto ecc_compute(
    std::span<const std::uint8_t> source,
    unsigned major_count, unsigned minor_count,
    unsigned major_mult, unsigned minor_inc,
    std::span<std::uint8_t> destination) noexcept -> bool {
    const auto size = major_count * minor_count;
    if (source.size() < size || destination.size() < major_count * 2U)
        return false;
    for (unsigned major = 0U; major < major_count; ++major) {
        auto index = (major >> 1U) * major_mult + (major & 1U);
        std::uint8_t a = 0U;
        std::uint8_t b = 0U;
        for (unsigned minor = 0U; minor < minor_count; ++minor) {
            const auto value = source[index];
            index += minor_inc;
            if (index >= size) index -= size;
            a ^= value;
            b ^= value;
            a = ecc_forward[a];
        }
        a = static_cast<std::uint8_t>(ecc_backward[ecc_forward[a] ^ b]);
        destination[major] = a;
        destination[major + major_count] = static_cast<std::uint8_t>(a ^ b);
    }
    return true;
}
} // namespace detail

[[nodiscard]] inline auto validate_cdrom_sector(
    std::span<const std::uint8_t> sector,
    CdromSectorKind kind) noexcept -> CdromSectorIntegrity {
    if (sector.size() != 2352U) return CdromSectorIntegrity::invalid_size;
    if (sector[0] != 0U || sector[11] != 0U)
        return CdromSectorIntegrity::invalid_sync;
    for (std::size_t i = 1U; i < 11U; ++i)
        if (sector[i] != 0xFFU) return CdromSectorIntegrity::invalid_sync;

    if (sector[15] != (kind == CdromSectorKind::mode1 ? 1U : 2U))
        return CdromSectorIntegrity::wrong_mode;
    if (kind == CdromSectorKind::mode2_form1 ||
        kind == CdromSectorKind::mode2_form2) {
        for (std::size_t i = 0U; i < 4U; ++i)
            if (sector[16U + i] != sector[20U + i])
                return CdromSectorIntegrity::invalid_subheader;
        const bool form2 = (sector[18] & 0x20U) != 0U;
        if (form2 != (kind == CdromSectorKind::mode2_form2))
            return CdromSectorIntegrity::invalid_subheader;
        const auto edc_offset = form2 ? 2348U : 2072U;
        const auto edc_length = form2 ? 2332U : 2056U;
        const auto stored_edc =
            static_cast<std::uint32_t>(sector[edc_offset]) |
            (static_cast<std::uint32_t>(sector[edc_offset + 1U]) << 8U) |
            (static_cast<std::uint32_t>(sector[edc_offset + 2U]) << 16U) |
            (static_cast<std::uint32_t>(sector[edc_offset + 3U]) << 24U);
        if (detail::edc(sector.subspan(16U, edc_length)) != stored_edc)
            return CdromSectorIntegrity::edc_mismatch;
        if (form2) return CdromSectorIntegrity::valid;
    } else {
        if (detail::edc(sector.first(2064U)) !=
            (static_cast<std::uint32_t>(sector[2064]) |
             (static_cast<std::uint32_t>(sector[2065]) << 8U) |
             (static_cast<std::uint32_t>(sector[2066]) << 16U) |
             (static_cast<std::uint32_t>(sector[2067]) << 24U)))
            return CdromSectorIntegrity::edc_mismatch;
        for (std::size_t i = 2068U; i < 2076U; ++i)
            if (sector[i] != 0U)
                return CdromSectorIntegrity::reserved_bytes_nonzero;
    }

    std::array<std::uint8_t, 2340U> ecc_source{};
    for (std::size_t i = 0U; i < ecc_source.size(); ++i)
        ecc_source[i] = sector[12U + i];
    if (kind == CdromSectorKind::mode2_form1)
        for (std::size_t i = 0U; i < 4U; ++i) ecc_source[i] = 0U;

    std::array<std::uint8_t, 172U> expected_p{};
    std::array<std::uint8_t, 104U> expected_q{};
    if (!detail::ecc_compute(ecc_source, 86U, 24U, 2U, 86U, expected_p))
        return CdromSectorIntegrity::ecc_mismatch;
    for (std::size_t i = 0U; i < expected_p.size(); ++i)
        if (sector[2076U + i] != expected_p[i])
            return CdromSectorIntegrity::ecc_mismatch;
    if (!detail::ecc_compute(ecc_source, 52U, 43U, 86U, 88U, expected_q))
        return CdromSectorIntegrity::ecc_mismatch;
    for (std::size_t i = 0U; i < expected_q.size(); ++i)
        if (sector[2248U + i] != expected_q[i])
            return CdromSectorIntegrity::ecc_mismatch;
    return CdromSectorIntegrity::valid;
}

[[nodiscard]] inline auto validate_cdrom_mode2_2336(
    std::span<const std::uint8_t> sector) noexcept -> CdromSectorIntegrity {
    if (sector.size() != 2336U) return CdromSectorIntegrity::invalid_size;
    if (sector.size() < 8U) return CdromSectorIntegrity::invalid_size;
    for (std::size_t i = 0U; i < 4U; ++i)
        if (sector[i] != sector[4U + i])
            return CdromSectorIntegrity::invalid_subheader;
    if ((sector[2] & 0x20U) != 0U) {
        const auto stored_edc =
            static_cast<std::uint32_t>(sector[2332U]) |
            (static_cast<std::uint32_t>(sector[2333U]) << 8U) |
            (static_cast<std::uint32_t>(sector[2334U]) << 16U) |
            (static_cast<std::uint32_t>(sector[2335U]) << 24U);
        return detail::edc(sector.first(2332U)) == stored_edc
            ? CdromSectorIntegrity::valid : CdromSectorIntegrity::edc_mismatch;
    }
    std::array<std::uint8_t, 2352U> expanded{};
    for (std::size_t i = 1U; i < 11U; ++i) expanded[i] = 0xFFU;
    expanded[15] = 2U;
    for (std::size_t i = 0U; i < sector.size(); ++i)
        expanded[16U + i] = sector[i];
    return validate_cdrom_sector(expanded, CdromSectorKind::mode2_form1);
}

} // namespace nemesis::disc
