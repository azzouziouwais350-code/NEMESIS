#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <nemesis/mips/interrupt_controller.hpp>

namespace nemesis::mips {

struct Sio0Exchange {
    std::uint8_t data{0xFFU};
    bool acknowledge{};
};

class PsxDigitalPad final {
public:
    auto set_pressed_buttons(std::uint16_t pressed) noexcept -> void {
        pressed_buttons_ = pressed;
    }

    [[nodiscard]] auto pressed_buttons() const noexcept -> std::uint16_t {
        return pressed_buttons_;
    }

    auto set_analog_axes(
        std::uint8_t right_x, std::uint8_t right_y,
        std::uint8_t left_x, std::uint8_t left_y) noexcept -> void {
        axes_ = {right_x, right_y, left_x, left_y};
    }

    [[nodiscard]] auto analog_axes() const noexcept
        -> const std::array<std::uint8_t, 4U>& { return axes_; }

    [[nodiscard]] auto take_multitap_request() noexcept -> bool {
        const bool requested = multitap_requested_;
        multitap_requested_ = false;
        return requested;
    }

    [[nodiscard]] auto analog_mode() const noexcept -> bool { return analog_mode_; }
    [[nodiscard]] auto configuration_mode() const noexcept -> bool { return config_mode_; }

    [[nodiscard]] auto rumble_small_motor() const noexcept -> std::uint8_t {
        return rumble_small_;
    }
    [[nodiscard]] auto rumble_large_motor() const noexcept -> std::uint8_t {
        return rumble_large_;
    }

    auto select() noexcept -> void {
        selected_ = true;
        stage_ = Stage::command;
        response_index_ = 0U;
        payload_index_ = 0U;
    }

    auto deselect() noexcept -> void {
        selected_ = false;
        stage_ = Stage::idle;
        response_index_ = 0U;
        payload_index_ = 0U;
    }

    [[nodiscard]] auto exchange(std::uint8_t value) noexcept -> Sio0Exchange {
        if (!selected_) return {};
        if (stage_ == Stage::command) return begin_command(value);
        if (stage_ != Stage::payload || response_index_ >= response_length_)
            return {};

        process_payload(value);
        const auto response = response_[response_index_++];
        ++payload_index_;
        if (response_index_ >= response_length_) stage_ = Stage::idle;
        return {response, response_index_ < response_length_};
    }

private:
    enum class Stage : std::uint8_t { idle, command, payload };

    auto prepare_poll(bool config_reply) noexcept -> void {
        response_.fill(0x00U);
        response_[0] = config_reply ? 0xF3U :
            static_cast<std::uint8_t>(analog_mode_ ? 0x73U : 0x41U);
        response_[1] = 0x5AU;
        const auto buttons = static_cast<std::uint16_t>(~pressed_buttons_);
        response_[2] = static_cast<std::uint8_t>(buttons & 0xFFU);
        response_[3] = static_cast<std::uint8_t>((buttons >> 8U) & 0xFFU);
        if (analog_mode_ || config_reply) {
            for (std::size_t i = 0U; i < axes_.size(); ++i)
                response_[4U + i] = axes_[i];
        }
    }

    auto begin_command(std::uint8_t command) noexcept -> Sio0Exchange {
        command_ = command;
        response_index_ = 1U;
        payload_index_ = 0U;
        response_length_ = 8U;
        response_.fill(0x00U);

        if (command == 0x42U) {
            prepare_poll(config_mode_);
            response_length_ = (config_mode_ || analog_mode_) ? 8U : 4U;
        } else if (command == 0x43U) {
            if (config_mode_) {
                response_[0] = 0xF3U;
                response_[1] = 0x5AU;
                response_length_ = 8U;
            } else {
                prepare_poll(false);
                response_length_ = analog_mode_ ? 8U : 4U;
            }
        } else {
            if (!config_mode_) {
                stage_ = Stage::idle;
                return {};
            }
            response_[0] = 0xF3U;
            response_[1] = 0x5AU;
            switch (command) {
            case 0x44U:
                break;
            case 0x45U:
                response_[2] = 0x03U;
                response_[3] = 0x02U;
                response_[4] = analog_mode_ ? 0x01U : 0x00U;
                response_[5] = 0x02U;
                response_[6] = 0x01U;
                break;
            case 0x46U:
                break;
            case 0x47U:
                response_[4] = 0x02U;
                response_[6] = 0x01U;
                break;
            case 0x4CU:
                break;
            case 0x4DU:
                response_[2] = rumble_small_offset_;
                response_[3] = rumble_large_offset_;
                response_[4] = 0xFFU;
                response_[5] = 0xFFU;
                response_[6] = 0xFFU;
                response_[7] = 0xFFU;
                break;
            default:
                // Unimplemented configuration commands return the documented
                // F3 5A header followed by zeroes.
                break;
            }
        }

        stage_ = Stage::payload;
        return {response_[0], true};
    }

