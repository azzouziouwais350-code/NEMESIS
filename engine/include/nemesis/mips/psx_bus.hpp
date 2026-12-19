#pragma once

#include <nemesis/mips/guest_memory.hpp>
#include <nemesis/mips/interrupt_controller.hpp>
#include <nemesis/mips/gpu_dma_sink.hpp>
#include <nemesis/mips/dma_controller.hpp>
#include <nemesis/mips/psx_gpu.hpp>
#include <nemesis/mips/timer_controller.hpp>
#include <nemesis/mips/cdrom_controller.hpp>
#include <nemesis/mips/spu_register_file.hpp>
#include <nemesis/mips/psx_audio_pipeline.hpp>

#include <cstdint>

namespace nemesis::mips {

// CPU-visible PS1 bus foundation. Implemented devices are RAM, scratchpad,
// interrupt registers, DMA registers, OTC and GPU linked-list DMA. Unimplemented regions
// deliberately return MemoryAccess::unmapped instead of fabricated values.
class PsxBus final {
public:
    explicit PsxBus(GpuDmaSink* gpu_sink = nullptr) noexcept
        : dma_controller_(gpu_sink), gpu_sink_(gpu_sink),
          spu_playback_bank_(spu_ram_),
          spu_register_file_(spu_ram_, spu_voice_registers_, spu_playback_bank_) {
        spu_register_file_.set_interrupt_controller(&interrupt_controller_);
    }

    explicit PsxBus(PsxGpu* gpu) noexcept
        : dma_controller_(gpu), gpu_sink_(gpu), gpu_device_(gpu),
          spu_playback_bank_(spu_ram_),
          spu_register_file_(spu_ram_, spu_voice_registers_, spu_playback_bank_) {
        spu_register_file_.set_interrupt_controller(&interrupt_controller_);
        if (gpu_device_ != nullptr)
            gpu_device_->set_interrupt_controller(&interrupt_controller_);
    }

    auto set_gpu_dma_sink(GpuDmaSink* sink) noexcept -> void {
        dma_controller_.set_gpu_sink(sink);
        gpu_sink_ = sink;
        gpu_device_ = nullptr;
    }

    auto set_gpu_device(PsxGpu* gpu) noexcept -> void {
        dma_controller_.set_gpu_sink(gpu);
        gpu_sink_ = gpu;
        gpu_device_ = gpu;
        if (gpu_device_ != nullptr)
            gpu_device_->set_interrupt_controller(&interrupt_controller_);
    }

    auto set_cdrom_sector_source(CdromSectorSource* source) noexcept -> void {
        cdrom_controller_.set_sector_source(source);
    }

    auto set_xa_adpcm_sink(XaAdpcmSectorSink* sink) noexcept -> void {
        audio_pipeline_ = nullptr;
        cdrom_controller_.set_xa_adpcm_sink(sink);
    }

    // Attaches the complete XA decoder/CD-input path. Decoded CD PCM is
    // consumed at SPU sample time and also written to the CD capture rings.
    auto set_audio_pipeline(PsxAudioPipeline* pipeline) noexcept -> void {
        audio_pipeline_ = pipeline;
        cdrom_controller_.set_xa_adpcm_sink(pipeline);
    }

    [[nodiscard]] auto read8(std::uint32_t address, std::uint8_t& value) const noexcept
        -> MemoryAccess {
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return MemoryAccess::unmapped;
        if (physical >= CdromController::base_address &&
            physical < CdromController::base_address + 4U)
            return cdrom_controller_.read_register(
                physical - CdromController::base_address, value)
                ? MemoryAccess::success : MemoryAccess::unmapped;
        if (is_io_physical(physical)) return MemoryAccess::unmapped;
        return memory_.read8(address, value);
    }

    [[nodiscard]] auto read16(std::uint32_t address, std::uint16_t& value) const noexcept
        -> MemoryAccess {
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return MemoryAccess::unmapped;
        if (physical == InterruptController::status_address) {
            value = static_cast<std::uint16_t>(interrupt_controller_.status());
            return MemoryAccess::success;
        }
        if (physical == InterruptController::mask_address) {
            value = static_cast<std::uint16_t>(interrupt_controller_.mask());
            return MemoryAccess::success;
        }
        if (physical >= SpuRegisterFile::voice_base &&
            physical < SpuRegisterFile::implemented_end) {
            const auto result = spu_register_file_.read16(physical);
            value = result.value;
            return result.status == SpuRegisterStatus::success
                ? MemoryAccess::success : MemoryAccess::unmapped;
        }
        if (physical >= TimerController::base_address &&
            physical < TimerController::base_address + 3U * TimerController::timer_stride)
            return timer_controller_.read16(physical, value);
        if (is_io_physical(physical)) return MemoryAccess::unmapped;
        return memory_.read16(address, value);
    }

