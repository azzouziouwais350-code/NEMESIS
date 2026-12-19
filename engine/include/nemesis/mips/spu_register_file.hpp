#pragma once

#include <cstdint>

#include <nemesis/mips/interrupt_controller.hpp>
#include <nemesis/mips/spu_memory_transfer.hpp>
#include <nemesis/mips/spu_reverb.hpp>
#include <nemesis/mips/spu_voice_playback_bank.hpp>
#include <nemesis/mips/spu_voice_registers.hpp>

namespace nemesis::mips {

enum class SpuRegisterStatus : std::uint8_t {
    success,
    unmapped,
    read_only,
    write_only,
    unaligned
};

struct SpuRegisterRead {
    SpuRegisterStatus status{SpuRegisterStatus::unmapped};
    std::uint16_t value{};
};

struct SpuRegisterRead32 {
    SpuRegisterStatus status{SpuRegisterStatus::unmapped};
    std::uint32_t value{};
};

class SpuRegisterFile final {
public:
    static constexpr std::uint32_t voice_base = 0x1F801C00U;
    static constexpr std::uint32_t voice_end = 0x1F801D80U;
    static constexpr std::uint32_t main_volume_left = 0x1F801D80U;
    static constexpr std::uint32_t main_volume_right = 0x1F801D82U;
    static constexpr std::uint32_t reverb_output_volume_left = 0x1F801D84U;
    static constexpr std::uint32_t reverb_output_volume_right = 0x1F801D86U;
    static constexpr std::uint32_t key_on_low = 0x1F801D88U;
    static constexpr std::uint32_t reverb_send_low = 0x1F801D98U;
    static constexpr std::uint32_t reverb_send_high = 0x1F801D9AU;
    static constexpr std::uint32_t key_on_high = 0x1F801D8AU;
    static constexpr std::uint32_t key_off_low = 0x1F801D8CU;
    static constexpr std::uint32_t key_off_high = 0x1F801D8EU;
    static constexpr std::uint32_t endx_low = 0x1F801D9CU;
    static constexpr std::uint32_t endx_high = 0x1F801D9EU;
    static constexpr std::uint32_t reverb_work_area_start = 0x1F801DA2U;
    static constexpr std::uint32_t irq_address = 0x1F801DA4U;
    static constexpr std::uint32_t transfer_address = 0x1F801DA6U;
    static constexpr std::uint32_t transfer_fifo = 0x1F801DA8U;
    static constexpr std::uint32_t spu_control = 0x1F801DAAU;
    static constexpr std::uint32_t transfer_control = 0x1F801DACU;
    static constexpr std::uint32_t spu_status = 0x1F801DAEU;
    static constexpr std::uint32_t cd_volume_left = 0x1F801DB0U;
    static constexpr std::uint32_t cd_volume_right = 0x1F801DB2U;
    static constexpr std::uint32_t current_main_volume_left = 0x1F801DB8U;
    static constexpr std::uint32_t current_main_volume_right = 0x1F801DBAU;
    static constexpr std::uint32_t reverb_config_base = 0x1F801DC0U;
    static constexpr std::uint32_t reverb_config_end = 0x1F801E00U;
    static constexpr std::uint32_t implemented_end = reverb_config_end;

    SpuRegisterFile(
        SpuRam& ram,
        SpuVoiceRegisterBank& registers,
        SpuVoicePlaybackBank& playback) noexcept
        : ram_(ram), transfer_(ram), registers_(registers), playback_(playback), reverb_(ram) {
        playback_.set_main_volume_registers(main_volume_left_, main_volume_right_);
        ram_.set_access_observer(this, &SpuRegisterFile::on_spu_ram_access);
    }

    ~SpuRegisterFile() {
        ram_.set_access_observer(nullptr, nullptr);
    }

    SpuRegisterFile(const SpuRegisterFile&) = delete;
    auto operator=(const SpuRegisterFile&) -> SpuRegisterFile& = delete;

    auto set_interrupt_controller(InterruptController* controller) noexcept -> void {
        interrupt_controller_ = controller;
    }