    auto process_payload(std::uint8_t value) noexcept -> void {
        if (command_ == 0x42U) {
            if (payload_index_ == 0U) multitap_requested_ = value == 0x01U;
            if (analog_mode_ && payload_index_ == 1U)
                rumble_small_ = value;
            if (analog_mode_ && payload_index_ == 2U)
                rumble_large_ = value;
            return;
        }

        if (command_ == 0x43U) {
            if (payload_index_ == 1U) {
                if (config_mode_) {
                    if (value == 0x00U) config_mode_ = false;
                } else if (value == 0x01U) {
                    config_mode_ = true;
                }
            }
            return;
        }

        switch (command_) {
        case 0x44U:
            if (payload_index_ == 1U && value <= 0x01U)
                analog_mode_ = value == 0x01U;
            if (payload_index_ == 2U) {
                const auto key = static_cast<std::uint8_t>(value & 0x03U);
                mode_locked_ = key == 0x03U;
            }
            break;
        case 0x46U:
            if (payload_index_ == 1U) {
                if (value == 0x00U) {
                    response_[4] = 0x01U; response_[5] = 0x02U;
                    response_[6] = 0x00U; response_[7] = 0x0AU;
                } else if (value == 0x01U) {
                    response_[4] = 0x01U; response_[5] = 0x01U;
                    response_[6] = 0x01U; response_[7] = 0x14U;
                }
            }
            break;
        case 0x4CU:
            if (payload_index_ == 1U)
                response_[5] = value == 0x00U ? 0x04U :
                    (value == 0x01U ? 0x07U : 0x00U);
            break;
        case 0x4DU:
            if (payload_index_ == 1U) rumble_small_offset_ = value;
            if (payload_index_ == 2U) rumble_large_offset_ = value;
            break;
        default:
            break;
        }
    }

    std::array<std::uint8_t, 8U> response_{};
    std::array<std::uint8_t, 4U> axes_{0x80U, 0x80U, 0x80U, 0x80U};
    std::uint16_t pressed_buttons_{};
    std::size_t response_index_{};
    std::size_t response_length_{};
    std::size_t payload_index_{};
    std::uint8_t command_{};
    std::uint8_t rumble_small_offset_{0xFFU};
    std::uint8_t rumble_large_offset_{0xFFU};
    std::uint8_t rumble_small_{};
    std::uint8_t rumble_large_{};
    bool selected_{};
    bool config_mode_{};
    bool analog_mode_{};
    bool mode_locked_{};
    bool multitap_requested_{};
    Stage stage_{Stage::idle};
};
class PsxMemoryCard final {
public:
    static constexpr std::size_t sector_size = 128U;
    static constexpr std::size_t sector_count = 1024U;
    static constexpr std::size_t image_size = sector_size * sector_count;

    PsxMemoryCard() : image_(image_size) { format_blank(); }

    auto format_blank() noexcept -> void {
        ++generation_;
        std::fill(image_.begin(), image_.end(), 0xFFU);
        image_[0] = 0x4DU;
        image_[1] = 0x43U;
        std::fill(image_.begin() + 2, image_.begin() + 127, 0U);
        image_[127] = checksum(std::span<const std::uint8_t>(
            image_.data(), 127U));
        for (std::size_t sector = 1U; sector < 16U; ++sector) {
            auto* frame = image_.data() + sector * sector_size;
            std::fill_n(frame, sector_size, 0U);
            frame[0] = 0xA0U;
            frame[127] = checksum(std::span<const std::uint8_t>(frame, 127U));
        }
        flag_ = 0x08U;
        reset_protocol();
    }

