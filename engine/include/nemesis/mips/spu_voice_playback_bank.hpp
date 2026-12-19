#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <nemesis/mips/spu_ram.hpp>
#include <nemesis/mips/spu_voice_playback.hpp>
#include <nemesis/mips/spu_voice_registers.hpp>
#include <nemesis/mips/spu_volume_sweep.hpp>

namespace nemesis::mips {

struct SpuStereoSample {
    std::int16_t left{};
    std::int16_t right{};
};

struct SpuStereoMix {
    std::int32_t left{};
    std::int32_t right{};
};

struct SpuCaptureVoiceSamples {
    std::int16_t voice1{};
    std::int16_t voice3{};
};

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

    // Main-volume registers are independent left/right volume envelopes.
    auto set_main_volume_registers(
        std::uint16_t left, std::uint16_t right) noexcept -> void {
        main_volume_left_register_ = left;
        main_volume_right_register_ = right;
    }

    [[nodiscard]] auto main_volume_left_level() const noexcept -> std::int32_t {
        return main_volume_left_sweep_.level();
    }

    [[nodiscard]] auto main_volume_right_level() const noexcept -> std::int32_t {
        return main_volume_right_sweep_.level();
    }

    [[nodiscard]] auto render_stereo(
        SpuVoiceRegisterBank& registers,
        SpuCaptureVoiceSamples* capture = nullptr,
        std::int16_t cd_left = 0, std::int16_t cd_right = 0,
        std::uint16_t cd_volume_left = 0U,
        std::uint16_t cd_volume_right = 0U,
        SpuStereoSample* reverb_send = nullptr,
        std::uint32_t reverb_send_mask = 0U,
        bool cd_reverb_enabled = false,
        SpuStereoMix* pre_main_mix = nullptr) noexcept -> SpuStereoSample {
        std::int32_t left = 0;
        std::int32_t right = 0;
        std::int32_t reverb_left = 0;
        std::int32_t reverb_right = 0;
        for (std::size_t i = 0U; i < voice_count; ++i) {
            const auto sample = static_cast<std::int32_t>(players_[i].render_sample());
            if (capture != nullptr) {
                if (i == 0U) capture->voice1 = static_cast<std::int16_t>(sample);
                if (i == 2U) capture->voice3 = static_cast<std::int16_t>(sample);
            }
            registers.set_current_envelope(i, players_[i].envelope_level());
            const auto* voice = registers.voice(i);
            if (voice == nullptr) continue;
            const auto left_volume = left_sweeps_[i].tick(voice->volume_left);
            const auto right_volume = right_sweeps_[i].tick(voice->volume_right);
            const auto voice_left = sample * left_volume / 32768;
            const auto voice_right = sample * right_volume / 32768;
            left += voice_left;
            right += voice_right;
            if ((reverb_send_mask & (std::uint32_t{1U} << i)) != 0U) {
                reverb_left += voice_left;
                reverb_right += voice_right;
            }
        }

        const auto cd_left_mixed =
            static_cast<std::int32_t>(cd_left) * decode_direct_volume(cd_volume_left) / 32768;
        const auto cd_right_mixed =
            static_cast<std::int32_t>(cd_right) * decode_direct_volume(cd_volume_right) / 32768;
        left += cd_left_mixed;
        right += cd_right_mixed;
        if (cd_reverb_enabled) {
            reverb_left += cd_left_mixed;
            reverb_right += cd_right_mixed;
        }
        if (reverb_send != nullptr) {
            reverb_send->left = static_cast<std::int16_t>(
                std::clamp(reverb_left, -32768, 32767));
            reverb_send->right = static_cast<std::int16_t>(
                std::clamp(reverb_right, -32768, 32767));
        }
        if (pre_main_mix != nullptr)
            *pre_main_mix = {left, right};
        const auto main_left = main_volume_left_sweep_.tick(main_volume_left_register_);
        const auto main_right = main_volume_right_sweep_.tick(main_volume_right_register_);
        left = left * main_left / 32768;
        right = right * main_right / 32768;
        return {
            static_cast<std::int16_t>(std::clamp(left, -32768, 32767)),
            static_cast<std::int16_t>(std::clamp(right, -32768, 32767))
        };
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
        for (auto& sweep : left_sweeps_) sweep.reset();
        for (auto& sweep : right_sweeps_) sweep.reset();
        main_volume_left_register_ = 0x3FFFU;
        main_volume_right_register_ = 0x3FFFU;
        main_volume_left_sweep_.reset();
        main_volume_right_sweep_.reset();
    }

private:
    [[nodiscard]] static auto decode_direct_volume(std::uint16_t value) noexcept -> std::int32_t {
        auto level = static_cast<std::int32_t>(value & 0x7FFFU);
        if ((level & 0x4000) != 0) level -= 0x8000;
        return level * 2;
    }

    template <std::size_t... Indices>
    [[nodiscard]] static auto make_players(
        SpuRam& ram, std::index_sequence<Indices...>) noexcept
        -> std::array<SpuVoicePlayback, sizeof...(Indices)> {
        return {{(static_cast<void>(Indices), SpuVoicePlayback{ram})...}};
    }

    std::array<SpuVoicePlayback, voice_count> players_;
    std::array<SpuVolumeSweep, voice_count> left_sweeps_{};
    std::array<SpuVolumeSweep, voice_count> right_sweeps_{};
    std::uint16_t main_volume_left_register_{0x3FFFU};
    std::uint16_t main_volume_right_register_{0x3FFFU};
    SpuVolumeSweep main_volume_left_sweep_{};
    SpuVolumeSweep main_volume_right_sweep_{};
};

} // namespace nemesis::mips
