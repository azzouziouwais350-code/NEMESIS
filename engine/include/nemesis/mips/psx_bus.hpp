#pragma once

#include <nemesis/mips/guest_memory.hpp>
#include <nemesis/mips/write_queue.hpp>
#include <nemesis/mips/interrupt_controller.hpp>
#include <nemesis/mips/gpu_dma_sink.hpp>
#include <nemesis/mips/dma_controller.hpp>
#include <nemesis/mips/mdec_controller.hpp>
#include <nemesis/mips/psx_gpu.hpp>
#include <nemesis/mips/video_clock_bridge.hpp>
#include <nemesis/mips/timer_controller.hpp>
#include <nemesis/mips/cdrom_controller.hpp>
#include <nemesis/mips/spu_register_file.hpp>
#include <nemesis/mips/psx_audio_pipeline.hpp>
#include <nemesis/mips/spu_reverb_resampler.hpp>
#include <nemesis/mips/external_bus_transaction.hpp>
#include <nemesis/mips/sio0_controller.hpp>
#include <nemesis/mips/sio1_controller.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace nemesis::mips {

// CPU-visible partial PS1 bus. Mapped devices include RAM/scratchpad, interrupt
// control, timers, SIO0/SIO1, CD-ROM, DMA, GPU, and partial SPU interfaces.
// Unsupported register ranges return MemoryAccess::unmapped rather than fabricated values.
class PsxBus final {
public:
    static constexpr std::uint32_t bios_rom_base_address = 0x1FC00000U;
    static constexpr std::size_t bios_rom_size = 512U * 1024U;

    // Copies a user-supplied 512 KiB BIOS image into read-only bus storage.
    // No firmware is bundled; malformed lengths leave the current image intact.
    auto load_bios_rom(std::span<const std::byte> image) noexcept -> bool {
        if (image.size() != bios_rom_size) return false;
        std::vector<std::byte> replacement{};
        try {
            replacement.assign(image.begin(), image.end());
        } catch (...) {
            return false;
        }
        bios_rom_.swap(replacement);
        bios_rom_loaded_ = true;
        return true;
    }

    auto unload_bios_rom() noexcept -> void {
        bios_rom_loaded_ = false;
        std::vector<std::byte>{}.swap(bios_rom_);
    }

    [[nodiscard]] auto bios_rom_loaded() const noexcept -> bool {
        return bios_rom_loaded_;
    }

#if defined(NEMESIS_ENABLE_TEST_HOOKS)
    // Deterministic bus-read fault injection exists only in test builds.
    using MemoryReadFaultInjector = bool (*)(
        void*, std::uint32_t, std::uint8_t) noexcept;

    auto set_memory_read_fault_injector_for_testing(
        void* context, MemoryReadFaultInjector injector) noexcept -> void {
        memory_read_fault_context_ = context;
        memory_read_fault_injector_ = injector;
    }
#endif

    explicit PsxBus(GpuDmaSink* gpu_sink = nullptr)
        : dma_controller_(gpu_sink), gpu_sink_(gpu_sink),
          spu_playback_bank_(spu_ram_),
          spu_register_file_(spu_ram_, spu_voice_registers_, spu_playback_bank_) {
        spu_register_file_.set_interrupt_controller(&interrupt_controller_);
        dma_controller_.set_mdec_dma_endpoint(&mdec_controller_);
    }

    explicit PsxBus(PsxGpu* gpu)
        : dma_controller_(gpu), gpu_sink_(gpu), gpu_device_(gpu),
          spu_playback_bank_(spu_ram_),
          spu_register_file_(spu_ram_, spu_voice_registers_, spu_playback_bank_) {
        spu_register_file_.set_interrupt_controller(&interrupt_controller_);
        if (gpu_device_ != nullptr)
            gpu_device_->set_interrupt_controller(&interrupt_controller_);
        dma_controller_.set_mdec_dma_endpoint(&mdec_controller_);
    }

    // A PsxGpu attached through this interface must outlive the bus. The bus
    // detaches its interrupt-controller callback when the GPU is replaced or
    // when the bus is destroyed.
    ~PsxBus() {
        if (gpu_device_ != nullptr)
            gpu_device_->set_interrupt_controller(nullptr);
    }

    // PsxBus contains self-referential device wiring (SPU banks and DMA
    // endpoints) plus an attached GPU callback. Copying or moving it would
    // leave internal references or external callbacks pointing at the source.
    PsxBus(const PsxBus&) = delete;
    auto operator=(const PsxBus&) -> PsxBus& = delete;
    PsxBus(PsxBus&&) = delete;
    auto operator=(PsxBus&&) -> PsxBus& = delete;