    [[nodiscard]] auto load_image(std::span<const std::uint8_t> image) noexcept -> bool {
        if (image.size() != image_size) return false;
        std::copy(image.begin(), image.end(), image_.begin());
        ++generation_;
        return true;
    }

    [[nodiscard]] auto generation() const noexcept -> std::uint64_t {
        return generation_;
    }

    [[nodiscard]] auto copy_image(std::span<std::uint8_t> destination) const noexcept -> bool {
        if (destination.size() != image_size) return false;
        std::copy(image_.begin(), image_.end(), destination.begin());
        return true;
    }

    [[nodiscard]] auto read_sector(
        std::uint16_t sector, std::span<std::uint8_t, sector_size> output) const noexcept
        -> bool {
        if (sector >= sector_count) return false;
        std::copy_n(image_.begin() + static_cast<std::size_t>(sector) * sector_size,
            sector_size, output.begin());
        return true;
    }

    [[nodiscard]] auto write_sector(
        std::uint16_t sector, std::span<const std::uint8_t, sector_size> input) noexcept
        -> bool {
        if (sector >= sector_count) return false;
        std::copy(input.begin(), input.end(),
            image_.begin() + static_cast<std::size_t>(sector) * sector_size);
        ++generation_;
        return true;
    }

    [[nodiscard]] auto image() const noexcept -> std::span<const std::uint8_t> {
        return std::span<const std::uint8_t>(image_.data(), image_.size());
    }

    auto select() noexcept -> void {
        selected_ = true;
        reset_protocol();
    }

    auto deselect() noexcept -> void {
        selected_ = false;
        reset_protocol();
    }

    [[nodiscard]] auto exchange(std::uint8_t value) noexcept -> Sio0Exchange {
        if (!selected_) return {};
        switch (stage_) {
        case Stage::command:
            previous_tx_ = value;
            if (value == 0x52U) {
                command_ = Command::read;
                stage_ = Stage::id_first;
                return {flag_, true};
            }
            if (value == 0x57U) {
                command_ = Command::write;
                stage_ = Stage::id_first;
                return {flag_, true};
            }
            if (value == 0x53U) {
                command_ = Command::get_id;
                stage_ = Stage::id_first;
                return {flag_, true};
            }
            stage_ = Stage::idle;
            return {};

        case Stage::id_first:
            previous_tx_ = value;
            stage_ = Stage::id_second;
            return {0x5AU, true};

        case Stage::id_second:
            previous_tx_ = value;
            if (command_ == Command::get_id) {
                stage_ = Stage::id_ack_first;
            } else if (command_ == Command::read) {
                stage_ = Stage::read_address_high;
            } else {
                stage_ = Stage::write_address_high;
            }
            return {0x5DU, true};

        case Stage::read_address_high:
            address_high_ = value;
            previous_tx_ = value;
            stage_ = Stage::read_address_low;
            return {0x00U, true};

        case Stage::read_address_low:
            address_low_ = value;
            previous_tx_ = value;
            sector_ = static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(address_high_) << 8U) | address_low_);
            sector_valid_ = sector_ < sector_count;
            checksum_ = static_cast<std::uint8_t>(address_high_ ^ address_low_);
            stage_ = Stage::read_ack_first;
            return {address_high_, true};

        case Stage::read_ack_first:
            stage_ = Stage::read_ack_second;
            return {0x5CU, true};

        case Stage::read_ack_second:
            stage_ = Stage::read_confirm_high;
            return {0x5DU, true};

        case Stage::read_confirm_high:
            stage_ = sector_valid_ ? Stage::read_confirm_low :
                Stage::read_confirm_low_invalid;
            return {static_cast<std::uint8_t>(
                sector_valid_ ? address_high_ : 0xFFU), true};

        case Stage::read_confirm_low_invalid:
            stage_ = Stage::idle;
            return {0xFFU, false};

        case Stage::read_confirm_low:
            stage_ = Stage::read_data;
            data_index_ = 0U;
            return {address_low_, true};