    [[nodiscard]] auto read32(std::uint32_t address, std::uint32_t& value) const noexcept
        -> MemoryAccess {
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return MemoryAccess::unmapped;
        if (physical == 0x1F801810U)
            return gpu_device_ != nullptr
                ? gpu_device_->read_gpuread(value) : MemoryAccess::unmapped;
        if (physical == 0x1F801814U) {
            if (gpu_device_ == nullptr) return MemoryAccess::unmapped;
            value = gpu_device_->read_gp1_status();
            return MemoryAccess::success;
        }
        if (physical >= SpuRegisterFile::voice_base &&
            physical < SpuRegisterFile::implemented_end) {
            const auto result = spu_register_file_.read32(physical);
            value = result.value;
            return result.status == SpuRegisterStatus::success
                ? MemoryAccess::success : MemoryAccess::unmapped;
        }
        if (physical >= DmaController::channel_base &&
            physical <= DmaController::dicr_address)
            return dma_controller_.read32(physical, value);
        if (is_io_physical(physical)) return MemoryAccess::unmapped;
        return memory_.read32(address, value);
    }

    [[nodiscard]] auto write8(std::uint32_t address, std::uint8_t value) noexcept
        -> MemoryAccess {
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return MemoryAccess::unmapped;
        if (physical >= CdromController::base_address &&
            physical < CdromController::base_address + 4U) {
            if (!cdrom_controller_.write_register(
                    physical - CdromController::base_address, value,
                    interrupt_controller_))
                return MemoryAccess::unmapped;
            dma_controller_.service_cdrom_dma(
                memory_, interrupt_controller_, cdrom_controller_);
            return MemoryAccess::success;
        }
        if (is_io_physical(physical)) return MemoryAccess::unmapped;
        return memory_.write8(address, value);
    }

    [[nodiscard]] auto write16(std::uint32_t address, std::uint16_t value) noexcept
        -> MemoryAccess {
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return MemoryAccess::unmapped;
        if (physical == InterruptController::status_address) {
            interrupt_controller_.write_status(value);
            return MemoryAccess::success;
        }
        if (physical == InterruptController::mask_address) {
            interrupt_controller_.write_mask(value);
            return MemoryAccess::success;
        }
        if (physical >= TimerController::base_address &&
            physical < TimerController::base_address + 3U * TimerController::timer_stride)
            return timer_controller_.write16(physical, value);
        if (physical >= SpuRegisterFile::voice_base &&
            physical < SpuRegisterFile::implemented_end) {
            const auto result = spu_register_file_.write16(physical, value);
            if (result != SpuRegisterStatus::success) return MemoryAccess::unmapped;
            spu_playback_bank_.apply_key_commands(spu_voice_registers_);
            dma_controller_.service_spu_dma(memory_, interrupt_controller_,
                spu_register_file_.transfer());
            return MemoryAccess::success;
        }
        if (is_io_physical(physical)) return MemoryAccess::unmapped;
        return memory_.write16(address, value);
    }

    [[nodiscard]] auto write32(std::uint32_t address, std::uint32_t value) noexcept
        -> MemoryAccess {
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return MemoryAccess::unmapped;
        if (physical == 0x1F801810U)
            return gpu_sink_ != nullptr
                ? gpu_sink_->write_gp0(value) : MemoryAccess::unmapped;
        if (physical == 0x1F801814U)
            return gpu_device_ != nullptr
                ? gpu_device_->write_gp1(value) : MemoryAccess::unmapped;
        if (physical >= SpuRegisterFile::voice_base &&
            physical < SpuRegisterFile::implemented_end) {
            const auto result = spu_register_file_.write32(physical, value);
            if (result != SpuRegisterStatus::success) return MemoryAccess::unmapped;
            spu_playback_bank_.apply_key_commands(spu_voice_registers_);
            dma_controller_.service_spu_dma(memory_, interrupt_controller_,
                spu_register_file_.transfer());
            return MemoryAccess::success;
        }
        if (physical >= DmaController::channel_base &&
            physical <= DmaController::dicr_address)
            return dma_controller_.write32(
                physical, value, memory_, interrupt_controller_, cdrom_controller_,
                spu_register_file_.transfer());
        // I_STAT and I_MASK are 16-bit registers; 32-bit accesses are invalid.
        if (is_io_physical(physical)) return MemoryAccess::unmapped;
        return memory_.write32(address, value);
    }

    [[nodiscard]] auto interrupts() noexcept -> InterruptController& {
        return interrupt_controller_;
    }

    [[nodiscard]] auto interrupts() const noexcept -> const InterruptController& {
        return interrupt_controller_;
    }

    auto advance_cpu_cycles(std::uint32_t cycles) noexcept -> void {
        timer_controller_.advance_cpu_cycles(cycles, interrupt_controller_);
        cdrom_controller_.advance_cpu_cycles(cycles, interrupt_controller_);
        dma_controller_.service_cdrom_dma(
            memory_, interrupt_controller_, cdrom_controller_);
        dma_controller_.service_spu_dma(
            memory_, interrupt_controller_, spu_register_file_.transfer());
    }

    auto advance_timer_clock(TimerClock clock, std::uint32_t pulses) noexcept -> void {
        timer_controller_.advance(clock, pulses, interrupt_controller_);
    }