    // Non-owning: keep sink alive while DMA2 can use it. Replacing a typed GPU
    // also detaches its interrupt callback and removes GP1/GPUREAD access.
    auto set_gpu_dma_sink(GpuDmaSink* sink) noexcept -> void {
        if (gpu_device_ != nullptr)
            gpu_device_->set_interrupt_controller(nullptr);
        dma_controller_.set_gpu_sink(sink);
        gpu_sink_ = sink;
        gpu_device_ = nullptr;
    }

    // Non-owning DMA0/1 endpoint; the caller owns its lifetime. Passing null
    // disables transfers until another endpoint is attached.
    auto set_mdec_dma_endpoint(MdecDmaEndpoint* endpoint) noexcept -> void {
        dma_controller_.set_mdec_dma_endpoint(endpoint);
    }

    // Non-owning DMA5 endpoint; the caller owns its lifetime. Passing null
    // disables transfers until another endpoint is attached.
    auto set_pio_dma_endpoint(PioDmaEndpoint* endpoint) noexcept -> void {
        dma_controller_.set_pio_dma_endpoint(endpoint);
    }

    // Non-owning GPU: it must outlive the bus or be detached/replaced first.
    // The bus also installs a callback into its own interrupt controller.
    auto set_gpu_device(PsxGpu* gpu) noexcept -> void {
        if (gpu_device_ != nullptr && gpu_device_ != gpu)
            gpu_device_->set_interrupt_controller(nullptr);
        dma_controller_.set_gpu_sink(gpu);
        gpu_sink_ = gpu;
        gpu_device_ = gpu;
        if (gpu_device_ != nullptr)
            gpu_device_->set_interrupt_controller(&interrupt_controller_);
    }

    // Non-owning sector source; keep it alive while CD-ROM reads can run.
    auto set_cdrom_sector_source(CdromSectorSource* source) noexcept -> void {
        cdrom_controller_.set_sector_source(source);
    }

    // Non-owning XA sink; replacing it also clears the typed audio-pipeline
    // shortcut so SPU rendering cannot keep using a stale pipeline pointer.
    auto set_xa_adpcm_sink(XaAdpcmSectorSink* sink) noexcept -> void {
        audio_pipeline_ = nullptr;
        cdrom_controller_.set_xa_adpcm_sink(sink);
    }

    // Attaches the complete XA decoder/CD-input path. Decoded CD PCM is
    // consumed at SPU sample time and also written to the CD capture rings.
    // Non-owning pipeline installed as the CD-ROM XA sink and SPU CD-input
    // source; it must outlive every bus operation that can consume CD audio.
    auto set_audio_pipeline(PsxAudioPipeline* pipeline) noexcept -> void {
        audio_pipeline_ = pipeline;
        cdrom_controller_.set_xa_adpcm_sink(pipeline);
    }

    [[nodiscard]] auto read8(std::uint32_t address, std::uint8_t& value) const noexcept
        -> MemoryAccess {
        if (address == bcc_address) return MemoryAccess::unmapped;
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return MemoryAccess::unmapped;
        if (bios_rom_loaded_ && physical >= bios_rom_base_address &&
            physical < bios_rom_base_address + bios_rom_size) {
            value = std::to_integer<std::uint8_t>(
                bios_rom_[physical - bios_rom_base_address]);
            return MemoryAccess::success;
        }
        if (physical >= CdromController::base_address &&
            physical < CdromController::base_address + 4U)
            return cdrom_controller_.read_register(
                physical - CdromController::base_address, value)
                ? MemoryAccess::success : MemoryAccess::unmapped;
        if (physical == Sio0Controller::base_address)
            return sio0_controller_.read_data(value)
                ? MemoryAccess::success : MemoryAccess::unmapped;
        if (physical == Sio1Controller::base_address)
            return sio1_controller_.read_data(value)
                ? MemoryAccess::success : MemoryAccess::unmapped;
        if (is_io_physical(physical)) return MemoryAccess::unmapped;
#if defined(NEMESIS_ENABLE_TEST_HOOKS)
        if (should_inject_memory_read_failure(address, 1U))
            return MemoryAccess::unmapped;
#endif
        return memory_.read8(address, value);
    }