        case Stage::read_data: {
            const auto response = image_[
                static_cast<std::size_t>(sector_) * sector_size + data_index_];
            checksum_ ^= response;
            ++data_index_;
            if (data_index_ == sector_size) stage_ = Stage::read_checksum;
            return {response, true};
        }

        case Stage::read_checksum: {
            const auto response = checksum_;
            stage_ = Stage::read_end;
            return {response, true};
        }

        case Stage::read_end:
            stage_ = Stage::idle;
            return {0x47U, false};

        case Stage::write_address_high:
            address_high_ = value;
            previous_tx_ = value;
            stage_ = Stage::write_address_low;
            return {0x00U, true};

        case Stage::write_address_low:
            address_low_ = value;
            previous_tx_ = value;
            sector_ = static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(address_high_) << 8U) | address_low_);
            sector_valid_ = sector_ < sector_count;
            checksum_ = static_cast<std::uint8_t>(address_high_ ^ address_low_);
            data_index_ = 0U;
            stage_ = Stage::write_data;
            return {address_high_, true};

        case Stage::write_data: {
            write_buffer_[data_index_] = value;
            checksum_ ^= value;
            const auto response = previous_tx_;
            previous_tx_ = value;
            ++data_index_;
            if (data_index_ == sector_size) stage_ = Stage::write_checksum;
            return {response, true};
        }

        case Stage::write_checksum: {
            const auto response = previous_tx_;
            checksum_valid_ = value == checksum_;
            previous_tx_ = value;
            stage_ = Stage::write_ack_first;
            return {response, true};
        }

        case Stage::write_ack_first:
            stage_ = Stage::write_ack_second;
            return {0x5CU, true};

        case Stage::write_ack_second:
            stage_ = Stage::write_end;
            return {0x5DU, true};

        case Stage::write_end: {
            std::uint8_t response = 0x47U;
            if (!sector_valid_) {
                response = 0xFFU;
            } else if (!checksum_valid_) {
                response = 0x4EU;
            } else {
                (void)write_sector(sector_, write_buffer_);
                flag_ = static_cast<std::uint8_t>(flag_ & ~0x08U);
            }
            stage_ = Stage::idle;
            return {response, false};
        }

        case Stage::id_ack_first:
            stage_ = Stage::id_ack_second;
            return {0x5CU, true};

        case Stage::id_ack_second:
            stage_ = Stage::id_size_high;
            return {0x5DU, true};

        case Stage::id_size_high:
            stage_ = Stage::id_size_low;
            return {0x04U, true};

        case Stage::id_size_low:
            stage_ = Stage::id_tail;
            return {0x00U, true};

        case Stage::id_tail:
            stage_ = Stage::id_end;
            return {0x00U, true};

        case Stage::id_end:
            stage_ = Stage::idle;
            return {0x80U, false};

        case Stage::idle:
        default:
            return {};
        }
    }

private:
    enum class Command : std::uint8_t { none, read, write, get_id };
    enum class Stage : std::uint8_t {
        idle,
        command,
        id_first,
        id_second,
        read_address_high,
        read_address_low,
        read_ack_first,
        read_ack_second,
        read_confirm_high,
        read_confirm_low,
        read_confirm_low_invalid,
        read_data,
        read_checksum,
        read_end,
        write_address_high,
        write_address_low,
        write_data,
        write_checksum,
        write_ack_first,
        write_ack_second,
        write_end,
        id_ack_first,
        id_ack_second,
        id_size_high,
        id_size_low,
        id_tail,
        id_end
    };

    [[nodiscard]] static auto checksum(
        std::span<const std::uint8_t> bytes) noexcept -> std::uint8_t {
        std::uint8_t result = 0U;
        for (const auto byte : bytes) result ^= byte;
        return result;
    }

    auto reset_protocol() noexcept -> void {
        command_ = Command::none;
        stage_ = selected_ ? Stage::command : Stage::idle;
        previous_tx_ = 0U;
        address_high_ = 0U;
        address_low_ = 0U;
        sector_ = 0U;
        data_index_ = 0U;
        checksum_ = 0U;
        checksum_valid_ = false;
        sector_valid_ = false;
        write_buffer_.fill(0U);
    }

    std::vector<std::uint8_t> image_{};
    std::array<std::uint8_t, sector_size> write_buffer_{};
    std::uint64_t generation_{};
    std::uint8_t flag_{0x08U};
    std::uint8_t previous_tx_{};
    std::uint8_t address_high_{};
    std::uint8_t address_low_{};
    std::uint8_t checksum_{};
    std::uint16_t sector_{};
    std::size_t data_index_{};
    Command command_{Command::none};
    Stage stage_{Stage::idle};
    bool selected_{};
    bool sector_valid_{};
    bool checksum_valid_{};
};