    [[nodiscard]] auto read16(std::uint32_t address) const noexcept -> SpuRegisterRead {
        if ((address & 1U) != 0U) return {SpuRegisterStatus::unaligned, 0U};
        if (address >= voice_base && address < voice_end) {
            const auto offset = address - voice_base;
            const auto value = registers_.read(offset / 0x10U, offset % 0x10U);
            return value.has_value()
                ? SpuRegisterRead{SpuRegisterStatus::success, *value}
                : SpuRegisterRead{SpuRegisterStatus::unmapped, 0U};
        }
        if (address == main_volume_left)
            return {SpuRegisterStatus::success, main_volume_left_};
        if (address == main_volume_right)
            return {SpuRegisterStatus::success, main_volume_right_};
        if (address == reverb_output_volume_left)
            return {SpuRegisterStatus::success, reverb_output_volume_left_};
        if (address == reverb_output_volume_right)
            return {SpuRegisterStatus::success, reverb_output_volume_right_};
        if (address == reverb_work_area_start)
            return {SpuRegisterStatus::success, reverb_.work_area_start()};
        if (address == reverb_send_low)
            return {SpuRegisterStatus::success, reverb_send_low_};
        if (address == reverb_send_high)
            return {SpuRegisterStatus::success, reverb_send_high_};
        if (address >= reverb_config_base && address < reverb_config_end)
            return {SpuRegisterStatus::success,
                reverb_.read_register((address - reverb_config_base) / 2U)};
        if (address == cd_volume_left)
            return {SpuRegisterStatus::success, cd_volume_left_};
        if (address == cd_volume_right)
            return {SpuRegisterStatus::success, cd_volume_right_};
        if (address == current_main_volume_left)
            return {SpuRegisterStatus::success, static_cast<std::uint16_t>(
                static_cast<std::int16_t>(playback_.main_volume_left_level()))};
        if (address == current_main_volume_right)
            return {SpuRegisterStatus::success, static_cast<std::uint16_t>(
                static_cast<std::int16_t>(playback_.main_volume_right_level()))};
        if (address == irq_address)
            return {SpuRegisterStatus::success, irq_address_};
        if (address == transfer_address)
            return {SpuRegisterStatus::success, transfer_.transfer_address()};
        if (address == spu_control)
            return {SpuRegisterStatus::success, transfer_.spu_control()};
        if (address == transfer_control)
            return {SpuRegisterStatus::success, transfer_.transfer_control()};
        if (address == spu_status)
            return {SpuRegisterStatus::success, transfer_.status()};
        if (address == transfer_fifo)
            return {SpuRegisterStatus::write_only, 0U};
        if (address == endx_low) {
            return {SpuRegisterStatus::success,
                static_cast<std::uint16_t>(playback_.endx_mask() & 0xFFFFU)};
        }
        if (address == endx_high) {
            return {SpuRegisterStatus::success,
                static_cast<std::uint16_t>((playback_.endx_mask() >> 16U) & 0x00FFU)};
        }
        if (address == key_on_low || address == key_on_high ||
            address == key_off_low || address == key_off_high) {
            return {SpuRegisterStatus::write_only, 0U};
        }
        return {SpuRegisterStatus::unmapped, 0U};
    }

