#pragma once

#include <nemesis/mips/xa_adpcm_decoder.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace nemesis::mips {

struct StereoPcmFrame {
    std::int16_t left{};
    std::int16_t right{};
};

// Bounded CD-input staging FIFO with deterministic linear conversion to the
// PlayStation SPU's 44.1 kHz input clock. This is not the SPU voice mixer.
class SpuCdAudioInput final : public XaPcmSink {
public:
    static constexpr std::uint32_t output_sample_rate = 44100U;
    static constexpr std::size_t fifo_capacity_frames = 8192U;

    auto submit_pcm_sector(std::uint32_t absolute_lba, std::uint32_t sample_rate,
        std::uint8_t channels,
        std::span<const std::int16_t> interleaved_samples) noexcept -> void override {
        last_lba_ = absolute_lba;
        if ((sample_rate != 37800U && sample_rate != 18900U) ||
            (channels != 1U && channels != 2U) ||
            interleaved_samples.size() % channels != 0U) {
            ++rejected_sectors_;
            return;
        }

        if (sample_rate_ != sample_rate || channels_ != channels) {
            clear_fifo();
            phase_ = 0U;
            sample_rate_ = sample_rate;
            channels_ = channels;
        }

        for (std::size_t i = 0U; i < interleaved_samples.size(); i += channels) {
            StereoPcmFrame frame{};
            frame.left = interleaved_samples[i];
            frame.right = channels == 2U ? interleaved_samples[i + 1U] : frame.left;
            push_frame(frame);
        }
        ++accepted_sectors_;
    }

    [[nodiscard]] auto render_frame(StereoPcmFrame& output) noexcept -> bool {
        // phase_ can exceed one output interval when the previous call ended
        // exactly at a FIFO boundary. Normalize only once the next pair exists.
        while (phase_ >= output_sample_rate && size_ >= 2U) {
            consume_frame();
            phase_ -= output_sample_rate;
        }
        if (size_ < 2U || sample_rate_ == 0U) {
            output = {};
            return false;
        }

        const auto a = frame_at(0U);
        const auto b = frame_at(1U);
        const auto fraction = static_cast<std::int64_t>(phase_);
        const auto left = static_cast<std::int64_t>(a.left) +
            (static_cast<std::int64_t>(b.left - a.left) * fraction) /
                output_sample_rate;
        const auto right = static_cast<std::int64_t>(a.right) +
            (static_cast<std::int64_t>(b.right - a.right) * fraction) /
                output_sample_rate;

        if (enabled_ && !muted_) {
            output.left = apply_volume(left, left_volume_);
            output.right = apply_volume(right, right_volume_);
        } else {
            output = {};
        }
        phase_ += sample_rate_;
        return true;
    }

    auto set_enabled(bool enabled) noexcept -> void { enabled_ = enabled; }
    auto set_muted(bool muted) noexcept -> void override { muted_ = muted; }
    [[nodiscard]] auto enabled() const noexcept -> bool { return enabled_; }
    [[nodiscard]] auto muted() const noexcept -> bool { return muted_; }

    auto set_volume(std::uint16_t left_q15, std::uint16_t right_q15) noexcept -> void {
        left_volume_ = static_cast<std::uint16_t>(std::min<std::uint16_t>(left_q15, 0x7FFFU));
        right_volume_ = static_cast<std::uint16_t>(std::min<std::uint16_t>(right_q15, 0x7FFFU));
    }

    auto reset() noexcept -> void {
        clear_fifo();
        phase_ = 0U;
        sample_rate_ = 0U;
        channels_ = 0U;
        last_lba_ = 0U;
        accepted_sectors_ = 0U;
        rejected_sectors_ = 0U;
        dropped_frames_ = 0U;
        left_volume_ = 0x7FFFU;
        right_volume_ = 0x7FFFU;
        enabled_ = true;
        muted_ = false;
    }

    [[nodiscard]] auto queued_frames() const noexcept -> std::size_t { return size_; }
    [[nodiscard]] auto dropped_frames() const noexcept -> std::uint64_t { return dropped_frames_; }
    [[nodiscard]] auto accepted_sectors() const noexcept -> std::uint64_t { return accepted_sectors_; }
    [[nodiscard]] auto rejected_sectors() const noexcept -> std::uint64_t { return rejected_sectors_; }
    [[nodiscard]] auto last_lba() const noexcept -> std::uint32_t { return last_lba_; }
    [[nodiscard]] auto input_sample_rate() const noexcept -> std::uint32_t { return sample_rate_; }

private:
    [[nodiscard]] static constexpr auto apply_volume(std::int64_t sample,
        std::uint16_t volume) noexcept -> std::int16_t {
        const auto scaled = (sample * static_cast<std::int64_t>(volume)) / 32768;
        return static_cast<std::int16_t>(std::clamp<std::int64_t>(scaled, -32768, 32767));
    }

    [[nodiscard]] auto frame_at(std::size_t offset) const noexcept -> StereoPcmFrame {
        return fifo_[(head_ + offset) % fifo_capacity_frames];
    }

    auto push_frame(StereoPcmFrame frame) noexcept -> void {
        if (size_ == fifo_capacity_frames) {
            consume_frame();
            ++dropped_frames_;
        }
        fifo_[(head_ + size_) % fifo_capacity_frames] = frame;
        ++size_;
    }

    auto consume_frame() noexcept -> void {
        if (size_ == 0U) return;
        head_ = (head_ + 1U) % fifo_capacity_frames;
        --size_;
    }

    auto clear_fifo() noexcept -> void {
        head_ = 0U;
        size_ = 0U;
    }

    std::array<StereoPcmFrame, fifo_capacity_frames> fifo_{};
    std::size_t head_{};
    std::size_t size_{};
    std::uint32_t sample_rate_{};
    std::uint32_t phase_{};
    std::uint32_t last_lba_{};
    std::uint16_t left_volume_{0x7FFFU};
    std::uint16_t right_volume_{0x7FFFU};
    std::uint8_t channels_{};
    bool enabled_{true};
    bool muted_{};
    std::uint64_t accepted_sectors_{};
    std::uint64_t rejected_sectors_{};
    std::uint64_t dropped_frames_{};
};

} // namespace nemesis::mips