class Sio0Port final {
public:
    auto select() noexcept -> void {
        deselect();
        selected_ = true;
    }

    auto deselect() noexcept -> void {
        if (device_ == Device::pad) pads_[selected_pad_].deselect();
        if (device_ == Device::card) cards_[selected_card_].deselect();
        device_ = Device::none;
        selected_ = false;
        selected_pad_ = 0U;
        selected_card_ = 0U;
        multitap_packet_index_ = 0U;
        multitap_started_ = false;
    }

    [[nodiscard]] auto exchange(std::uint8_t value) noexcept -> Sio0Exchange {
        if (!selected_) return {};
        if (device_ == Device::none) {
            if (value >= 0x01U && value <= 0x04U) {
                selected_pad_ = static_cast<std::size_t>(value - 1U);
                if (selected_pad_ == 0U && multitap_armed_) {
                    device_ = Device::multitap;
                    multitap_armed_ = false;
                } else if (slot_present_[selected_pad_]) {
                    device_ = Device::pad;
                    pads_[selected_pad_].select();
                }
                return {0xFFU, true};
            }
            if (value >= 0x81U && value <= 0x84U) {
                selected_card_ = static_cast<std::size_t>(value - 0x81U);
                if (!card_slot_present_[selected_card_]) return {};
                device_ = Device::card;
                cards_[selected_card_].select();
                return {0xFFU, true};
            }
            return {};
        }

        if (device_ == Device::multitap) {
            if (!multitap_started_) {
                if (value != 0x42U) return {};
                build_multitap_packet();
                multitap_started_ = true;
                multitap_packet_index_ = 0U;
                return {0x80U, true};
            }
            const auto response = multitap_packet_[multitap_packet_index_++];
            const bool more = multitap_packet_index_ < multitap_packet_.size();
            if (!more) {
                multitap_started_ = false;
                device_ = Device::none;
            }
            return {response, more};
        }

        if (device_ == Device::pad) {
            const auto result = pads_[selected_pad_].exchange(value);
            if (pads_[selected_pad_].take_multitap_request())
                multitap_armed_ = true;
            return result;
        }
        return cards_[selected_card_].exchange(value);
    }

    auto set_pressed_buttons(std::uint16_t pressed) noexcept -> void {
        pads_[0].set_pressed_buttons(pressed);
    }

    [[nodiscard]] auto multitap_armed() const noexcept -> bool { return multitap_armed_; }
    [[nodiscard]] auto pad() noexcept -> PsxDigitalPad& { return pads_[0]; }
    [[nodiscard]] auto multitap_pad(std::size_t index) noexcept -> PsxDigitalPad* {
        return index < pads_.size() ? &pads_[index] : nullptr;
    }
    auto set_multitap_slot_present(std::size_t index, bool present) noexcept -> bool {
        if (index >= pads_.size()) return false;
        slot_present_[index] = present;
        if (index == 0U) slot_present_[0] = true;
        return true;
    }
    [[nodiscard]] auto memory_card() noexcept -> PsxMemoryCard& { return cards_[0]; }
    [[nodiscard]] auto memory_card_slot(std::size_t index) noexcept -> PsxMemoryCard* {
        return index < cards_.size() ? &cards_[index] : nullptr;
    }
    auto set_multitap_card_slot_present(std::size_t index, bool present) noexcept -> bool {
        if (index >= cards_.size()) return false;
        card_slot_present_[index] = present;
        if (index == 0U) card_slot_present_[0] = true;
        return true;
    }

private:
    enum class Device : std::uint8_t { none, pad, card, multitap };

