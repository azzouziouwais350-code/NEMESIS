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

// Stateful 4-bit XA decoder. Predictor history is kept per channel across groups/sectors.
class XaAdpcmDecoder final : public XaAdpcmSectorSink {
public:
    static constexpr std::size_t sound_group_count = 18U;
    static constexpr std::size_t sound_group_size = 128U;
    static constexpr std::size_t samples_per_unit = 28U;

    [[nodiscard]] auto decode_sector(const XaAdpcmSectorInfo& info,
        std::span<const std::uint8_t, 2304U> payload) noexcept -> const XaPcmSector& {
        output_ = {};
        const auto coding = info.coding;
        // Bit 0 selects stereo, bit 2 half-rate, bit 4 selects 8-bit ADPCM.
        // Reserved bits are rejected. Emphasis is not yet applied.
        if ((coding & 0xAAU) != 0U || (coding & 0x10U) != 0U) {
            output_.status = XaDecodeStatus::unsupported_coding;
            return output_;
        }

        const bool stereo = (coding & 0x01U) != 0U;
        output_.channels = stereo ? 2U : 1U;
        output_.sample_rate = (coding & 0x04U) != 0U ? 18900U : 37800U;
        constexpr std::array<std::int32_t, 4> positive{{0, 60, 115, 98}};
        constexpr std::array<std::int32_t, 4> negative{{0, 0, -52, -55}};
        std::size_t output_position = 0U;

        for (std::size_t group = 0U; group < sound_group_count; ++group) {
            const auto* bytes = payload.data() + group * sound_group_size;
            std::array<std::array<std::int16_t, samples_per_unit>, 8U> decoded{};
            for (std::size_t unit = 0U; unit < 8U; ++unit) {
                if (stereo && unit >= 4U) continue;
                const auto header_index = stereo ? unit * 2U : unit;
                const auto header = bytes[4U + header_index];
                const auto shift_code = static_cast<std::uint8_t>(header & 0x0FU);
                const auto shift = static_cast<unsigned>(shift_code > 12U ? 9U : shift_code);
                const auto filter = static_cast<std::size_t>((header >> 4U) & 0x03U);
                const auto channel = stereo ? (unit & 1U) : 0U;
                auto& history = history_[channel];

                for (std::size_t sample = 0U; sample < samples_per_unit; ++sample) {
                    const auto packed = bytes[16U + sample * 4U + unit / 2U];
                    const auto nibble_shift = static_cast<unsigned>((unit & 1U) * 4U);
                    const auto raw = static_cast<std::int32_t>((packed >> nibble_shift) & 0x0FU);
                    const auto signed_sample = raw >= 8 ? raw - 16 : raw;
                    const auto predictor = history.previous * positive[filter] +
                        history.older * negative[filter] + 32;
                    const auto predicted = arithmetic_shift_right_6(predictor);
                    const auto expanded = signed_sample * static_cast<std::int32_t>(1U << (12U - shift));
                    const auto mixed = std::clamp(expanded + predicted, -32768, 32767);
                    decoded[unit][sample] = static_cast<std::int16_t>(mixed);
                    history.older = history.previous;
                    history.previous = mixed;
                }
            }

            if (stereo) {
                for (std::size_t unit = 0U; unit < 4U; unit += 2U)
                    for (std::size_t sample = 0U; sample < samples_per_unit; ++sample) {
                        output_.samples[output_position++] = decoded[unit][sample];
                        output_.samples[output_position++] = decoded[unit + 1U][sample];
                    }
            } else {
                for (std::size_t unit = 0U; unit < 8U; ++unit)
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
        (void)decode_sector(info, payload);
    }

    auto reset_predictors() noexcept -> void { history_ = {}; }
    [[nodiscard]] auto output() const noexcept -> const XaPcmSector& { return output_; }
    [[nodiscard]] auto last_lba() const noexcept -> std::uint32_t { return last_lba_; }

private:
    struct PredictorHistory { std::int32_t previous{}; std::int32_t older{}; };

    [[nodiscard]] static constexpr auto arithmetic_shift_right_6(std::int32_t value) noexcept
        -> std::int32_t {
        return value >= 0 ? value / 64 : -static_cast<std::int32_t>(
            (static_cast<std::uint32_t>(-value) + 63U) / 64U);
    }

    std::array<PredictorHistory, 2U> history_{};
    XaPcmSector output_{};
    std::uint32_t last_lba_{};
};

} // namespace nemesis::mips
