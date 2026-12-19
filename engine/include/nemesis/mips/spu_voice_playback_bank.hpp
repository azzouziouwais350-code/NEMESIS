#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <nemesis/mips/spu_ram.hpp>
#include <nemesis/mips/spu_voice_playback.hpp>
#include <nemesis/mips/spu_voice_registers.hpp>

namespace nemesis::mips {

class SpuVoicePlaybackBank final {
public:
    static constexpr std::size_t voice_count = SpuVoiceRegisterBank::voice_count;

    explicit SpuVoicePlaybackBank(SpuRam& ram) noexcept
        : players_(make_players(ram, std::make_index_sequence<voice_count>{})) {}

    auto apply_key_commands(SpuVoiceRegisterBank& registers) noexcept -> void {
        const auto key_off = registers.key_off_mask();
        const auto key_on = registers.key_on_mask();
        for (std::size_t i = 0U; i < voice_count; ++i) {
            const auto bit = std::uint32_t{1U} << i;
            if ((key_off & bit) != 0U) players_[i].key_off();
            if ((key_on & bit) != 0U) {
                if (const auto* voice = registers.voice(i); voice != nullptr) {
                    (void)players_[i].key_on(*voice);
                    registers.set_current_envelope(i, players_[i].envelope_level());
                }
            }
        }
        registers.clear_key_off_mask(key_off);
        registers.clear_key_on_mask(key_on);
    }

    [[nodiscard]] auto render_mono() noexcept -> std::int16_t {
        std::int32_t mixed = 0;
        for (auto& player : players_) mixed += player.render_sample();
        return static_cast<std::int16_t>(std::clamp(mixed, -32768, 32767));
    }

    [[nodiscard]] auto render_mono(SpuVoiceRegisterBank& registers) noexcept
        -> std::int16_t {
        std::int32_t mixed = 0;
        for (std::size_t i = 0U; i < voice_count; ++i) {
            mixed += players_[i].render_sample();
            registers.set_current_envelope(i, players_[i].envelope_level());
        }
        return static_cast<std::int16_t>(std::clamp(mixed, -32768, 32767));
    }

    [[nodiscard]] auto playing(std::size_t voice) const noexcept -> bool {
        return voice < voice_count && players_[voice].playing();
    }

    [[nodiscard]] auto endx_mask() const noexcept -> std::uint32_t {
        std::uint32_t result = 0U;
        for (std::size_t i = 0U; i < voice_count; ++i)
            if (players_[i].endx()) result |= std::uint32_t{1U} << i;
        return result;
    }

    auto reset() noexcept -> void {
        for (auto& player : players_) player.reset();
    }

private:
    template <std::size_t... Indices>
    [[nodiscard]] static auto make_players(
        SpuRam& ram, std::index_sequence<Indices...>) noexcept
        -> std::array<SpuVoicePlayback, sizeof...(Indices)> {
        return {{(static_cast<void>(Indices), SpuVoicePlayback{ram})...}};
    }

    std::array<SpuVoicePlayback, voice_count> players_;
};

} // namespace nemesis::mips
