#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include <nemesis/mips/spu_adpcm_decoder.hpp>
#include <nemesis/mips/spu_gaussian_interpolator.hpp>
#include <nemesis/mips/spu_adsr.hpp>
#include <nemesis/mips/spu_ram.hpp>
#include <nemesis/mips/spu_voice_registers.hpp>

namespace nemesis::mips {

// One ADPCM voice cursor with Gaussian interpolation and a software ADSR envelope.
// Sweep volume, IRQ, PMON, noise and reverb remain outside this primitive.
class SpuVoicePlayback final {
public:
    static constexpr std::uint32_t pitch_one = 0x1000U;
    static constexpr std::uint32_t maximum_pitch = 0x4000U;

    explicit SpuVoicePlayback(SpuRam& ram) noexcept : ram_(ram) {}

    auto key_on(const SpuVoiceRegisters& registers) noexcept -> bool {
        pitch_ = registers.pitch > maximum_pitch ? maximum_pitch : registers.pitch;
        current_address_ = static_cast<std::uint32_t>(registers.start_address) * 8U;
        repeat_address_ = current_address_;
        phase_ = 0U;
        sample_index_ = 0U;
        endx_ = false;
        source_ended_ = false;
        decoder_.reset();
        previous_samples_ = {};
        envelope_.start(registers.adsr1, registers.adsr2);
        playing_ = pitch_ != 0U;
        return playing_ && load_block();
    }

    // KOFF starts the envelope release; it does not immediately mute the voice.
    auto key_off() noexcept -> void {
        if (playing_) envelope_.key_off();
    }

    auto reset() noexcept -> void {
        decoder_.reset();
        block_ = {};
        previous_samples_ = {};
        envelope_.reset();
        current_address_ = 0U;
        repeat_address_ = 0U;
        phase_ = 0U;
        pitch_ = 0U;
        sample_index_ = 0U;
        playing_ = false;
        endx_ = false;
        source_ended_ = false;
    }

    auto set_pitch(std::uint16_t pitch) noexcept -> void {
        pitch_ = pitch > maximum_pitch ? maximum_pitch : pitch;
    }

    [[nodiscard]] auto playing() const noexcept -> bool { return playing_; }
    [[nodiscard]] auto endx() const noexcept -> bool { return endx_; }
    [[nodiscard]] auto current_address() const noexcept -> std::uint32_t { return current_address_; }
    [[nodiscard]] auto repeat_address() const noexcept -> std::uint32_t { return repeat_address_; }
    [[nodiscard]] auto sample_index() const noexcept -> std::size_t { return sample_index_; }
    [[nodiscard]] auto envelope_level() const noexcept -> std::uint16_t {
        return envelope_.envelope();
    }
    [[nodiscard]] auto envelope_phase() const noexcept -> SpuAdsrPhase {
        return envelope_.phase();
    }

    [[nodiscard]] auto render_sample() noexcept -> std::int16_t {
        if (!playing_) return 0;

        const auto source = source_ended_ ? std::int16_t{0} : interpolate_source();
        const auto level = envelope_.tick();
        if (envelope_.phase() == SpuAdsrPhase::off) {
            playing_ = false;
            return 0;
        }

        const auto scaled = static_cast<std::int32_t>(source) *
            static_cast<std::int32_t>(level) / 0x7FFF;
        if (!source_ended_ && pitch_ != 0U) {
            phase_ += pitch_;
            while (phase_ >= pitch_one && playing_ && !source_ended_) {
                phase_ -= pitch_one;
                ++sample_index_;
                if (sample_index_ == SpuAdpcmBlock::sample_count)
                    (void)advance_block();
            }
        }
        return static_cast<std::int16_t>(std::clamp(scaled, -32768, 32767));
    }

private:
    [[nodiscard]] auto sample_at_distance(std::size_t distance) const noexcept
        -> std::int16_t {
        if (distance <= sample_index_)
            return block_.samples[sample_index_ - distance];
        const auto previous_distance = distance - sample_index_;
        return previous_distance <= previous_samples_.size()
            ? previous_samples_[previous_samples_.size() - previous_distance]
            : std::int16_t{0};
    }

    [[nodiscard]] auto interpolate_source() const noexcept -> std::int16_t {
        const std::array<std::int16_t, 4U> samples{
            sample_at_distance(3U), sample_at_distance(2U),
            sample_at_distance(1U), sample_at_distance(0U)};
        const auto fraction = static_cast<std::uint8_t>((phase_ >> 4U) & 0xFFU);
        return SpuGaussianInterpolator::interpolate(samples, fraction);
    }

    auto load_block() noexcept -> bool {
        std::array<std::uint8_t, 16U> bytes{};
        ram_.read_spu(current_address_, bytes);
        const auto& decoded = decoder_.decode(bytes);
        if (decoded.status != SpuAdpcmDecodeStatus::success) {
            playing_ = false;
            return false;
        }
        block_ = decoded;
        sample_index_ = 0U;
        return true;
    }

    auto advance_block() noexcept -> bool {
        previous_samples_ = {block_.samples[25U], block_.samples[26U], block_.samples[27U]};
        if (block_.loop_start()) repeat_address_ = current_address_;
        if (block_.loop_end()) {
            endx_ = true;
            if (!block_.loop_repeat()) {
                source_ended_ = true;
                envelope_.key_off();
                return false;
            }
            current_address_ = repeat_address_;
        } else {
            current_address_ = (current_address_ + 16U) & SpuRam::address_mask;
        }
        return load_block();
    }

    SpuRam& ram_;
    SpuAdpcmDecoder decoder_{};
    SpuAdpcmBlock block_{};
    std::array<std::int16_t, 3U> previous_samples_{};
    SpuAdsrEnvelope envelope_{};
    std::uint32_t current_address_{};
    std::uint32_t repeat_address_{};
    std::uint32_t phase_{};
    std::uint32_t pitch_{};
    std::size_t sample_index_{};
    bool playing_{};
    bool endx_{};
    bool source_ended_{};
};

} // namespace nemesis::mips