    [[nodiscard]] auto read16(std::uint32_t address, std::uint16_t& value) const noexcept
        -> MemoryAccess {
        if (address == bcc_address) return MemoryAccess::unmapped;
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return MemoryAccess::unmapped;
        if (bios_rom_loaded_ && physical >= bios_rom_base_address &&
            physical < bios_rom_base_address + bios_rom_size) {
            if (bios_rom_base_address + bios_rom_size - physical < 2U)
                return MemoryAccess::unmapped;
            const auto offset = physical - bios_rom_base_address;
            value = static_cast<std::uint16_t>(
                std::to_integer<std::uint8_t>(bios_rom_[offset]) |
                (static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(
                    bios_rom_[offset + 1U])) << 8U));
            return MemoryAccess::success;
        }
        if (physical == Sio0Controller::base_address)
            return sio0_controller_.read_data16(value)
                ? MemoryAccess::success : MemoryAccess::unmapped;
        if (physical == InterruptController::status_address) {
            value = static_cast<std::uint16_t>(interrupt_controller_.status());
            return MemoryAccess::success;
        }
        if (physical == InterruptController::mask_address) {
            value = static_cast<std::uint16_t>(interrupt_controller_.mask());
            return MemoryAccess::success;
        }
        if (physical >= Sio0Controller::base_address + Sio0Controller::mode_offset &&
            physical <= Sio0Controller::base_address + Sio0Controller::baud_offset)
            return sio0_controller_.read16(
                physical - Sio0Controller::base_address, value)
                ? MemoryAccess::success : MemoryAccess::unmapped;
        if (physical >= Sio1Controller::base_address + Sio1Controller::mode_offset &&
            physical <= Sio1Controller::base_address + Sio1Controller::baud_offset)
            return sio1_controller_.read16(
                physical - Sio1Controller::base_address, value)
                ? MemoryAccess::success : MemoryAccess::unmapped;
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
#if defined(NEMESIS_ENABLE_TEST_HOOKS)
        if (should_inject_memory_read_failure(address, 2U))
            return MemoryAccess::unmapped;
#endif
        return memory_.read16(address, value);
    }

    [[nodiscard]] auto read32(std::uint32_t address, std::uint32_t& value) const noexcept
        -> MemoryAccess {
        if (address == bcc_address) {
            value = bcc_;
            return MemoryAccess::success;
        }
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return MemoryAccess::unmapped;
        if (bios_rom_loaded_ && physical >= bios_rom_base_address &&
            physical < bios_rom_base_address + bios_rom_size) {
            if (bios_rom_base_address + bios_rom_size - physical < 4U)
                return MemoryAccess::unmapped;
            const auto offset = physical - bios_rom_base_address;
            value = 0U;
            for (std::uint32_t lane = 0U; lane < 4U; ++lane)
                value |= static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(
                    bios_rom_[offset + lane])) << (lane * 8U);
            return MemoryAccess::success;
        }
        if (physical == InterruptController::status_address) {
            value = interrupt_controller_.status();
            return MemoryAccess::success;
        }
        if (physical == InterruptController::mask_address) {
            value = interrupt_controller_.mask();
            return MemoryAccess::success;
        }
        if (physical == MdecController::data_address) {
            value = mdec_controller_.read_data();
            return MemoryAccess::success;
        }
        if (physical == MdecController::control_status_address) {
            value = mdec_controller_.read_status();
            return MemoryAccess::success;
        }
        if (physical == 0x1F801810U)
            return gpu_device_ != nullptr
                ? gpu_device_->read_gpuread(value) : MemoryAccess::unmapped;
        if (physical == 0x1F801814U) {
            if (gpu_device_ == nullptr) return MemoryAccess::unmapped;
            value = gpu_device_->read_gp1_status();
            return MemoryAccess::success;
        }
        if (physical == Sio0Controller::base_address)
            return sio0_controller_.read_data32(value)
                ? MemoryAccess::success : MemoryAccess::unmapped;
        if (physical == Sio1Controller::base_address)
            return sio1_controller_.read_data32(value)
                ? MemoryAccess::success : MemoryAccess::unmapped;
        if (physical == Sio0Controller::base_address + Sio0Controller::status_offset) {
            value = sio0_controller_.status();
            return MemoryAccess::success;
        }
        if (physical == Sio1Controller::base_address + Sio1Controller::status_offset) {
            value = sio1_controller_.status();
            return MemoryAccess::success;
        }
        if (physical >= SpuRegisterFile::voice_base &&
            physical < SpuRegisterFile::implemented_end) {
            const auto result = spu_register_file_.read32(physical);
            value = result.value;
            return result.status == SpuRegisterStatus::success
                ? MemoryAccess::success : MemoryAccess::unmapped;
        }
        if (physical == dev0_base_address) {
            value = 0x1F000000U | dev0_base_;
            return MemoryAccess::success;
        }
        if (physical == dev8_base_address) {
            value = 0x1F000000U | dev8_base_;
            return MemoryAccess::success;
        }
        if (physical == dev0_delay_address) {
            value = dev0_delay_;
            return MemoryAccess::success;
        }
        if (physical == dev1_delay_address) {
            value = dev1_delay_;
            return MemoryAccess::success;
        }
        if (physical == dev2_delay_address) {
            value = dev2_delay_;
            return MemoryAccess::success;
        }
        if (physical == dev8_delay_address) {
            value = dev8_delay_;
            return MemoryAccess::success;
        }
        if (physical == dev4_delay_address) {
            value = dev4_delay_;
            return MemoryAccess::success;
        }
        if (physical == dev5_delay_address) {
            value = dev5_delay_;
            return MemoryAccess::success;
        }
        if (physical == com_delay_address) {
            value = com_delay_;
            return MemoryAccess::success;
        }
        if (physical >= DmaController::channel_base &&
            physical <= DmaController::arbitration_state_address)
            return dma_controller_.read32(physical, value);
        if (is_io_physical(physical)) return MemoryAccess::unmapped;
