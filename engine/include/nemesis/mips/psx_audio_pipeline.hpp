#pragma once

#include <nemesis/mips/spu_cd_audio_input.hpp>
#include <nemesis/mips/xa_adpcm_decoder.hpp>

#include <cstdint>
#include <span>

namespace nemesis::mips {

// Connects the CD-ROM XA sector boundary to the decoded PCM CD-input path.
// A machine can attach this object directly with PsxBus::set_xa_adpcm_sink().
class PsxAudioPipeline final : public XaAdpcmSectorSink {
public:
    PsxAudioPipeline() noexcept { xa_decoder_.set_pcm_sink(&cd_input_); }

    auto submit_xa_sector(std::uint32_t absolute_lba,
        const XaAdpcmSectorInfo& info,
        std::span<const std::uint8_t, 2304U> payload) noexcept -> void override {
        xa_decoder_.submit_xa_sector(absolute_lba, info, payload);
    }

    auto set_audio_muted(bool muted) noexcept -> void override {
        xa_decoder_.set_audio_muted(muted);
    }

    [[nodiscard]] auto render_cd_input_frame(StereoPcmFrame& output) noexcept -> bool {
        return cd_input_.render_frame(output);
    }

    [[nodiscard]] auto xa_decoder() noexcept -> XaAdpcmDecoder& { return xa_decoder_; }
    [[nodiscard]] auto cd_input() noexcept -> SpuCdAudioInput& { return cd_input_; }
    [[nodiscard]] auto cd_input() const noexcept -> const SpuCdAudioInput& { return cd_input_; }

    auto reset() noexcept -> void {
        xa_decoder_.reset_predictors();
        xa_decoder_.set_audio_muted(false);
        cd_input_.reset();
    }

private:
    SpuCdAudioInput cd_input_{};
    XaAdpcmDecoder xa_decoder_{};
};

} // namespace nemesis::mips