    auto write16(std::uint32_t address, std::uint16_t value) noexcept
        -> SpuRegisterStatus {
        if ((address & 1U) != 0U) return SpuRegisterStatus::unaligned;
        if (address >= voice_base && address < voice_end) {
            const auto offset = address - voice_base;
            if ((offset % 0x10U) == 0x0CU) return SpuRegisterStatus::read_only;
            return registers_.write(offset / 0x10U, offset % 0x10U, value)
                ? SpuRegisterStatus::success : SpuRegisterStatus::unmapped;
        }
        switch (address) {
        case main_volume_left:
            main_volume_left_ = value;
            playback_.set_main_volume_registers(main_volume_left_, main_volume_right_);
            return SpuRegisterStatus::success;
        case main_volume_right:
            main_volume_right_ = value;
            playback_.set_main_volume_registers(main_volume_left_, main_volume_right_);
            return SpuRegisterStatus::success;
        case reverb_output_volume_left:
            reverb_output_volume_left_ = value;
            reverb_.set_output_volumes(reverb_output_volume_left_, reverb_output_volume_right_);
            return SpuRegisterStatus::success;
        case reverb_output_volume_right:
            reverb_output_volume_right_ = value;
            reverb_.set_output_volumes(reverb_output_volume_left_, reverb_output_volume_right_);
            return SpuRegisterStatus::success;
        case reverb_work_area_start:
            reverb_.set_work_area_start(value);
            return SpuRegisterStatus::success;
        case reverb_send_low:
            reverb_send_low_ = value;
            return SpuRegisterStatus::success;
        case reverb_send_high:
            reverb_send_high_ = static_cast<std::uint16_t>(value & 0x00FFU);
            return SpuRegisterStatus::success;
        case cd_volume_left:
            cd_volume_left_ = value;
            return SpuRegisterStatus::success;
        case cd_volume_right:
            cd_volume_right_ = value;
            return SpuRegisterStatus::success;
        case current_main_volume_left:
        case current_main_volume_right:
            return SpuRegisterStatus::read_only;
        case key_on_low: registers_.write_key_on_low(value); return SpuRegisterStatus::success;
        case key_on_high: registers_.write_key_on_high(value); return SpuRegisterStatus::success;
        case key_off_low: registers_.write_key_off_low(value); return SpuRegisterStatus::success;
        case key_off_high: registers_.write_key_off_high(value); return SpuRegisterStatus::success;
        case irq_address:
            irq_address_ = value;
            return SpuRegisterStatus::success;
        case transfer_address:
            transfer_.set_transfer_address(value);
            return SpuRegisterStatus::success;
        case transfer_fifo:
            return transfer_.write_fifo(value)
                ? SpuRegisterStatus::success : SpuRegisterStatus::unmapped;
        case spu_control:
            transfer_.write_spu_control(value);
            return SpuRegisterStatus::success;
        case transfer_control:
            return transfer_.write_transfer_control(value)
                ? SpuRegisterStatus::success : SpuRegisterStatus::unmapped;
        case endx_low:
        case endx_high:
        case spu_status: return SpuRegisterStatus::read_only;
        default:
            if (address >= reverb_config_base && address < reverb_config_end)
                return reverb_.write_register(
                    (address - reverb_config_base) / 2U, value)
                    ? SpuRegisterStatus::success : SpuRegisterStatus::unmapped;
            return SpuRegisterStatus::unmapped;
        }
    }

    [[nodiscard]] auto read32(std::uint32_t address) const noexcept
        -> SpuRegisterRead32 {
        if ((address & 3U) != 0U) return {SpuRegisterStatus::unaligned, 0U};
        const auto low = read16(address);
        const auto high = read16(address + 2U);
        if (low.status != SpuRegisterStatus::success) return {low.status, 0U};
        if (high.status != SpuRegisterStatus::success) return {high.status, 0U};
        return {SpuRegisterStatus::success,
            static_cast<std::uint32_t>(low.value) |
            (static_cast<std::uint32_t>(high.value) << 16U)};
    }

    [[nodiscard]] auto transfer() noexcept -> SpuMemoryTransfer& { return transfer_; }
    [[nodiscard]] auto transfer() const noexcept -> const SpuMemoryTransfer& { return transfer_; }

    auto capture_sample(
        std::int16_t cd_left, std::int16_t cd_right,
        const SpuCaptureVoiceSamples& voices) noexcept -> void {
        if ((transfer_.transfer_control() & 0x000CU) == 0U) return;
        const auto offset = static_cast<std::uint32_t>(capture_index_) * 2U;
        ram_.write_spu16(offset, static_cast<std::uint16_t>(cd_left));
        ram_.write_spu16(0x0400U + offset, static_cast<std::uint16_t>(cd_right));
        ram_.write_spu16(0x0800U + offset, static_cast<std::uint16_t>(voices.voice1));
        ram_.write_spu16(0x0C00U + offset, static_cast<std::uint16_t>(voices.voice3));
        capture_index_ = static_cast<std::uint16_t>((capture_index_ + 1U) & 0x01FFU);
    }

