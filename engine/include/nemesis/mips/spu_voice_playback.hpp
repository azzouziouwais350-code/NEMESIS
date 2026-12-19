#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include <nemesis/mips/spu_adpcm_decoder.hpp>
#include <nemesis/mips/spu_ram.hpp>
#include <nemesis/mips/spu_voice_registers.hpp>

namespace nemesis::mips {

// Minimal single-voice ADPCM playback cursor. It is intentionally not an SPU
// mixer: no ADSR, Gaussian interpolation, IRQ, DMA, noise, PMON or reverb.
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
        decoder_.reset();
        playing_ = pitch_ != 0U;
        return playing_ && load_block();
    }

    auto key_off() noexcept -> void { playing_ = false; }

    auto reset() noexcept -> void {
        decoder_.reset();
        block_ = {};
        current_address_ = 0U;
        repeat_address_ = 0U;
        phase_ = 0U;
        pitch_ = 0U;
        sample_index_ = 0U;
        playing_ = false;
        endx_ = false;
    }

    auto set_pitch(std::uint16_t pitch) noexcept -> void {
        pitch_ = pitch > maximum_pitch ? maximum_pitch : pitch;
    }

    [[nodiscard]] auto playing() const noexcept -> bool { return playing_; }
    [[nodiscard]] auto endx() const noexcept -> bool { return endx_; }
    [[nodiscard]] auto current_address() const noexcept -> std::uint32_t { return current_address_; }
    [[nodiscard]] auto repeat_address() const noexcept -> std::uint32_t { return repeat_address_; }
    [[nodiscard]] auto sample_index() const noexcept -> std::size_t { return sample_index_; }

    [[nodiscard]] auto render_sample() noexcept -> std::int16_t {
        if (!playing_ || pitch_ == 0U) return 0;
        const auto result = block_.samples[sample_index_];
        phase_ += pitch_;
        while (phase_ >= pitch_one && playing_) {
            phase_ -= pitch_one;
            ++sample_index_;
            if (sample_index_ == SpuAdpcmBlock::sample_count) {
                if (!advance_block()) break;
            }
        }
        return result;
    }

private:
    auto load_block() noexcept -> bool {
        std::array<std::uint8_t, 16U> bytes{};
        ram_.read(current_address_, bytes);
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
        if (block_.loop_start()) {
            repeat_address_ = current_address_;
        }
        if (block_.loop_end()) {
            endx_ = true;
            if (!block_.loop_repeat()) {
                playing_ = false;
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
    std::uint32_t current_address_{};
    std::uint32_t repeat_address_{};
    std::uint32_t phase_{};
    std::uint32_t pitch_{};
    std::size_t sample_index_{};
    bool playing_{};
    bool endx_{};
};

} // namespace nemesis::mips