    [[nodiscard]] auto timers() noexcept -> TimerController& {
        return timer_controller_;
    }

    [[nodiscard]] auto cdrom() noexcept -> CdromController& {
        return cdrom_controller_;
    }

    [[nodiscard]] auto spu_ram() noexcept -> SpuRam& { return spu_ram_; }
    [[nodiscard]] auto spu_registers() noexcept -> SpuVoiceRegisterBank& {
        return spu_voice_registers_;
    }
    [[nodiscard]] auto spu_playback() noexcept -> SpuVoicePlaybackBank& {
        return spu_playback_bank_;
    }
    [[nodiscard]] auto render_spu_sample() noexcept -> std::int16_t {
        return spu_playback_bank_.render_mono(spu_voice_registers_);
    }
    [[nodiscard]] auto render_spu_stereo_sample(
        std::int16_t cd_left = 0, std::int16_t cd_right = 0) noexcept
        -> SpuStereoSample {
        if (audio_pipeline_ != nullptr) {
            StereoPcmFrame frame{};
            if (audio_pipeline_->render_cd_input_frame(frame)) {
                cd_left = frame.left;
                cd_right = frame.right;
            } else {
                cd_left = 0;
                cd_right = 0;
            }
        }
        SpuCaptureVoiceSamples capture{};
        SpuStereoSample reverb_input{};
        auto output = spu_playback_bank_.render_stereo(
            spu_voice_registers_, &capture, cd_left, cd_right,
            spu_register_file_.cd_volume_left_value(),
            spu_register_file_.cd_volume_right_value(),
            &reverb_input, spu_register_file_.reverb_send_mask(),
            spu_register_file_.cd_reverb_enabled());

        // The hardware reverb network runs at 22.05 kHz while the SPU mixer
        // produces 44.1 kHz samples. This first integration uses a two-sample
        // box decimator and holds each wet sample for two output frames.
        // The hardware's 39-tap FIR conversion remains a separate task.
        if (!reverb_phase_) {
            reverb_input_accumulator_ = reverb_input;
            reverb_phase_ = true;
        } else {
            const auto averaged_left = static_cast<std::int16_t>(
                (static_cast<std::int32_t>(reverb_input_accumulator_.left) +
                 reverb_input.left) / 2);
            const auto averaged_right = static_cast<std::int16_t>(
                (static_cast<std::int32_t>(reverb_input_accumulator_.right) +
                 reverb_input.right) / 2);
            reverb_output_ = spu_register_file_.process_reverb(
                averaged_left, averaged_right);
            reverb_phase_ = false;
        }
        output.left = static_cast<std::int16_t>(std::clamp(
            static_cast<std::int32_t>(output.left) + reverb_output_.left,
            -32768, 32767));
        output.right = static_cast<std::int16_t>(std::clamp(
            static_cast<std::int32_t>(output.right) + reverb_output_.right,
            -32768, 32767));
        spu_register_file_.capture_sample(cd_left, cd_right, capture);
        return output;
    }

    [[nodiscard]] auto memory() noexcept -> GuestMemory& { return memory_; }
    [[nodiscard]] auto memory() const noexcept -> const GuestMemory& { return memory_; }

    auto reset_devices() noexcept -> void {
        interrupt_controller_.reset();
        timer_controller_.reset();
        cdrom_controller_.reset(interrupt_controller_);
        dma_controller_.reset();
        spu_voice_registers_.reset();
        spu_playback_bank_.reset();
        spu_register_file_.reset();
        reverb_phase_ = false;
        reverb_input_accumulator_ = {};
        reverb_output_ = {};
    }

private:
    [[nodiscard]] static auto to_physical(
        std::uint32_t address, std::uint32_t& physical) noexcept -> bool {
        if (address <= 0x1FFFFFFFU) {
            physical = address;
            return true;
        }
        if (address >= 0x80000000U && address <= 0xBFFFFFFFU) {
            physical = address & 0x1FFFFFFFU;
            return true;
        }
        return false;
    }

    [[nodiscard]] static auto is_io_physical(std::uint32_t physical) noexcept -> bool {
        // The PS1 I/O register aperture is 1F801000h..1F801FFFh.
        return physical >= 0x1F801000U && physical < 0x1F802000U;
    }

    GuestMemory memory_{};
    InterruptController interrupt_controller_{};
    mutable TimerController timer_controller_{};
    mutable CdromController cdrom_controller_{};
    DmaController dma_controller_{};
    GpuDmaSink* gpu_sink_{};
    PsxGpu* gpu_device_{};
    SpuRam spu_ram_{};
    SpuVoiceRegisterBank spu_voice_registers_{};
    SpuVoicePlaybackBank spu_playback_bank_;
    SpuRegisterFile spu_register_file_;
    PsxAudioPipeline* audio_pipeline_{};
    bool reverb_phase_{};
    SpuStereoSample reverb_input_accumulator_{};
    SpuReverbSample reverb_output_{};
};

} // namespace nemesis::mips