#if defined(NEMESIS_ENABLE_TEST_HOOKS)
        if (should_inject_memory_read_failure(address, 4U))
            return MemoryAccess::unmapped;
#endif
        return memory_.read32(address, value);
    }

    [[nodiscard]] auto write8(std::uint32_t address, std::uint8_t value) noexcept
        -> MemoryAccess {
        if (address == bcc_address) return MemoryAccess::unmapped;
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return MemoryAccess::unmapped;
        if (physical >= bios_rom_base_address && physical < bios_rom_base_address + bios_rom_size)
            return MemoryAccess::unmapped;
        const auto register_address = physical & ~3U;
        const auto byte_shift = (physical & 3U) * 8U;
        // I_STAT and I_MASK are 32-bit on-die registers. Their byte-enable
        // signals are ignored: SB drives the source byte shifted onto D[31:0].
        if (register_address == InterruptController::status_address) {
            interrupt_controller_.write_status(
                static_cast<std::uint32_t>(value) << byte_shift);
            return MemoryAccess::success;
        }
        if (register_address == InterruptController::mask_address) {
            interrupt_controller_.write_mask(
                static_cast<std::uint32_t>(value) << byte_shift);
            return MemoryAccess::success;
        }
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
        if (physical == Sio0Controller::base_address) {
            sio0_controller_.write_data(value, interrupt_controller_);
            return MemoryAccess::success;
        }
        if (physical == Sio1Controller::base_address) {
            sio1_controller_.write_data(value, interrupt_controller_);
            return MemoryAccess::success;
        }
        if (is_io_physical(physical)) return MemoryAccess::unmapped;
        return memory_.write8(address, value);
    }

    [[nodiscard]] auto write16(std::uint32_t address, std::uint16_t value) noexcept
        -> MemoryAccess {
        if (address == bcc_address) return MemoryAccess::unmapped;
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return MemoryAccess::unmapped;
        if (physical >= bios_rom_base_address && physical < bios_rom_base_address + bios_rom_size)
            return MemoryAccess::unmapped;
        const auto register_address = physical & ~3U;
        const auto halfword_shift = (physical & 2U) * 8U;
        if (register_address == InterruptController::status_address) {
            interrupt_controller_.write_status(
                static_cast<std::uint32_t>(value) << halfword_shift);
            return MemoryAccess::success;
        }
        if (register_address == InterruptController::mask_address) {
            interrupt_controller_.write_mask(
                static_cast<std::uint32_t>(value) << halfword_shift);
            return MemoryAccess::success;
        }
        if (physical == Sio0Controller::base_address + Sio0Controller::mode_offset ||
            physical == Sio0Controller::base_address + Sio0Controller::control_offset ||
            physical == Sio0Controller::base_address + Sio0Controller::baud_offset)
            return sio0_controller_.write16(
                physical - Sio0Controller::base_address, value, interrupt_controller_)
                ? MemoryAccess::success : MemoryAccess::unmapped;
        if (physical >= Sio1Controller::base_address + Sio1Controller::mode_offset &&
            physical <= Sio1Controller::base_address + Sio1Controller::baud_offset)
            return sio1_controller_.write16(
                physical - Sio1Controller::base_address, value, interrupt_controller_)
                ? MemoryAccess::success : MemoryAccess::unmapped;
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
        if (address == bcc_address) {
            // BCC bits 6 and 10 are documented read-as-zero.
            bcc_ = value & ~((1U << 6U) | (1U << 10U));
            return MemoryAccess::success;
        }
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return MemoryAccess::unmapped;
        if (physical >= bios_rom_base_address && physical < bios_rom_base_address + bios_rom_size)
            return MemoryAccess::unmapped;
        if (physical == InterruptController::status_address) {
            interrupt_controller_.write_status(value);
            return MemoryAccess::success;
        }
        if (physical == InterruptController::mask_address) {
            interrupt_controller_.write_mask(value);
            return MemoryAccess::success;
        }
        if (physical == MdecController::data_address) {
            mdec_controller_.write_data(value);
            return MemoryAccess::success;
        }
        if (physical == MdecController::control_status_address) {
            mdec_controller_.write_control(value);
            return MemoryAccess::success;
        }
        if (physical == 0x1F801810U)
            return gpu_sink_ != nullptr
                ? gpu_sink_->write_gp0(value) : MemoryAccess::unmapped;
        if (physical == 0x1F801814U)
            return gpu_device_ != nullptr
                ? gpu_device_->write_gp1(value) : MemoryAccess::unmapped;
        if (physical == Sio1Controller::base_address) {
            sio1_controller_.write_data(static_cast<std::uint8_t>(value),
                interrupt_controller_);
            return MemoryAccess::success;
        }
        if (physical >= SpuRegisterFile::voice_base &&
            physical < SpuRegisterFile::implemented_end) {
            const auto result = spu_register_file_.write32(physical, value);
            if (result != SpuRegisterStatus::success) return MemoryAccess::unmapped;
            spu_playback_bank_.apply_key_commands(spu_voice_registers_);
            dma_controller_.service_spu_dma(memory_, interrupt_controller_,
                spu_register_file_.transfer());
            return MemoryAccess::success;
        }
        if (physical == dev0_base_address) {
            dev0_base_ = value & 0x00FFFFFFU;
            return MemoryAccess::success;
        }
        if (physical == dev8_base_address) {
            dev8_base_ = value & 0x00FFFFFFU;
            return MemoryAccess::success;
        }
        if (physical == dev0_delay_address) {
            dev0_delay_ = value;
            return MemoryAccess::success;
        }
        if (physical == dev1_delay_address) {
            dev1_delay_ = value;
            return MemoryAccess::success;
        }
        if (physical == dev2_delay_address) {
            dev2_delay_ = value;
            return MemoryAccess::success;
        }
        if (physical == dev8_delay_address) {
            dev8_delay_ = value;
            return MemoryAccess::success;
        }
        if (physical == dev4_delay_address) {
            dev4_delay_ = value;
            dma_controller_.set_spu_dev4_delay(value);
            return MemoryAccess::success;
        }
        if (physical == dev5_delay_address) {
            // PS1 DEV5 bits 21-23 and bit 30 read as zero. Bit 28 is a
            // write-one-to-clear address-error flag; no external CD-ROM
            // address-error source is currently modeled, so it remains clear.
            constexpr std::uint32_t read_as_zero =
                (7U << 21U) | (1U << 28U) | (1U << 30U);
            dev5_delay_ = value & ~read_as_zero;
            dma_controller_.set_cdrom_dev5_delay(dev5_delay_);
            return MemoryAccess::success;
        }
        if (physical == com_delay_address) {
            // Hardware measurements show bits 16-17 are writable; bits 18-31 read zero.
            com_delay_ = value & 0x0003FFFFU;
            dma_controller_.set_spu_com_delay(com_delay_);
            return MemoryAccess::success;
        }
        if (physical >= DmaController::channel_base &&
            physical <= DmaController::arbitration_state_address)
            return dma_controller_.write32(
                physical, value, memory_, interrupt_controller_, cdrom_controller_,
                spu_register_file_.transfer());
        if (is_io_physical(physical)) return MemoryAccess::unmapped;
        return memory_.write32(address, value);
    }

    // Certain 32-bit on-die registers ignore byte enables. SWL/SWR still
    // drive a shifted full-width value onto the bus for these devices.
    [[nodiscard]] auto mmio_ignores_byte_enables(std::uint32_t address) const noexcept
        -> bool {
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return false;
        const auto register_address = physical & ~3U;
        return register_address == InterruptController::status_address ||
            register_address == InterruptController::mask_address;
    }

    // Queue eligibility is deliberately limited to ordinary mirrored main RAM.
    // MMIO and scratchpad writes must retain their immediate device semantics.
    [[nodiscard]] auto can_queue_cpu_write(std::uint32_t address) const noexcept -> bool {
        return GuestMemory::is_main_ram_address(address);
    }

    // Retire one already-arbitrated W-buffer entry directly into main RAM.
    // The caller owns bus arbitration and cycle accounting.
    [[nodiscard]] auto retire_cpu_write(const CpuWriteQueueEntry& entry) noexcept
        -> MemoryAccess {
        return memory_.write_masked_word(
            entry.address, entry.value, entry.byte_enable);
    }

    // Returns a stable copy of the active external-device windows. A bus
    // transaction must keep this snapshot rather than re-querying the live
    // registers after a later software reconfiguration.
    [[nodiscard]] auto external_bus_region_windows(
        std::array<ExternalBusRegionWindow, 4U>& output) const noexcept -> bool {
        const auto dev0_profile =
            decode_external_bus_timing_profile(dev0_delay_, com_delay_);
        const auto dev1_profile =
            decode_external_bus_timing_profile(dev1_delay_, com_delay_);
        const auto bios_profile =
            decode_external_bus_timing_profile(dev2_delay_, com_delay_);
        const auto dev8_profile =
            decode_external_bus_timing_profile(dev8_delay_, com_delay_);
        return make_external_bus_region_windows(
            0x1F000000U | dev0_base_, 0x1F000000U | dev8_base_,
            dev0_profile, dev1_profile, bios_profile, dev8_profile, output);
    }

    // Resolves a CPU-visible address through the current memory-control
    // window snapshot. This is classification only: it does not grant the
    // bus, calculate wait states, or change the live memory access path.
    [[nodiscard]] auto external_bus_region_for_address(
        std::uint32_t address, ExternalBusRegion& output) const noexcept -> bool {
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return false;
        std::array<ExternalBusRegionWindow, 4U> windows{};
        if (!external_bus_region_windows(windows)) return false;
        return decode_external_bus_region(physical, windows, output);
    }

    // Builds an immutable CPU transaction descriptor from one coherent
    // memory-control snapshot. This is planning only: it does not acquire the
    // bus, sample data, commit writes, or advance clocks.
    [[nodiscard]] auto make_external_bus_transaction_plan_for_address(
        std::uint32_t address,
        ExternalBusIntent intent,
        ExternalBusDirection direction,
        ExternalBusTransferWidth transfer_width,
        ExternalBusTransactionPlan& output,
        bool continues_sequential_burst = false) const noexcept -> bool {
        if (intent == ExternalBusIntent::dma_transfer) return false;

        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return false;

        std::array<ExternalBusRegionWindow, 4U> windows{};
        if (!external_bus_region_windows(windows)) return false;
        ExternalBusRegion region = ExternalBusRegion::unknown;
        if (!decode_external_bus_region(physical, windows, region)) return false;

        const auto dev0_profile =
            decode_external_bus_timing_profile(dev0_delay_, com_delay_);
        const auto dev1_profile =
            decode_external_bus_timing_profile(dev1_delay_, com_delay_);
        const auto bios_profile =
            decode_external_bus_timing_profile(dev2_delay_, com_delay_);
        const auto dev8_profile =
            decode_external_bus_timing_profile(dev8_delay_, com_delay_);

        const ExternalBusTimingProfile* profile = nullptr;
        switch (region) {
        case ExternalBusRegion::expansion_1: profile = &dev0_profile; break;
        case ExternalBusRegion::expansion_2: profile = &dev8_profile; break;
        case ExternalBusRegion::expansion_3: profile = &dev1_profile; break;
        case ExternalBusRegion::bios_rom: profile = &bios_profile; break;
        case ExternalBusRegion::unknown: return false;
        }
        if (profile == nullptr) return false;

        const ExternalBusTransactionRequest request{
            ExternalBusMaster::cpu, intent, direction, region, address, physical,
            transfer_width, continues_sequential_burst
        };
        ExternalBusTransactionPlan plan{};
        if (!nemesis::mips::make_external_bus_transaction_plan(
                request, *profile, plan))
            return false;
        output = plan;
        return true;
    }

    [[nodiscard]] auto instruction_cache_enabled() const noexcept -> bool {
        return (bcc_ & (1U << 11U)) != 0U; // BCC.IS1
    }

    [[nodiscard]] auto instruction_cache_refill_words() const noexcept -> std::size_t {
        return ((bcc_ >> 8U) & 0x3U) == 0U ? 2U : 4U;
    }

    [[nodiscard]] auto instruction_cache_tag_mode() const noexcept -> bool {
        return (bcc_ & (1U << 2U)) != 0U;
    }

    [[nodiscard]] auto cpu_load_cycles(std::uint32_t address) const noexcept
        -> std::uint32_t {
        // Fixed instruction-level load baselines, including the issue cycle.
        // PSX-SPX reports 1 cycle for scratchpad, 5 for on-die I/O and 7 for
        // main RAM (with occasional DRAM-refresh stalls). Load-shadow overlap,
        // refresh variation and per-width differences remain unmodeled.
        const auto physical = address & 0x1FFFFFFFU;
        if (physical >= 0x1F800000U && physical < 0x1F800400U) return 1U;
        if (physical >= 0x1F801000U && physical < 0x1F803000U) return 5U;
        if (physical < 0x00800000U) return 7U;
        return 1U; // Other regions remain at the base cost until characterized.
    }

    [[nodiscard]] auto dma_bus_owned() const noexcept -> bool {
        return dma_controller_.bus_owned();
    }

    [[nodiscard]] auto cpu_bus_available() const noexcept -> bool {
        return dma_controller_.bus_available_for_cpu(
            cdrom_controller_, spu_register_file_.transfer());
    }

    [[nodiscard]] auto cpu_bus_available_for(
        std::uint32_t address, bool is_read = false) const noexcept -> bool {
        return dma_controller_.bus_available_for_cpu(
            address, is_read, cdrom_controller_, spu_register_file_.transfer());
    }

    [[nodiscard]] auto interrupts() noexcept -> InterruptController& {
        return interrupt_controller_;
    }

    [[nodiscard]] auto interrupts() const noexcept -> const InterruptController& {
        return interrupt_controller_;
    }

    auto advance_cpu_cycles(std::uint32_t cycles) noexcept -> void {
        sio0_controller_.advance_cpu_cycles(cycles, interrupt_controller_);
        sio1_controller_.advance_cpu_cycles(cycles, interrupt_controller_);
        timer_controller_.advance_cpu_cycles(cycles, interrupt_controller_);
        cdrom_controller_.advance_cpu_cycles(cycles, interrupt_controller_);
        dma_controller_.advance_dma_bus(
            memory_, interrupt_controller_, cdrom_controller_,
            spu_register_file_.transfer(), cycles);
    }

    auto advance_timer_clock(TimerClock clock, std::uint32_t pulses) noexcept -> void {
        timer_controller_.advance(clock, pulses, interrupt_controller_);
    }

    // Video timing producers deliver already-ordered GPU-domain events here.
    // The bus owns the timer and interrupt devices, so callers never need
    // direct access to either device to propagate GPU clock/blanking signals.
    [[nodiscard]] auto advance_video_timing_event(
        const VideoTimingEvent& event) noexcept -> bool {
        return timer_controller_.advance_video_event(event, interrupt_controller_);
    }

    // Master-tick variant for events generated by PsxMasterTimebase.
    // Keep this separate from the legacy master-cycle API; a machine scheduler
    // must use exactly one timestamp domain for a given timer controller.
    [[nodiscard]] auto advance_video_timing_event_at_master_tick(
        std::uint64_t master_tick,
        VideoTimingEventKind kind) noexcept -> bool {
        return timer_controller_.advance_video_event_at_master_tick(
            master_tick, kind, interrupt_controller_);
    }

    // Dispatches one chronological CPU/GPU event group from the shared
    // master timebase. Coincident CPU and dot events are applied together
    // before the CPU's next interrupt sample.
    [[nodiscard]] auto advance_timer_master_time_event(
        const PsxMasterTimeEvent& event) noexcept -> bool {
        return timer_controller_.advance_master_time_event(
            event.master_tick, event.cpu_cycle_boundary,
            event.dot_clock_edge, interrupt_controller_);
    }

    [[nodiscard]] auto timers() noexcept -> TimerController& {
        return timer_controller_;
    }

    [[nodiscard]] auto mdec() noexcept -> MdecController& { return mdec_controller_; }

    [[nodiscard]] auto cdrom() noexcept -> CdromController& {
        return cdrom_controller_;
    }

    [[nodiscard]] auto sio0() noexcept -> Sio0Controller& {
        return sio0_controller_;
    }

    [[nodiscard]] auto sio1() noexcept -> Sio1Controller& {
        return sio1_controller_;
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
        SpuStereoMix pre_main_mix{};
        (void)spu_playback_bank_.render_stereo(
            spu_voice_registers_, &capture, cd_left, cd_right,
            spu_register_file_.cd_volume_left_value(),
            spu_register_file_.cd_volume_right_value(),
            &reverb_input, spu_register_file_.reverb_send_mask(),
            spu_register_file_.cd_reverb_enabled(), &pre_main_mix);

        // Convert the 44.1 kHz mixer stream to the 22.05 kHz reverb clock
        // and interpolate the wet return with the documented 39-tap FIR.
        const auto raw_reverb_output = reverb_resampler_.process(
            reverb_input.left, reverb_input.right,
            [this](std::int16_t left, std::int16_t right) noexcept {
                return spu_register_file_.process_reverb(left, right);
            });
        // EVOL is applied after the 22.05-to-44.1 kHz wet-return FIR.
        const auto reverb_output =
            spu_register_file_.apply_reverb_output_volume(raw_reverb_output);
        // PS1 output gain is applied after dry and wet paths are summed.
        // The main-volume generators were advanced by render_stereo() above.
        const auto mixed_left = (static_cast<std::int64_t>(
            pre_main_mix.left + reverb_output.left) *
            spu_playback_bank_.main_volume_left_level()) >> 15U;
        const auto mixed_right = (static_cast<std::int64_t>(
            pre_main_mix.right + reverb_output.right) *
            spu_playback_bank_.main_volume_right_level()) >> 15U;
        SpuStereoSample output{
            static_cast<std::int16_t>(std::clamp<std::int64_t>(
                mixed_left, -32768, 32767)),
            static_cast<std::int16_t>(std::clamp<std::int64_t>(
                mixed_right, -32768, 32767))
        };
        spu_register_file_.capture_sample(cd_left, cd_right, capture);
        return output;
    }

    [[nodiscard]] auto memory() noexcept -> GuestMemory& { return memory_; }
    [[nodiscard]] auto memory() const noexcept -> const GuestMemory& { return memory_; }

    auto reset_devices() noexcept -> void {
        interrupt_controller_.reset();
        timer_controller_.reset();
        cdrom_controller_.reset(interrupt_controller_);
        sio0_controller_.reset();
        sio1_controller_.reset();
        dma_controller_.reset();
        if (gpu_device_ != nullptr) gpu_device_->reset();
        mdec_controller_.reset();
        dev0_base_ = 0x00000000U;
        dev8_base_ = 0x00802000U;
        dev0_delay_ = 0x0013243FU;
        dev1_delay_ = 0x00003022U;
        dev2_delay_ = 0x0013243FU;
        dev8_delay_ = 0x00070777U;
        dev4_delay_ = 0x200931E1U;
        dev5_delay_ = DmaController::cdrom_dev5_bios;
        com_delay_ = 0x00001325U;
        bcc_ = bcc_bios_normal;
        dma_controller_.set_spu_dev4_delay(dev4_delay_);
        dma_controller_.set_cdrom_dev5_delay(dev5_delay_);
        dma_controller_.set_spu_com_delay(com_delay_);
        spu_voice_registers_.reset();
        spu_playback_bank_.reset();
        spu_register_file_.reset();
        reverb_resampler_.reset();
    }

