#pragma once

#include <nemesis/mips/interrupt_controller.hpp>
#include <nemesis/mips/cdrom_sector_source.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// Functional PS1 CD-ROM register model with CPU-cycle-paced sector delivery.
// Drive seek/rotation latency and exact hardware command timing are approximated.
class CdromController final {
public:
    static constexpr std::uint32_t base_address = 0x1F801800U;
    static constexpr std::uint32_t irq_line = 1U << 2U;
    static constexpr std::size_t fifo_capacity = 16U;
    // Two unrequested sectors are retained as a deterministic bounded
    // approximation. This is not a claim about the physical decoder SRAM size.
    static constexpr std::size_t decoder_queue_capacity = 2U;
    // 33.8688 MHz / 75 sectors per second. Double-speed mode halves this
    // interval. This is a deterministic baseline, not a full spindle model.
    static constexpr std::uint32_t normal_sector_period_cycles = 451584U;

    static constexpr std::uint8_t command_getstat = 0x01U;
    static constexpr std::uint8_t command_setloc = 0x02U;
    static constexpr std::uint8_t command_read_n = 0x06U;
    static constexpr std::uint8_t command_stop = 0x08U;
    static constexpr std::uint8_t command_pause = 0x09U;
    static constexpr std::uint8_t command_init = 0x0AU;
    static constexpr std::uint8_t command_mute = 0x0BU;
    static constexpr std::uint8_t command_demute = 0x0CU;
    static constexpr std::uint8_t command_setfilter = 0x0DU;
    static constexpr std::uint8_t command_setmode = 0x0EU;
    static constexpr std::uint8_t command_getparam = 0x0FU;
    static constexpr std::uint8_t command_read_s = 0x1BU;
    static constexpr std::uint8_t command_getlocl = 0x10U;
    static constexpr std::uint8_t command_gettn = 0x13U;
    static constexpr std::uint8_t command_gettd = 0x14U;

    auto set_sector_source(CdromSectorSource* source) noexcept -> void {
        sector_source_ = source;
    }

    auto set_xa_adpcm_sink(XaAdpcmSectorSink* sink) noexcept -> void {
        xa_sink_ = sink;
        if (xa_sink_ != nullptr) xa_sink_->set_audio_muted(xa_audio_muted_);
    }

    [[nodiscard]] auto xa_audio_muted() const noexcept -> bool { return xa_audio_muted_; }

    [[nodiscard]] auto dma_data_available() const noexcept -> std::size_t {
        return request_data_ && data_fifo_position_ <= data_fifo_size_
            ? data_fifo_size_ - data_fifo_position_ : 0U;
    }

    [[nodiscard]] auto read_dma_word(std::uint32_t& value) noexcept -> bool {
        if (dma_data_available() < sizeof(std::uint32_t)) return false;
        value = static_cast<std::uint32_t>(data_fifo_[data_fifo_position_]) |
            (static_cast<std::uint32_t>(data_fifo_[data_fifo_position_ + 1U]) << 8U) |
            (static_cast<std::uint32_t>(data_fifo_[data_fifo_position_ + 2U]) << 16U) |
            (static_cast<std::uint32_t>(data_fifo_[data_fifo_position_ + 3U]) << 24U);
        data_fifo_position_ += sizeof(std::uint32_t);
        if (data_fifo_position_ >= data_fifo_size_) {
            request_data_ = false;
            data_fifo_position_ = 0U;
            data_fifo_size_ = 0U;
        }
        return true;
    }

    [[nodiscard]] auto read_register(
        std::uint32_t offset, std::uint8_t& value) noexcept -> bool {
        if (offset >= 4U) return false;
        if (offset == 0U) {
            value = status_register();
            return true;
        }
        if (offset == 1U) {
            value = pop(response_fifo_, response_head_, response_size_);
            return true;
        }
        if (offset == 2U) {
            if (!request_data_ || data_fifo_size_ == 0U) {
                value = 0U;
            } else if (data_fifo_position_ < data_fifo_size_) {
                value = data_fifo_[data_fifo_position_++];
                if (data_fifo_position_ >= data_fifo_size_) {
                    request_data_ = false;
                    data_fifo_position_ = 0U;
                    data_fifo_size_ = 0U;
                }
            }
            return true;
        }
        value = (index_ == 1U || index_ == 3U)
            ? interrupt_flags_ : interrupt_enable_;
        return true;
    }