    auto build_multitap_packet() noexcept -> void {
        multitap_packet_.fill(0xFFU);
        multitap_packet_[0] = 0x5AU;
        for (std::size_t slot = 0U; slot < pads_.size(); ++slot) {
            if (!slot_present_[slot]) continue;
            const auto& current = pads_[slot];
            const auto offset = 1U + slot * 8U;
            const auto buttons = static_cast<std::uint16_t>(~current.pressed_buttons());
            multitap_packet_[offset] = static_cast<std::uint8_t>(
                current.analog_mode() ? 0x73U : 0x41U);
            multitap_packet_[offset + 1U] = 0x5AU;
            multitap_packet_[offset + 2U] = static_cast<std::uint8_t>(buttons & 0xFFU);
            multitap_packet_[offset + 3U] = static_cast<std::uint8_t>(buttons >> 8U);
            if (current.analog_mode()) {
                const auto& axes = current.analog_axes();
                for (std::size_t axis = 0U; axis < axes.size(); ++axis)
                    multitap_packet_[offset + 4U + axis] = axes[axis];
            }
        }
    }

    std::array<PsxDigitalPad, 4U> pads_{};
    std::array<bool, 4U> slot_present_{true, false, false, false};
    std::array<std::uint8_t, 33U> multitap_packet_{};
    std::array<PsxMemoryCard, 4U> cards_{};
    std::array<bool, 4U> card_slot_present_{true, false, false, false};
    std::size_t selected_pad_{};
    std::size_t selected_card_{};
    std::size_t multitap_packet_index_{};
    Device device_{Device::none};
    bool selected_{};
    bool multitap_armed_{};
    bool multitap_started_{};
};

class Sio0Controller final {
public:
    static constexpr std::uint32_t base_address = 0x1F801040U;
    static constexpr std::uint32_t data_offset = 0x00U;
    static constexpr std::uint32_t status_offset = 0x04U;
    static constexpr std::uint32_t mode_offset = 0x08U;
    static constexpr std::uint32_t control_offset = 0x0AU;
    static constexpr std::uint32_t baud_offset = 0x0EU;

    Sio0Controller() { reset(); }

    [[nodiscard]] auto read_data(std::uint8_t& value) noexcept -> bool {
        value = preview_rx(0U);
        consume_rx(1U);
        return true;
    }