    [[nodiscard]] auto reverb_send_mask() const noexcept -> std::uint32_t {
        return static_cast<std::uint32_t>(reverb_send_low_) |
            (static_cast<std::uint32_t>(reverb_send_high_ & 0x00FFU) << 16U);
    }

    [[nodiscard]] auto cd_reverb_enabled() const noexcept -> bool {
        return (transfer_.spu_control() & 0x0004U) != 0U;
    }

    [[nodiscard]] auto process_reverb(
        std::int16_t input_left, std::int16_t input_right) noexcept -> SpuReverbSample {
        return reverb_.process(input_left, input_right,
            (transfer_.spu_control() & 0x0080U) != 0U);
    }

    [[nodiscard]] auto apply_reverb_output_volume(
        SpuReverbSample sample) const noexcept -> SpuReverbSample {
        return reverb_.apply_output_volume(sample);
    }

    [[nodiscard]] auto reverb() noexcept -> SpuReverb& { return reverb_; }

    [[nodiscard]] auto cd_volume_left_value() const noexcept -> std::uint16_t { return cd_volume_left_; }
    [[nodiscard]] auto cd_volume_right_value() const noexcept -> std::uint16_t { return cd_volume_right_; }

    auto reset() noexcept -> void {
        transfer_.reset();
        capture_index_ = 0U;
        irq_address_ = 0U;
        cd_volume_left_ = 0U;
        cd_volume_right_ = 0U;
        reverb_.reset();
        reverb_output_volume_left_ = 0U;
        reverb_output_volume_right_ = 0U;
        reverb_send_low_ = 0U;
        reverb_send_high_ = 0U;
        main_volume_left_ = 0x3FFFU;
        main_volume_right_ = 0x3FFFU;
        playback_.set_main_volume_registers(main_volume_left_, main_volume_right_);
    }

    auto write32(std::uint32_t address, std::uint32_t value) noexcept
        -> SpuRegisterStatus {
        if ((address & 3U) != 0U) return SpuRegisterStatus::unaligned;
        const auto low = write16(address, static_cast<std::uint16_t>(value & 0xFFFFU));
        if (low != SpuRegisterStatus::success) return low;
        return write16(address + 2U, static_cast<std::uint16_t>(value >> 16U));
    }

private:
    static auto on_spu_ram_access(void* context, std::uint32_t address) noexcept -> void {
        auto* self = static_cast<SpuRegisterFile*>(context);
        if (self != nullptr) self->handle_spu_ram_access(address);
    }

    auto handle_spu_ram_access(std::uint32_t address) noexcept -> void {
        if ((transfer_.spu_control() & 0x0040U) == 0U ||
            address != (static_cast<std::uint32_t>(irq_address_) << 3U))
            return;
        transfer_.set_irq_flag();
        if (interrupt_controller_ != nullptr)
            interrupt_controller_->request(1U << 9U);
    }

    SpuRam& ram_;
    SpuMemoryTransfer transfer_;
    SpuVoiceRegisterBank& registers_;
    SpuVoicePlaybackBank& playback_;
    std::uint16_t cd_volume_left_{};
    std::uint16_t cd_volume_right_{};
    SpuReverb reverb_;
    std::uint16_t reverb_output_volume_left_{};
    std::uint16_t reverb_output_volume_right_{};
    std::uint16_t reverb_send_low_{};
    std::uint16_t reverb_send_high_{};
    std::uint16_t main_volume_left_{0x3FFFU};
    std::uint16_t main_volume_right_{0x3FFFU};
    std::uint16_t irq_address_{};
    std::uint16_t capture_index_{};
    InterruptController* interrupt_controller_{};
};

} // namespace nemesis::mips