    auto write_register(
        std::uint32_t offset, std::uint8_t value,
        InterruptController& interrupts) noexcept -> bool {
        if (offset >= 4U) return false;
        if (offset == 0U) {
            index_ = static_cast<std::uint8_t>(value & 0x03U);
            return true;
        }
        if (offset == 1U) {
            if (index_ == 0U) execute_command(value, interrupts);
            return true;
        }
        if (offset == 2U) {
            if (index_ == 0U) {
                (void)push(parameter_fifo_, parameter_head_, parameter_size_, value);
            } else if (index_ == 1U) {
                interrupt_enable_ = static_cast<std::uint8_t>(value & 0x1FU);
                refresh_interrupt(interrupts);
            }
            return true;
        }
        if (index_ == 0U) {
            request_data_ = (value & 0x80U) != 0U;
            if (!request_data_) {
                data_fifo_position_ = 0U;
                data_fifo_size_ = 0U;
            } else {
                promote_queued_sector();
            }
            return true;
        }
        if (index_ == 1U) {
            interrupt_flags_ = static_cast<std::uint8_t>(
                interrupt_flags_ & static_cast<std::uint8_t>(~(value & 0x1FU)));
            if (interrupt_flags_ == 0U) {
                if (pending_data_interrupt_) {
                    pending_data_interrupt_ = false;
                    raise_interrupt(1U, interrupts);
                } else {
                    interrupts.write_status(~irq_line);
                }
            } else {
                refresh_interrupt(interrupts);
            }
            return true;
        }
        return true;
    }

    [[nodiscard]] auto status() const noexcept -> std::uint8_t {
        return status_register();
    }

    auto advance_cpu_cycles(
        std::uint32_t cycles, InterruptController& interrupts) noexcept -> void {
        if (!reading_) return;

        const auto period = (mode_ & 0x80U) != 0U
            ? normal_sector_period_cycles / 2U
            : normal_sector_period_cycles;
        auto accumulated = static_cast<std::uint64_t>(sector_cycle_accumulator_) + cycles;
        while (accumulated >= period && reading_) {
            accumulated -= period;
            const auto sector_lba = target_lba_;
            bool consumed_as_xa = false;
            bool suppress_cpu_delivery = false;
            if ((mode_ & 0x48U) != 0U && sector_source_ != nullptr) {
                XaAdpcmSectorInfo xa_info{};
                std::array<std::uint8_t, 2304U> xa_payload{};
                if (sector_source_->read_xa_adpcm_sector(
                        sector_lba, xa_info, xa_payload)) {
                    const bool audio_realtime = (xa_info.submode & 0x44U) == 0x44U;
                    if (audio_realtime) {
                        const bool filter_match = xa_info.file_number == filter_file_ &&
                            xa_info.channel_number == filter_channel_;
                        const bool filter_enabled = (mode_ & 0x08U) != 0U;
                        const bool xa_enabled = (mode_ & 0x40U) != 0U;
                        if (xa_enabled && (!filter_enabled || filter_match)) {
                            if (xa_sink_ != nullptr) {
                                xa_sink_->submit_xa_sector(sector_lba, xa_info,
                                    std::span<const std::uint8_t, 2304U>(xa_payload));
                            }
                            consumed_as_xa = true;
                        } else if (filter_enabled) {
                            suppress_cpu_delivery = true;
                        }
                    }
                }
            }

            if (!consumed_as_xa && !suppress_cpu_delivery) {
                std::array<std::uint8_t, 2048U> incoming{};
                if (sector_source_ == nullptr ||
                    !sector_source_->read_user_data_sector(sector_lba, incoming)) {
                    sector_cycle_accumulator_ = 0U;
                    command_error(interrupts);
                    return;
                }
                enqueue_decoder_sector(incoming);
            }
            ++target_lba_;
            last_sector_header_valid_ = sector_source_ != nullptr &&
                sector_source_->read_sector_header(sector_lba, last_sector_header_);
            if (!consumed_as_xa && !suppress_cpu_delivery)
                raise_or_defer_data_interrupt(interrupts);
            if (single_sector_read_) {
                reading_ = false;
                status_ &= static_cast<std::uint8_t>(~(1U << 5U));
            }
        }
        sector_cycle_accumulator_ = static_cast<std::uint32_t>(accumulated);
    }

