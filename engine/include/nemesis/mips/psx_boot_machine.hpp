#pragma once

#include <nemesis/disc/disc_image.hpp>
#include <nemesis/disc/disc_image_track_source.hpp>
#include <nemesis/mips/interpreter.hpp>
#include <nemesis/mips/psx_bus.hpp>
#include <nemesis/mips/psx_exe_loader.hpp>

#include <cstddef>
#include <filesystem>
#include <span>
#include <utility>

namespace nemesis::mips {

// Owns the CPU, bus, disc image and the non-owning CD-ROM adapter as one
// lifetime unit. This prevents a mounted DiscImageTrackSource from outliving
// the DiscImage it references. It prepares the BIOS entry environment; it
// does not claim that a real firmware image has completed a disc boot.
enum class PsxBootMachineMediaError : unsigned char {
    none,
    cue_open_failed,
    bios_not_loaded
};

class PsxBootMachine final {
public:
    PsxBootMachine() noexcept : disc_source_(disc_image_) {}

    ~PsxBootMachine() {
        bus_.set_cdrom_sector_source(nullptr);
    }

    PsxBootMachine(const PsxBootMachine&) = delete;
    auto operator=(const PsxBootMachine&) -> PsxBootMachine& = delete;
    PsxBootMachine(PsxBootMachine&&) = delete;
    auto operator=(PsxBootMachine&&) -> PsxBootMachine& = delete;

    [[nodiscard]] auto load_bios_rom(
        std::span<const std::byte> image) noexcept -> bool {
        if (!bus_.load_bios_rom(image)) return false;
        bios_loaded_ = true;
        return true;
    }

    auto unload_bios_rom() noexcept -> void {
        cpu_.reset();
        bus_.unload_bios_rom();
        bios_loaded_ = false;
    }

    [[nodiscard]] auto insert_disc(
        const std::filesystem::path& cue_path) -> PsxBootMachineMediaError {
        auto opened = nemesis::disc::DiscImage::open(cue_path);
        if (!opened) return PsxBootMachineMediaError::cue_open_failed;

        // Stop CD-ROM activity and detach the old non-owning source before
        // replacing the image. The adapter itself points at disc_image_'s
        // stable member address, and is rebound after the move assignment.
        bus_.set_cdrom_sector_source(nullptr);
        bus_.reset_devices();
        disc_image_ = std::move(opened.image);
        disc_source_ = nemesis::disc::DiscImageTrackSource{disc_image_};
        disc_loaded_ = true;
        bus_.set_cdrom_sector_source(&disc_source_);
        return PsxBootMachineMediaError::none;
    }

    auto eject_disc() noexcept -> void {
        bus_.set_cdrom_sector_source(nullptr);
        bus_.reset_devices();
        disc_image_ = nemesis::disc::DiscImage{};
        disc_source_ = nemesis::disc::DiscImageTrackSource{disc_image_};
        disc_loaded_ = false;
    }

    [[nodiscard]] auto reset_for_bios_boot() noexcept -> PsxBootMachineMediaError {
        if (!bios_loaded_) return PsxBootMachineMediaError::bios_not_loaded;
        bus_.reset_devices();
        bus_.set_cdrom_sector_source(disc_loaded_ ? &disc_source_ : nullptr);
        cpu_.reset_to_bios_entry();
        return PsxBootMachineMediaError::none;
    }

    // Development handoff: discover SYSTEM.CNF and load its PS-X EXE target
    // directly into guest RAM. This deliberately bypasses BIOS execution.
    [[nodiscard]] auto load_disc_executable(
        std::span<std::uint8_t> directory_scratch,
        std::span<std::uint8_t> system_cnf_scratch,
        std::span<std::byte> executable_buffer) noexcept
        -> PsxDiscBootResult {
        if (!disc_loaded_)
            return {PsxDiscBootError::disc_not_loaded};
        return load_psx_exe_from_disc(
            disc_source_, cpu_, bus_, directory_scratch,
            system_cnf_scratch, executable_buffer);
    }

    [[nodiscard]] auto load_disc_executable(
        std::uint8_t data_track_number,
        std::span<std::uint8_t> directory_scratch,
        std::span<std::uint8_t> system_cnf_scratch,
        std::span<std::byte> executable_buffer) noexcept
        -> PsxDiscBootResult {
        if (!disc_loaded_)
            return {PsxDiscBootError::disc_not_loaded};
        return load_psx_exe_from_disc(
            disc_source_, data_track_number, cpu_, bus_,
            directory_scratch, system_cnf_scratch, executable_buffer);
    }

    [[nodiscard]] auto step() noexcept -> StepResult {
        return step_instruction(cpu_, bus_);
    }

    [[nodiscard]] auto bios_loaded() const noexcept -> bool {
        return bios_loaded_;
    }

    [[nodiscard]] auto disc_loaded() const noexcept -> bool {
        return disc_loaded_;
    }

    [[nodiscard]] auto cpu() noexcept -> CpuState& { return cpu_; }
    [[nodiscard]] auto cpu() const noexcept -> const CpuState& { return cpu_; }
    [[nodiscard]] auto bus() noexcept -> PsxBus& { return bus_; }
    [[nodiscard]] auto bus() const noexcept -> const PsxBus& { return bus_; }
    [[nodiscard]] auto disc_image() const noexcept -> const nemesis::disc::DiscImage& {
        return disc_image_;
    }

private:
    // PsxBus must outlive the attached source; the source must outlive every
    // CD-ROM operation. The destructor explicitly detaches it before teardown.
    PsxBus bus_{};
    CpuState cpu_{};
    nemesis::disc::DiscImage disc_image_{};
    nemesis::disc::DiscImageTrackSource disc_source_;
    bool bios_loaded_{};
    bool disc_loaded_{};
};

} // namespace nemesis::mips