    [[nodiscard]] auto read_data16(std::uint16_t& value) noexcept -> bool {
        value = static_cast<std::uint16_t>(preview_rx(0U)) |
            static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(preview_rx(1U)) << 8U);
        // The 16-bit access previews two bytes but pops only the oldest one.
        consume_rx(1U);
        return true;
    }

    [[nodiscard]] auto read_data32(std::uint32_t& value) noexcept -> bool {
        value = static_cast<std::uint32_t>(preview_rx(0U)) |
            (static_cast<std::uint32_t>(preview_rx(1U)) << 8U) |
            (static_cast<std::uint32_t>(preview_rx(2U)) << 16U) |
            (static_cast<std::uint32_t>(preview_rx(3U)) << 24U);
        // A 32-bit access consumes up to four entries from the RX FIFO.
        consume_rx(4U);
        return true;
    }

    auto write_data(std::uint8_t value, InterruptController& interrupts) noexcept -> void {
        pending_tx_ = value;
        tx_pending_ = true;
        start_transfer();
        update_transmit_interrupt(interrupts);
    }

    [[nodiscard]] auto status() const noexcept -> std::uint32_t {
        std::uint32_t value = 0U;
        if (!tx_pending_) value |= 1U << 0U;
        if (rx_count_ != 0U) value |= 1U << 1U;
        if (!busy_ && !tx_pending_) value |= 1U << 2U;
        if (dsr_active_) value |= 1U << 7U;
        if (irq_flag_) value |= 1U << 9U;
        return value;
    }

    [[nodiscard]] auto read16(std::uint32_t offset, std::uint16_t& value) const noexcept
        -> bool {
        switch (offset) {
        case mode_offset: value = mode_; return true;
        case control_offset: value = control_; return true;
        case baud_offset: value = baud_; return true;
        default: return false;
        }
    }

    auto write16(
        std::uint32_t offset, std::uint16_t value,
        InterruptController& interrupts) noexcept -> bool {
        switch (offset) {
        case mode_offset:
            mode_ = static_cast<std::uint16_t>(value & 0x01FFU);
            return true;
        case control_offset:
            write_control(value, interrupts);
            return true;
        case baud_offset:
            baud_ = value;
            return true;
        default:
            return false;
        }
    }

    auto advance_cpu_cycles(
        std::uint32_t cycles, InterruptController& interrupts) noexcept -> void {
        // Process transfer completion and DSR expiry in chronological order.
        // A DSR pulse created during this call must consume the remainder of
        // the same cycle interval rather than surviving until the next call.
        while (cycles != 0U) {
            auto step = cycles;
            if (busy_) step = std::min(step, transfer_remaining_);
            if (dsr_remaining_ != 0U)
                step = std::min(step, dsr_remaining_);

            if (step == 0U) break;
            cycles -= step;
            if (busy_) transfer_remaining_ -= step;
            if (dsr_remaining_ != 0U) dsr_remaining_ -= step;

            if (dsr_remaining_ == 0U) dsr_active_ = false;
            if (busy_ && transfer_remaining_ == 0U) {
                complete_transfer(interrupts);
                start_transfer();
            }
        }
    }

    auto reset() noexcept -> void {
        for (auto& port : ports_) port.deselect();
        rx_fifo_.fill(0U);
        rx_head_ = 0U;
        rx_count_ = 0U;
        last_rx_ = 0U;
        mode_ = 0U;
        control_ = 0U;
        baud_ = 0x0088U;
        pending_tx_ = 0U;
        active_tx_ = 0U;
        tx_pending_ = false;
        busy_ = false;
        transfer_remaining_ = 0U;
        dsr_remaining_ = 0U;
        dsr_active_ = false;
        irq_flag_ = false;
        selected_port_ = 0U;
    }

    auto set_pressed_buttons(std::size_t port, std::uint16_t pressed) noexcept -> bool {
        if (port >= ports_.size()) return false;
        ports_[port].set_pressed_buttons(pressed);
        return true;
    }

    [[nodiscard]] auto memory_card(std::size_t port) noexcept -> PsxMemoryCard* {
        return port < ports_.size() ? &ports_[port].memory_card() : nullptr;
    }

    [[nodiscard]] auto port(std::size_t index) noexcept -> Sio0Port* {
        return index < ports_.size() ? &ports_[index] : nullptr;
    }