    [[nodiscard]] auto interrupt_flags() const noexcept -> std::uint8_t {
        return interrupt_flags_;
    }

    [[nodiscard]] auto interrupt_enable() const noexcept -> std::uint8_t {
        return interrupt_enable_;
    }

    [[nodiscard]] auto mode() const noexcept -> std::uint8_t { return mode_; }
    [[nodiscard]] auto filter_file() const noexcept -> std::uint8_t { return filter_file_; }
    [[nodiscard]] auto filter_channel() const noexcept -> std::uint8_t { return filter_channel_; }
    [[nodiscard]] auto target_msf() const noexcept -> const std::array<std::uint8_t, 3>& {
        return target_msf_;
    }

    auto reset(InterruptController& interrupts) noexcept -> void {
        index_ = 0U;
        status_ = 0U;
        mode_ = 0U;
        filter_file_ = 0U;
        filter_channel_ = 0U;
        interrupt_enable_ = 0U;
        interrupt_flags_ = 0U;
        request_data_ = false;
        reading_ = false;
        single_sector_read_ = false;
        pending_data_interrupt_ = false;
        sector_cycle_accumulator_ = 0U;
        target_msf_ = {};
        target_lba_ = 0U;
        target_valid_ = false;
        data_fifo_position_ = 0U;
        data_fifo_size_ = 0U;
        data_fifo_ = {};
        clear_decoder_queue();
        last_sector_header_ = {};
        last_sector_header_valid_ = false;
        response_head_ = 0U;
        response_size_ = 0U;
        parameter_head_ = 0U;
        parameter_size_ = 0U;
        response_fifo_ = {};
        parameter_fifo_ = {};
        interrupts.write_status(~irq_line);
    }

private:
    template <std::size_t N>
    [[nodiscard]] static auto push(
        std::array<std::uint8_t, N>& fifo, std::size_t head,
        std::size_t& size, std::uint8_t value) noexcept -> bool {
        if (size >= N) return false;
        fifo[(head + size) % N] = value;
        ++size;
        return true;
    }

    template <std::size_t N>
    [[nodiscard]] static auto pop(
        const std::array<std::uint8_t, N>& fifo, std::size_t& head,
        std::size_t& size) noexcept -> std::uint8_t {
        if (size == 0U) return 0U;
        const auto value = fifo[head];
        head = (head + 1U) % N;
        --size;
        return value;
    }

    auto clear_decoder_queue() noexcept -> void {
        decoder_queue_head_ = 0U;
        decoder_queue_size_ = 0U;
    }

    auto enqueue_decoder_sector(const std::array<std::uint8_t, 2048U>& sector) noexcept -> void {
        // Approximation: retain the newest two unrequested sectors. If full,
        // discard the oldest unrequested entry; the BFRD-locked buffer is separate.
        if (decoder_queue_size_ == decoder_queue_capacity) {
            decoder_queue_head_ = (decoder_queue_head_ + 1U) % decoder_queue_capacity;
            --decoder_queue_size_;
        }
        const auto tail = (decoder_queue_head_ + decoder_queue_size_) % decoder_queue_capacity;
        decoder_queue_[tail] = sector;
        ++decoder_queue_size_;
        promote_queued_sector();
    }

