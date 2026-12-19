#pragma once

#include <nemesis/mips/cdrom_sector_source.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace nemesis::mips {

enum class XaDecodeStatus : std::uint8_t { success, unsupported_coding, invalid_payload };

struct XaPcmSector {
    static constexpr std::size_t sample_capacity = 4032U;
    std::array<std::int16_t, sample_capacity> samples{};
    std::uint16_t sample_count{};
    std::uint16_t frame_count{};
    std::uint32_t sample_rate{};
    std::uint8_t channels{};
    XaDecodeStatus status{XaDecodeStatus::invalid_payload};
};

class XaPcmSink {
public:
    virtual ~XaPcmSink() = default;
    virtual auto set_muted(bool muted) noexcept -> void { (void)muted; }
    virtual auto submit_pcm_sector(std::uint32_t absolute_lba,
        std::uint32_t sample_rate, std::uint8_t channels,
        std::span<const std::int16_t> interleaved_samples) noexcept -> void = 0;
};

// Stateful 4-bit/8-bit XA decoder. Predictor history is kept per channel across groups/sectors.
class XaAdpcmDecoder final : public XaAdpcmSectorSink {
public:
    auto set_pcm_sink(XaPcmSink* sink) noexcept -> void {
        pcm_sink_ = sink;
        if (pcm_sink_ != nullptr) pcm_sink_->set_muted(audio_muted_);
    }

    auto set_audio_muted(bool muted) noexcept -> void override {
        audio_muted_ = muted;
        if (pcm_sink_ != nullptr) pcm_sink_->set_muted(muted);
    }

    static constexpr std::size_t sound_group_count = 18U;
    static constexpr std::size_t sound_group_size = 128U;
    static constexpr std::size_t samples_per_unit = 28U;

    [[nodiscard]] auto decode_sector(const XaAdpcmSectorInfo& info,
        std::span<const std::uint8_t, 2304U> payload) noexcept -> const XaPcmSector& {
        output_ = {};
        const auto coding = info.coding;
        // CI: bit 0 stereo, bit 2 half-rate, bits 4-5 sample width,
        // bit 6 emphasis. Bits 1, 3, 5 and 7 are reserved.
        if ((coding & 0xAAU) != 0U) {
            output_.status = XaDecodeStatus::unsupported_coding;
            return output_;
        }
        const auto sample_width = static_cast<std::uint8_t>((coding >> 4U) & 0x03U);
        if (sample_width > 1U) {
            output_.status = XaDecodeStatus::unsupported_coding;
            return output_;
        }

        const bool stereo = (coding & 0x01U) != 0U;
        const bool eight_bit = sample_width == 1U;
        const std::size_t unit_count = eight_bit ? 4U : 8U;
        output_.channels = stereo ? 2U : 1U;
        output_.sample_rate = (coding & 0x04U) != 0U ? 18900U : 37800U;
        constexpr std::array<std::int32_t, 4> positive{{0, 60, 115, 98}};
        constexpr std::array<std::int32_t, 4> negative{{0, 0, -52, -55}};
        std::size_t output_position = 0U;

        for (std::size_t group = 0U; group < sound_group_count; ++group) {
            const auto* bytes = payload.data() + group * sound_group_size;
            std::array<std::array<std::int16_t, samples_per_unit>, 8U> decoded{};
            for (std::size_t unit = 0U; unit < unit_count; ++unit) {
                const auto header = bytes[4U + unit];
                const auto encoded_shift = static_cast<std::uint8_t>(header & 0x0FU);
                // XA reserves shift values 13..15; hardware treats them as 9.
                const auto shift = static_cast<unsigned>(
                    encoded_shift >= 13U ? 9U : encoded_shift);
                const auto filter = static_cast<std::size_t>((header >> 4U) & 0x03U);
                const auto channel = stereo ? (unit & 1U) : 0U;
                auto& history = history_[channel];

                for (std::size_t sample = 0U; sample < samples_per_unit; ++sample) {
                    std::int32_t expanded = 0;
                    if (eight_bit) {
                        const auto raw = bytes[16U + sample * 4U + unit];
                        const auto signed_sample = raw >= 0x80U
                            ? static_cast<std::int32_t>(raw) - 0x100
                            : static_cast<std::int32_t>(raw);
                        expanded = arithmetic_shift_right(signed_sample * 256, shift);
                    } else {
                        const auto packed = bytes[16U + sample * 4U + unit / 2U];
                        const auto nibble_shift = static_cast<unsigned>((unit & 1U) * 4U);
                        const auto raw = static_cast<std::int32_t>(
                            (packed >> nibble_shift) & 0x0FU);
                        const auto signed_sample = raw >= 8 ? raw - 16 : raw;
                        expanded = arithmetic_shift_right(signed_sample * 4096, shift);
                    }
                    const auto predictor = history.previous * positive[filter] +
                        history.older * negative[filter] + 32;
                    const auto predicted = arithmetic_shift_right(predictor, 6U);
                    const auto mixed = std::clamp(expanded + predicted, -32768, 32767);
                    decoded[unit][sample] = static_cast<std::int16_t>(mixed);
                    history.older = history.previous;
                    history.previous = mixed;
                }
            }

            if (stereo) {
                for (std::size_t unit = 0U; unit < unit_count; unit += 2U)
                    for (std::size_t sample = 0U; sample < samples_per_unit; ++sample) {
                        output_.samples[output_position++] = decoded[unit][sample];
                        output_.samples[output_position++] = decoded[unit + 1U][sample];
                    }
            } else {
                for (std::size_t unit = 0U; unit < unit_count; ++unit)
                    for (const auto sample : decoded[unit])
                        output_.samples[output_position++] = sample;
            }
        }

        output_.sample_count = static_cast<std::uint16_t>(output_position);
        output_.frame_count = static_cast<std::uint16_t>(output_position / output_.channels);
        output_.status = XaDecodeStatus::success;
        return output_;
    }
    auto submit_xa_sector(std::uint32_t absolute_lba, const XaAdpcmSectorInfo& info,
        std::span<const std::uint8_t, 2304U> payload) noexcept -> void override {
        last_lba_ = absolute_lba;
        const auto& decoded = decode_sector(info, payload);
        if (decoded.status == XaDecodeStatus::success && pcm_sink_ != nullptr) {
            pcm_sink_->submit_pcm_sector(absolute_lba, decoded.sample_rate,
                decoded.channels, std::span<const std::int16_t>(
                    decoded.samples.data(), decoded.sample_count));
        }
    }

    auto reset_predictors() noexcept -> void { history_ = {}; }
    [[nodiscard]] auto output() const noexcept -> const XaPcmSector& { return output_; }
    [[nodiscard]] auto last_lba() const noexcept -> std::uint32_t { return last_lba_; }

private:
    struct PredictorHistory { std::int32_t previous{}; std::int32_t older{}; };

    [[nodiscard]] static constexpr auto arithmetic_shift_right(
        std::int32_t value, unsigned shift) noexcept -> std::int32_t {
        if (shift == 0U) return value;
        const auto divisor = static_cast<std::uint32_t>(1U) << shift;
        if (value >= 0) return value / static_cast<std::int32_t>(divisor);
        const auto magnitude = static_cast<std::uint32_t>(-value);
        return -static_cast<std::int32_t>((magnitude + divisor - 1U) / divisor);
    }

    std::array<PredictorHistory, 2U> history_{};
    XaPcmSink* pcm_sink_{};
    bool audio_muted_{};
    XaPcmSector output_{};
    std::uint32_t last_lba_{};
};

} // namespace nemesis::mips