private:
#if defined(NEMESIS_ENABLE_TEST_HOOKS)
    [[nodiscard]] auto should_inject_memory_read_failure(
        std::uint32_t address, std::uint8_t width) const noexcept -> bool {
        return memory_read_fault_injector_ != nullptr &&
            memory_read_fault_injector_(memory_read_fault_context_, address, width);
    }
#endif

    // BIOS-normal configuration from the documented PS1 cache setup:
    // RAM | DS | IBLKSZ=1 (four words) | IS1 | RDPRI | NOPAD | BGNT | LDSCH.
    static constexpr std::uint32_t bcc_address = 0xFFFE0130U;
    static constexpr std::uint32_t bcc_bios_normal = 0x0001E988U;
    static constexpr std::uint32_t dev0_base_address = 0x1F801000U;
    static constexpr std::uint32_t dev8_base_address = 0x1F801004U;
    static constexpr std::uint32_t dev0_delay_address = 0x1F801008U;
    static constexpr std::uint32_t dev1_delay_address = 0x1F80100CU;
    static constexpr std::uint32_t dev2_delay_address = 0x1F801010U;
    static constexpr std::uint32_t dev8_delay_address = 0x1F80101CU;
    static constexpr std::uint32_t dev4_delay_address = 0x1F801014U;
    static constexpr std::uint32_t dev5_delay_address = 0x1F801018U;
    static constexpr std::uint32_t com_delay_address = 0x1F801020U;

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
    std::vector<std::byte> bios_rom_{};
    bool bios_rom_loaded_{};