    auto promote_queued_sector() noexcept -> void {
        if (!request_data_ || data_fifo_size_ != 0U || decoder_queue_size_ == 0U)
            return;
        data_fifo_ = decoder_queue_[decoder_queue_head_];
        decoder_queue_head_ = (decoder_queue_head_ + 1U) % decoder_queue_capacity;
        --decoder_queue_size_;
        data_fifo_position_ = 0U;
        data_fifo_size_ = data_fifo_.size();
    }

    [[nodiscard]] auto status_register() const noexcept -> std::uint8_t {
        std::uint8_t value = index_;
        if (parameter_size_ == 0U) value |= 1U << 3U;
        if (parameter_size_ >= fifo_capacity) value |= 1U << 4U;
        if (response_size_ != 0U) value |= 1U << 5U;
        if (request_data_ && data_fifo_position_ < data_fifo_size_) value |= 1U << 6U;
        return value;
    }

    [[nodiscard]] static auto from_bcd(std::uint8_t value,
                                       std::uint8_t limit,
                                       std::uint8_t& decoded) noexcept -> bool {
        const auto high = static_cast<std::uint8_t>(value >> 4U);
        const auto low = static_cast<std::uint8_t>(value & 0x0FU);
        if (high > 9U || low > 9U) return false;
        decoded = static_cast<std::uint8_t>(high * 10U + low);
        return decoded < limit;
    }

    [[nodiscard]] static constexpr auto to_bcd(std::uint8_t value) noexcept
        -> std::uint8_t {
        return static_cast<std::uint8_t>(((value / 10U) << 4U) | (value % 10U));
    }

    auto raise_interrupt(std::uint8_t code,
                         InterruptController& interrupts) noexcept -> void {
        if (code == 0U || code > 5U) return;
        interrupt_flags_ = static_cast<std::uint8_t>(1U << (code - 1U));
        refresh_interrupt(interrupts);
    }

    auto raise_or_defer_data_interrupt(
        InterruptController& interrupts) noexcept -> void {
        if (interrupt_flags_ != 0U) {
            // The CD-ROM exposes one interrupt type at a time. Keep one
            // undelivered data-ready event behind the current response.
            pending_data_interrupt_ = true;
            return;
        }
        raise_interrupt(1U, interrupts);
    }

    auto refresh_interrupt(InterruptController& interrupts) noexcept -> void {
        if ((interrupt_flags_ & interrupt_enable_ & 0x1FU) != 0U)
            interrupts.request(irq_line);
    }

    auto respond_status(std::uint8_t irq_code,
                        InterruptController& interrupts) noexcept -> void {
        (void)push(response_fifo_, response_head_, response_size_, status_);
        raise_interrupt(irq_code, interrupts);
    }

    auto command_error(InterruptController& interrupts,
                        std::uint8_t error_code = 0x20U) noexcept -> void {
        reading_ = false;
        single_sector_read_ = false;
        pending_data_interrupt_ = false;
        sector_cycle_accumulator_ = 0U;
        status_ &= static_cast<std::uint8_t>(~(1U << 5U));
        status_ |= 0x01U;
        parameter_head_ = 0U;
        parameter_size_ = 0U;
        data_fifo_position_ = 0U;
        data_fifo_size_ = 0U;
        clear_decoder_queue();
        (void)push(response_fifo_, response_head_, response_size_, status_);
        (void)push(response_fifo_, response_head_, response_size_, error_code);
        raise_interrupt(5U, interrupts);
    }

