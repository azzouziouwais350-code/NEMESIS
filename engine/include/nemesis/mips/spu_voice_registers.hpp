#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace nemesis::mips {

struct SpuVoiceRegisters {
    std::uint16_t volume_left{};
    std::uint16_t volume_right{};
    std::uint16_t pitch{};
    std::uint16_t start_address{};
    std::uint16_t adsr1{};
    std::uint16_t adsr2{};
    std::uint16_t current_envelope{};
    std::uint16_t repeat_address{};
};

// Raw storage for the 24 voice register slots and key masks. ENVX is updated
// by the playback coordinator after each synthesized output tick.
class SpuVoiceRegisterBank final {
public:
    static constexpr std::size_t voice_count = 24U;
    static constexpr std::uint32_t voice_register_stride = 0x10U;
    static constexpr std::uint32_t voice_register_bytes = 0x10U;
    static constexpr std::uint32_t key_mask = 0x00FFFFFFU;

    enum class Register : std::uint8_t {
        volume_left = 0x0U, volume_right = 0x2U, pitch = 0x4U,
        start_address = 0x6U, adsr1 = 0x8U, adsr2 = 0xAU,
        current_envelope = 0xCU, repeat_address = 0xEU
    };

    [[nodiscard]] auto read(std::size_t voice, std::uint32_t offset) const noexcept
        -> std::optional<std::uint16_t> {
        if (voice >= voice_count || offset > 0x0EU || (offset & 1U) != 0U)
            return std::nullopt;
        const auto& r = voices_[voice];
        switch (static_cast<Register>(offset)) {
        case Register::volume_left: return r.volume_left;
        case Register::volume_right: return r.volume_right;
        case Register::pitch: return r.pitch;
        case Register::start_address: return r.start_address;
        case Register::adsr1: return r.adsr1;
        case Register::adsr2: return r.adsr2;
        case Register::current_envelope: return r.current_envelope;
        case Register::repeat_address: return r.repeat_address;
        }
        return std::nullopt;
    }

    auto write(std::size_t voice, std::uint32_t offset, std::uint16_t value) noexcept
        -> bool {
        if (voice >= voice_count || offset > 0x0EU || (offset & 1U) != 0U)
            return false;
        auto& r = voices_[voice];
        switch (static_cast<Register>(offset)) {
        case Register::volume_left: r.volume_left = value; break;
        case Register::volume_right: r.volume_right = value; break;
        case Register::pitch: r.pitch = value; break;
        case Register::start_address: r.start_address = value; break;
        case Register::adsr1: r.adsr1 = value; break;
        case Register::adsr2: r.adsr2 = value; break;
        case Register::current_envelope: return false; // ENVX is hardware read-only.
        case Register::repeat_address: r.repeat_address = value; break;
        }
        return true;
    }

    auto set_current_envelope(std::size_t voice, std::uint16_t value) noexcept -> void {
        if (voice < voice_count) voices_[voice].current_envelope = value;
    }

    [[nodiscard]] auto voice(std::size_t index) const noexcept -> const SpuVoiceRegisters* {
        return index < voice_count ? &voices_[index] : nullptr;
    }

    auto write_key_on_low(std::uint16_t value) noexcept -> void {
        key_on_ = (key_on_ & 0x00FF0000U) | value;
    }
    auto write_key_on_high(std::uint16_t value) noexcept -> void {
        key_on_ = (key_on_ & 0x0000FFFFU) |
            ((static_cast<std::uint32_t>(value) & 0x00FFU) << 16U);
    }
    auto write_key_off_low(std::uint16_t value) noexcept -> void {
        key_off_ = (key_off_ & 0x00FF0000U) | value;
    }
    auto write_key_off_high(std::uint16_t value) noexcept -> void {
        key_off_ = (key_off_ & 0x0000FFFFU) |
            ((static_cast<std::uint32_t>(value) & 0x00FFU) << 16U);
    }

    [[nodiscard]] auto key_on_mask() const noexcept -> std::uint32_t { return key_on_ & key_mask; }
    [[nodiscard]] auto key_off_mask() const noexcept -> std::uint32_t { return key_off_ & key_mask; }
    auto clear_key_on_mask(std::uint32_t mask) noexcept -> void { key_on_ &= ~(mask & key_mask); }
    auto clear_key_off_mask(std::uint32_t mask) noexcept -> void { key_off_ &= ~(mask & key_mask); }

    auto reset() noexcept -> void {
        voices_ = {};
        key_on_ = 0U;
        key_off_ = 0U;
    }

private:
    std::array<SpuVoiceRegisters, voice_count> voices_{};
    std::uint32_t key_on_{};
    std::uint32_t key_off_{};
};

} // namespace nemesis::mips