private:
    [[nodiscard]] auto preview_rx(std::size_t index) const noexcept -> std::uint8_t {
        return index < rx_count_
            ? rx_fifo_[(rx_head_ + index) % rx_fifo_.size()] : last_rx_;
    }

    auto consume_rx(std::size_t count) noexcept -> void {
        const auto consumed = std::min(count, rx_count_);
        rx_head_ = (rx_head_ + consumed) % rx_fifo_.size();
        rx_count_ -= consumed;
    }

    auto write_control(std::uint16_t value, InterruptController& interrupts) noexcept -> void {
        if ((value & (1U << 6U)) != 0U) {
            reset();
            return;
        }
        if ((value & (1U << 4U)) != 0U) {
            irq_flag_ = false;
            interrupts.write_status(interrupts.status() & ~(1U << 7U));
        }

        const auto previous_control = control_;
        control_ = static_cast<std::uint16_t>(value & ~(1U << 4U));
        const auto new_port = static_cast<std::size_t>((control_ >> 13U) & 1U);
        const bool was_selected = (previous_control & (1U << 1U)) != 0U;
        const bool is_selected = (control_ & (1U << 1U)) != 0U;
        if (was_selected && (!is_selected || new_port != selected_port_))
            ports_[selected_port_].deselect();
        if (is_selected && (!was_selected || new_port != selected_port_)) {
            selected_port_ = new_port;
            ports_[selected_port_].select();
        }
        start_transfer();
        update_receive_interrupt(interrupts);
        update_transmit_interrupt(interrupts);
        update_ack_interrupt(interrupts);
    }

    [[nodiscard]] auto transfer_cycles() const noexcept -> std::uint32_t {
        const auto factor_code = static_cast<std::uint32_t>(mode_ & 0x0003U);
        const std::uint32_t factor = factor_code == 2U ? 16U :
            (factor_code == 3U ? 64U : 1U);
        // SIO0 is synchronous: each controller/card byte is exactly eight
        // data bits, with no UART start, parity or stop-bit framing.
        const auto bit_period_cycles = std::max<std::uint32_t>(
            (static_cast<std::uint32_t>(baud_) * factor) & ~1U, 1U);
        return bit_period_cycles * 8U;
    }

    auto start_transfer() noexcept -> void {
        if (busy_ || !tx_pending_) return;
        const bool tx_enabled = (control_ & 1U) != 0U;
        const bool selected = (control_ & (1U << 1U)) != 0U;
        const bool force_receive = (control_ & (1U << 2U)) != 0U;
        if (!tx_enabled || (!selected && !force_receive)) return;
        busy_ = true;
        transfer_remaining_ = transfer_cycles();
        active_tx_ = pending_tx_;
        tx_pending_ = false;
    }

    auto complete_transfer(InterruptController& interrupts) noexcept -> void {
        const bool selected = (control_ & (1U << 1U)) != 0U;
        const auto result = selected
            ? ports_[selected_port_].exchange(active_tx_)
            : Sio0Exchange{};
        last_rx_ = result.data;
        if (rx_count_ < rx_fifo_.size()) {
            const auto tail = (rx_head_ + rx_count_) % rx_fifo_.size();
            rx_fifo_[tail] = result.data;
            ++rx_count_;
        } else {
            const auto tail = (rx_head_ + rx_count_ - 1U) % rx_fifo_.size();
            rx_fifo_[tail] = result.data;
        }

        busy_ = false;
        transfer_remaining_ = 0U;
        if (result.acknowledge) {
            dsr_active_ = true;
            dsr_remaining_ = 100U;
        }
        if ((control_ & (1U << 2U)) != 0U)
            control_ = static_cast<std::uint16_t>(control_ & ~(1U << 2U));
        update_receive_interrupt(interrupts);
        update_transmit_interrupt(interrupts);
        update_ack_interrupt(interrupts);
    }

    auto update_ack_interrupt(InterruptController& interrupts) noexcept -> void {
        // SIO0 DSR is wired to the controller/card /ACK line. If ACK remains
        // asserted when software acknowledges IRQ7, the enabled source
        // immediately requests the interrupt again.
        if ((control_ & (1U << 12U)) != 0U && dsr_active_) {
            irq_flag_ = true;
            interrupts.request(1U << 7U);
        }
    }

    auto update_receive_interrupt(InterruptController& interrupts) noexcept -> void {
        if ((control_ & (1U << 11U)) == 0U || rx_count_ == 0U) return;
        const auto mode = static_cast<std::uint32_t>((control_ >> 8U) & 0x03U);
        const std::size_t threshold = mode == 0U ? 1U :
            (mode == 1U ? 2U : (mode == 2U ? 4U : 8U));
        if (rx_count_ >= threshold) {
            irq_flag_ = true;
            interrupts.request(1U << 7U);
        }
    }

    auto update_transmit_interrupt(InterruptController& interrupts) noexcept -> void {
        if ((control_ & (1U << 10U)) != 0U && !tx_pending_) {
            irq_flag_ = true;
            interrupts.request(1U << 7U);
        }
    }

    std::array<Sio0Port, 2> ports_{};
    std::array<std::uint8_t, 8> rx_fifo_{};
    std::size_t rx_head_{};
    std::size_t rx_count_{};
    std::uint8_t last_rx_{};
    std::uint16_t mode_{};
    std::uint16_t control_{};
    std::uint16_t baud_{0x0088U};
    std::uint8_t pending_tx_{};
    std::uint8_t active_tx_{};
    std::uint32_t transfer_remaining_{};
    std::uint32_t dsr_remaining_{};
    std::size_t selected_port_{};
    bool tx_pending_{};
    bool busy_{};
    bool dsr_active_{};
    bool irq_flag_{};
};

} // namespace nemesis::mips