    auto execute_command(std::uint8_t command,
                         InterruptController& interrupts) noexcept -> void {
        status_ &= static_cast<std::uint8_t>(~0x01U);
        switch (command) {
        case command_getstat:
            if (parameter_size_ != 0U) { command_error(interrupts); return; }
            respond_status(3U, interrupts);
            return;
        case command_setloc: {
            if (parameter_size_ != 3U) { command_error(interrupts); return; }
            std::array<std::uint8_t, 3> encoded{};
            std::array<std::uint8_t, 3> decoded{};
            for (std::size_t i = 0U; i < decoded.size(); ++i) {
                encoded[i] = pop(parameter_fifo_, parameter_head_, parameter_size_);
                const auto limit = i == 0U ? 100U : (i == 1U ? 60U : 75U);
                if (!from_bcd(encoded[i], static_cast<std::uint8_t>(limit), decoded[i])) {
                    command_error(interrupts);
                    return;
                }
            }
            target_msf_ = encoded;
            target_lba_ = static_cast<std::uint32_t>(decoded[0]) * 4500U +
                static_cast<std::uint32_t>(decoded[1]) * 75U + decoded[2];
            target_valid_ = true;
            respond_status(3U, interrupts);
            return;
        }
        case command_setmode:
            if (parameter_size_ != 1U) { command_error(interrupts); return; }
            mode_ = pop(parameter_fifo_, parameter_head_, parameter_size_);
            respond_status(3U, interrupts);
            return;
        case command_setfilter:
            if (parameter_size_ != 2U) { command_error(interrupts); return; }
            filter_file_ = pop(parameter_fifo_, parameter_head_, parameter_size_);
            filter_channel_ = pop(parameter_fifo_, parameter_head_, parameter_size_);
            respond_status(3U, interrupts);
            return;
        case command_getparam:
            if (parameter_size_ != 0U) { command_error(interrupts); return; }
            (void)push(response_fifo_, response_head_, response_size_, status_);
            (void)push(response_fifo_, response_head_, response_size_, mode_);
            (void)push(response_fifo_, response_head_, response_size_, filter_file_);
            (void)push(response_fifo_, response_head_, response_size_, filter_channel_);
            raise_interrupt(3U, interrupts);
            return;
        case command_getlocl:
            if (parameter_size_ != 0U) {
                command_error(interrupts);
                return;
            }
            if (!last_sector_header_valid_) {
                command_error(interrupts, 0x80U);
                return;
            }
            for (const auto byte : last_sector_header_)
                (void)push(response_fifo_, response_head_, response_size_, byte);
            raise_interrupt(3U, interrupts);
            return;
        case command_gettn: {
            if (parameter_size_ != 0U || sector_source_ == nullptr) {
                command_error(interrupts);
                return;
            }
            std::uint8_t first_track = 0U;
            std::uint8_t last_track = 0U;
            if (!sector_source_->get_track_range(first_track, last_track) ||
                first_track == 0U || last_track < first_track) {
                command_error(interrupts);
                return;
            }
            (void)push(response_fifo_, response_head_, response_size_, status_);
            (void)push(response_fifo_, response_head_, response_size_, to_bcd(first_track));
            (void)push(response_fifo_, response_head_, response_size_, to_bcd(last_track));
            raise_interrupt(3U, interrupts);
            return;
        }
        case command_gettd: {
            if (parameter_size_ != 1U || sector_source_ == nullptr) {
                command_error(interrupts);
                return;
            }
            std::uint8_t track_number = 0U;
            const auto encoded_track = pop(parameter_fifo_, parameter_head_, parameter_size_);
            if (!from_bcd(encoded_track, 100U, track_number)) {
                command_error(interrupts);
                return;
            }
            std::uint32_t absolute_lba = 0U;
            const bool found = track_number == 0U
                ? sector_source_->get_lead_out_lba(absolute_lba)
                : sector_source_->get_track_start_lba(track_number, absolute_lba);
            const auto minutes = absolute_lba / 4500U;
            if (!found || minutes > 99U) {
                command_error(interrupts);
                return;
            }
            const auto seconds = (absolute_lba / 75U) % 60U;
            (void)push(response_fifo_, response_head_, response_size_, status_);
            (void)push(response_fifo_, response_head_, response_size_,
                       to_bcd(static_cast<std::uint8_t>(minutes)));
            (void)push(response_fifo_, response_head_, response_size_,
                       to_bcd(static_cast<std::uint8_t>(seconds)));
            raise_interrupt(3U, interrupts);
            return;
        }
        case command_init:
            if (parameter_size_ != 0U) { command_error(interrupts); return; }
            status_ = 0U;
            reading_ = false;
            single_sector_read_ = false;
            pending_data_interrupt_ = false;
            sector_cycle_accumulator_ = 0U;
            mode_ = 0U;
            xa_audio_muted_ = false;
            if (xa_sink_ != nullptr) xa_sink_->set_audio_muted(false);
            filter_file_ = 0U;
            filter_channel_ = 0U;
            target_msf_ = {};
            target_lba_ = 0U;
            target_valid_ = false;
            request_data_ = false;
            data_fifo_position_ = 0U;
            data_fifo_size_ = 0U;
            clear_decoder_queue();
            last_sector_header_ = {};
            last_sector_header_valid_ = false;
            respond_status(3U, interrupts);
            return;
        case command_pause:
        case command_stop:
            if (parameter_size_ != 0U) { command_error(interrupts); return; }
            reading_ = false;
            single_sector_read_ = false;
            sector_cycle_accumulator_ = 0U;
            status_ &= static_cast<std::uint8_t>(~(1U << 5U));
            respond_status(3U, interrupts);
            return;
        case command_mute:
        case command_demute:
            if (parameter_size_ != 0U) { command_error(interrupts); return; }
            xa_audio_muted_ = command == command_mute;
            if (xa_sink_ != nullptr) xa_sink_->set_audio_muted(xa_audio_muted_);
            respond_status(3U, interrupts);
            return;
        case command_read_n:
        case command_read_s:
            if (parameter_size_ != 0U || sector_source_ == nullptr ||
                !target_valid_ || target_lba_ < 150U) {
                command_error(interrupts);
                return;
            }
            reading_ = true;
            single_sector_read_ = command == command_read_s;
            status_ |= 1U << 5U;
            sector_cycle_accumulator_ = 0U;
            data_fifo_position_ = 0U;
            data_fifo_size_ = 0U;
            clear_decoder_queue();
            last_sector_header_ = {};
            last_sector_header_valid_ = false;
            (void)push(response_fifo_, response_head_, response_size_, status_);
            // ReadN/ReadS first acknowledge the command with INT3. The first
            // sector-ready INT1 is delivered later, after its sector period;
            // if INT3 is still pending, INT1 is held until it is acknowledged.
            raise_interrupt(3U, interrupts);
            return;
        default:
            command_error(interrupts);
            return;
        }
    }