#if defined(NEMESIS_ENABLE_TEST_HOOKS)
    void* memory_read_fault_context_{};
    MemoryReadFaultInjector memory_read_fault_injector_{};
#endif
    InterruptController interrupt_controller_{};
    std::uint32_t bcc_{bcc_bios_normal};
    std::uint32_t dev0_base_{0x00000000U};
    std::uint32_t dev8_base_{0x00802000U};
    std::uint32_t dev0_delay_{0x0013243FU};
    std::uint32_t dev1_delay_{0x00003022U};
    std::uint32_t dev2_delay_{0x0013243FU};
    std::uint32_t dev8_delay_{0x00070777U};
    std::uint32_t dev4_delay_{0x200931E1U};
    std::uint32_t dev5_delay_{DmaController::cdrom_dev5_bios};
    std::uint32_t com_delay_{0x00001325U};
    mutable TimerController timer_controller_{};
    mutable CdromController cdrom_controller_{};
    mutable Sio0Controller sio0_controller_{};
    mutable Sio1Controller sio1_controller_{};
    mutable MdecController mdec_controller_{};
    DmaController dma_controller_{};
    GpuDmaSink* gpu_sink_{};
    PsxGpu* gpu_device_{};
    SpuRam spu_ram_{};
    SpuVoiceRegisterBank spu_voice_registers_{};
    SpuVoicePlaybackBank spu_playback_bank_;
    SpuRegisterFile spu_register_file_;
    PsxAudioPipeline* audio_pipeline_{};
    SpuReverbResampler reverb_resampler_{};
};

} // namespace nemesis::mips