    std::array<std::uint8_t, fifo_capacity> response_fifo_{};
    std::array<std::uint8_t, fifo_capacity> parameter_fifo_{};
    std::array<std::uint8_t, 3> target_msf_{};
    std::array<std::uint8_t, 2048> data_fifo_{};
    std::array<std::uint8_t, 8> last_sector_header_{};
    bool last_sector_header_valid_{};
    std::array<std::array<std::uint8_t, 2048>, decoder_queue_capacity> decoder_queue_{};
    std::size_t decoder_queue_head_{};
    std::size_t decoder_queue_size_{};
    std::size_t data_fifo_position_{};
    std::size_t data_fifo_size_{};
    std::uint32_t target_lba_{};
    std::uint32_t sector_cycle_accumulator_{};
    CdromSectorSource* sector_source_{};
    XaAdpcmSectorSink* xa_sink_{};
    bool xa_audio_muted_{};
    bool target_valid_{};
    std::size_t response_head_{};
    std::size_t response_size_{};
    std::size_t parameter_head_{};
    std::size_t parameter_size_{};
    std::uint8_t index_{};
    std::uint8_t status_{};
    std::uint8_t mode_{};
    std::uint8_t filter_file_{};
    std::uint8_t filter_channel_{};
    std::uint8_t interrupt_enable_{};
    std::uint8_t interrupt_flags_{};
    bool request_data_{};
    bool reading_{};
    bool single_sector_read_{};
    bool pending_data_interrupt_{};
};

} // namespace nemesis::mips
