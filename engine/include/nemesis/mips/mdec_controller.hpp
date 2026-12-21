#pragma once

#include <nemesis/mips/mdec_dma_endpoint.hpp>
#include <nemesis/mips/mdec_macroblock.hpp>
#include <nemesis/mips/mdec_output_packer.hpp>
#include <nemesis/mips/mdec_idct.hpp>
#include <nemesis/mips/mdec_rle_decoder.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// CPU-visible MDEC registers, DMA handshakes, and block decode foundations.
//
// This models command/parameter accounting, request enables, status bits,
// quantization/scale tables, bounded FIFOs, RLE/dequantization, a provisional
// IDCT, six-block macroblock assembly and staged 4/8/15/24-bit output. Hardware-
// validated fixed-point precision and cycle-accurate FIFO timing remain incomplete.
class MdecController final : public MdecDmaEndpoint {
public:
    static constexpr std::uint32_t data_address = 0x1F801820U;
    static constexpr std::uint32_t control_status_address = 0x1F801824U;
    static constexpr std::size_t output_fifo_capacity = 32U;
    static constexpr std::size_t input_fifo_halfword_capacity = 64U;

    MdecController() noexcept { reset(); }

    auto reset() noexcept -> void {
        output_fifo_.fill(0U);
        output_fifo_blocks_.fill(4U);
        input_fifo_.fill(0U);
        input_read_ = 0U;
        input_size_ = 0U;
        chroma_quantization_loaded_ = false;
        quantization_tables_.fill(0U);
        scale_table_.fill(0);
        parameter_kind_ = 0U;
        parameter_words_received_ = 0U;
        output_read_ = 0U;
        output_size_ = 0U;
        data_in_enabled_ = false;
        data_out_enabled_ = false;
        busy_ = false;
        last_input_word_ = false;
        output_depth_ = 0U;
        output_signed_ = false;
        output_bit15_ = false;
        current_block_ = 4U;
        parameter_words_remaining_ = 0U;
        status_word_count_ = 0U;
        last_output_word_ = 0U;
        macroblock_blocks_decoded_ = 0U;
        staged_output_read_ = 0U;
        staged_output_size_ = 0U;
        macroblock_blocks_ = {};
        staged_output_words_.fill(0U);
        staged_output_blocks_.fill(4U);
        auto_decode_enabled_ = true;
        deferred_decode_enabled_ = false;
        decode_work_unit_active_ = false;
    }

    [[nodiscard]] auto read_data() noexcept -> std::uint32_t {
        std::uint32_t value = last_output_word_;
        (void)read_output(value);
        return value;
    }

    auto write_data(std::uint32_t value) noexcept -> void {
        if (busy_) {
            accept_parameter(value);
            return;
        }

        const auto opcode = (value >> 29U) & 0x7U;
        output_depth_ = static_cast<std::uint8_t>((value >> 27U) & 0x3U);
        output_signed_ = (value & (1U << 26U)) != 0U;
        output_bit15_ = (value & (1U << 25U)) != 0U;
        last_input_word_ = false;

        switch (opcode) {
        case 1U: // Decode macroblock(s).
            parameter_kind_ = 1U;
            parameter_words_received_ = 0U;
            parameter_words_remaining_ = value & 0xFFFFU;
            status_word_count_ = parameter_words_remaining_ == 0U
                ? 0xFFFFU : parameter_words_remaining_ - 1U;
            // Colored macroblocks are consumed Cr, Cb, then Y1..Y4;
            // monochrome output uses block index 4 for its single Y block.
            current_block_ = 4U;
            busy_ = parameter_words_remaining_ != 0U;
            break;
        case 2U: // Load luminance and optional chroma quantization tables.
            parameter_kind_ = 2U;
            chroma_quantization_loaded_ = (value & 1U) != 0U;
            parameter_words_received_ = 0U;
            parameter_words_remaining_ = (value & 1U) != 0U ? 32U : 16U;
            status_word_count_ = parameter_words_remaining_ - 1U;
            current_block_ = 4U;
            busy_ = true;
            break;
        case 3U: // Load 64 signed 16-bit scale coefficients.
            parameter_kind_ = 3U;
            parameter_words_received_ = 0U;
            parameter_words_remaining_ = 32U;
            status_word_count_ = 31U;
            current_block_ = 4U;
            busy_ = true;
            break;
        default: // No-op and reserved opcodes behave as no-op commands.
            parameter_kind_ = 0U;
            parameter_words_received_ = 0U;
            parameter_words_remaining_ = 0U;
            status_word_count_ = value & 0xFFFFU;
            current_block_ = 4U;
            busy_ = false;
            break;
        }
    }

    [[nodiscard]] auto read_status() const noexcept -> std::uint32_t {
        std::uint32_t status = output_size_ == 0U ? (1U << 31U) : 0U;
        if (last_input_word_ ||
            input_size_ == input_fifo_halfword_capacity)
            status |= 1U << 30U;
        if (busy_) status |= 1U << 29U;
        if (can_accept_input()) status |= 1U << 28U;
        if (has_output_request()) status |= 1U << 27U;
        status |= static_cast<std::uint32_t>(output_depth_) << 25U;
        if (output_signed_) status |= 1U << 24U;
        if (output_bit15_) status |= 1U << 23U;
        const auto status_block = output_size_ != 0U
            ? output_fifo_blocks_[output_read_] : current_block_;
        status |= static_cast<std::uint32_t>(status_block & 0x7U) << 16U;
        status |= status_word_count_ & 0xFFFFU;
        return status;
    }

    auto write_control(std::uint32_t value) noexcept -> void {
        if ((value & (1U << 31U)) != 0U) reset();
        data_in_enabled_ = (value & (1U << 30U)) != 0U;
        data_out_enabled_ = (value & (1U << 29U)) != 0U;
    }

    [[nodiscard]] auto can_accept_input() const noexcept -> bool override {
        if (!data_in_enabled_ || !busy_ || parameter_words_remaining_ == 0U)
            return false;
        if (parameter_kind_ == 1U)
            return input_fifo_halfword_capacity - input_size_ >= 2U;
        return true;
    }

    auto write_input(std::uint32_t word) noexcept -> bool override {
        if (!can_accept_input()) return false;
        if (parameter_kind_ == 1U) {
            push_input_halfword(static_cast<std::uint16_t>(word & 0xFFFFU));
            push_input_halfword(static_cast<std::uint16_t>(word >> 16U));
        }
        accept_parameter(word);
        if (!deferred_decode_enabled_) service_decode_pipeline();
        return true;
    }

    [[nodiscard]] auto has_output() const noexcept -> bool override {
        return data_out_enabled_ && output_size_ != 0U;
    }

    // The clocked DREQ1 threshold is not modelled yet; this explicit endpoint
    // signal currently preserves the functional level behaviour.
    [[nodiscard]] auto has_output_request() const noexcept -> bool override {
        return has_output();
    }

    auto read_output(std::uint32_t& word) noexcept -> bool override {
        std::uint8_t block = 0xFFU;
        return read_output_with_block(word, block);
    }

    auto read_output_with_block(
        std::uint32_t& word, std::uint8_t& block) noexcept -> bool override {
        if (output_size_ == 0U || !data_out_enabled_) return false;
        word = output_fifo_[output_read_];
        block = output_fifo_blocks_[output_read_];
        last_output_word_ = word;
        output_read_ = (output_read_ + 1U) % output_fifo_capacity;
        --output_size_;
        if (!deferred_decode_enabled_) service_decode_pipeline();
        return true;
    }

    // Decoder-side producer API. Backpressure is explicit when the FIFO is full.
    auto push_output(std::uint32_t word) noexcept -> bool {
        if (output_size_ == output_fifo_capacity) return false;
        const auto write_index = (output_read_ + output_size_) % output_fifo_capacity;
        output_fifo_[write_index] = word;
        output_fifo_blocks_[write_index] = current_block_;
        ++output_size_;
        return true;
    }

    // Producer API for data whose 8x8 output-block identity is known.
    // The tag is carried with the word through FIFO wrap and backpressure.
    auto push_output_block(std::uint32_t word, std::uint8_t block) noexcept -> bool {
        if (output_size_ == output_fifo_capacity || block > 5U) return false;
        const auto write_index = (output_read_ + output_size_) % output_fifo_capacity;
        output_fifo_[write_index] = word;
        output_fifo_blocks_[write_index] = block;
        ++output_size_;
        return true;
    }

    auto set_auto_decode_enabled(bool enabled) noexcept -> void {
        auto_decode_enabled_ = enabled;
    }

    // Deferred mode separates FIFO/register side effects from decoder work.
    // One explicit work unit advances at most one DCT block; it is deliberately
    // not mapped to PS1 clocks until hardware timing evidence supports that map.
    auto set_deferred_decode_enabled(bool enabled) noexcept -> void {
        deferred_decode_enabled_ = enabled;
    }

    auto advance_decode_work_unit() noexcept -> void {
        if (!deferred_decode_enabled_ || !auto_decode_enabled_) return;
        decode_work_unit_active_ = true;
        service_decode_pipeline();
        decode_work_unit_active_ = false;
    }

    auto set_current_block(std::uint8_t block) noexcept -> void {
        current_block_ = static_cast<std::uint8_t>(block & 0x7U);
    }

    [[nodiscard]] auto parameter_words_remaining() const noexcept -> std::uint32_t {
        return parameter_words_remaining_;
    }

    [[nodiscard]] auto output_fifo_size() const noexcept -> std::size_t {
        return output_size_;
    }

    [[nodiscard]] auto quantization_tables() const noexcept
        -> const std::array<std::uint8_t, 128U>& {
        return quantization_tables_;
    }

    [[nodiscard]] auto scale_table() const noexcept
        -> const std::array<std::int16_t, 64U>& {
        return scale_table_;
    }

    [[nodiscard]] auto input_fifo_size() const noexcept -> std::size_t {
        return input_size_;
    }

    // Decode one input block through RLE/dequantization and the current
    // programmable IDCT scale matrix. Fixed-point rounding remains provisional.
    auto decode_next_block_samples(MdecIdct::Samples& samples) noexcept -> bool {
        MdecIdct::Coefficients coefficients{};
        if (!decode_next_block(coefficients)) return false;
        MdecIdct::transform(coefficients, scale_table_, samples);
        return true;
    }

    // Consume one complete RLE block from the MDEC(1) bitstream. This performs
    // RLE expansion/dequantization; IDCT is exposed by the method above.
    auto decode_next_block(
        std::array<std::int16_t, 64U>& coefficients) noexcept -> bool {
        if (input_size_ == 0U) return false;
        std::array<std::uint16_t, input_fifo_halfword_capacity> pending{};
        for (std::size_t i = 0U; i < input_size_; ++i)
            pending[i] = input_fifo_[(input_read_ + i) %
                input_fifo_halfword_capacity];

        // MDEC status indices are Y1..Y4 = 0..3, Cr = 4, Cb = 5.
        // Colored input arrives in the order Cr, Cb, Y1, Y2, Y3, Y4.
        const bool chroma_block = output_depth_ >= 2U && current_block_ >= 4U;
        const auto table_offset = chroma_block && chroma_quantization_loaded_
            ? 64U : 0U;
        std::array<std::uint8_t, 64U> quantization{};
        for (std::size_t i = 0U; i < quantization.size(); ++i)
            quantization[i] = quantization_tables_[table_offset + i];

        const auto decoded = MdecRleDecoder::decode_block(
            std::span<const std::uint16_t>(pending.data(), input_size_),
            quantization, coefficients);
        if (decoded.status != MdecRleDecodeStatus::complete ||
            decoded.consumed_halfwords == 0U) return false;

        for (std::size_t i = 0U; i < decoded.consumed_halfwords; ++i) {
            input_read_ = (input_read_ + 1U) % input_fifo_halfword_capacity;
            --input_size_;
        }
        if (output_depth_ >= 2U) {
            if (current_block_ == 5U) current_block_ = 0U;
            else if (current_block_ == 3U) current_block_ = 4U;
            else ++current_block_;
        }
        return true;
    }

private:
    auto service_decode_pipeline() noexcept -> void {
        pump_staged_output();
        if (!auto_decode_enabled_ || staged_output_size_ != 0U ||
            parameter_kind_ != 1U) return;

        if (output_depth_ < 2U) {
            if (macroblock_blocks_decoded_ != 0U || input_size_ == 0U)
                return;
            MdecIdct::Samples samples{};
            if (!decode_next_block_samples(samples)) return;
            MdecMacroblockAssembler::Block mono{};
            for (std::size_t i = 0U; i < mono.size(); ++i)
                mono[i] = samples[i];
            const auto pixels = MdecMacroblockAssembler::convert_monochrome(
                mono, output_signed_);
            std::array<std::uint32_t, 16U> words{};
            std::size_t word_count = 0U;
            if (output_depth_ == 0U) {
                for (std::size_t word = 0U; word < 8U; ++word) {
                    std::array<std::uint8_t, 8U> group{};
                    for (std::size_t pixel = 0U; pixel < group.size(); ++pixel)
                        group[pixel] = pixels[word * group.size() + pixel];
                    words[word] = MdecOutputPacker::pack_monochrome4(group);
                }
                word_count = 8U;
            } else {
                for (std::size_t i = 0U; i < pixels.size(); ++i)
                    words[i / 4U] |= static_cast<std::uint32_t>(pixels[i]) <<
                        ((i % 4U) * 8U);
                word_count = 16U;
            }
            stage_output(words.data(), word_count, nullptr, 4U);
            pump_staged_output();
        } else {
            while (input_size_ != 0U && macroblock_blocks_decoded_ < 6U) {
                const auto block = current_block_;
                MdecIdct::Samples samples{};
                if (!decode_next_block_samples(samples)) break;
                MdecMacroblockAssembler::Block* destination = nullptr;
                switch (block) {
                case 4U: destination = &macroblock_blocks_.cr; break;
                case 5U: destination = &macroblock_blocks_.cb; break;
                case 0U: destination = &macroblock_blocks_.y1; break;
                case 1U: destination = &macroblock_blocks_.y2; break;
                case 2U: destination = &macroblock_blocks_.y3; break;
                case 3U: destination = &macroblock_blocks_.y4; break;
                default: break;
                }
                if (destination == nullptr) {
                    busy_ = false;
                    return;
                }
                for (std::size_t i = 0U; i < samples.size(); ++i)
                    (*destination)[i] = samples[i];
                ++macroblock_blocks_decoded_;
                if (decode_work_unit_active_) break;
            }
            if (macroblock_blocks_decoded_ == 6U) {
                // MDEC produces four independently tagged 8x8 output blocks.
                // Keep each block's packed payload contiguous; DMA1's placement
                // into the 16x16 destination remains a separate responsibility.
                std::array<std::uint32_t, 192U> words{};
                std::array<std::uint8_t, 192U> block_tags{};
                std::size_t word_count = 0U;
                for (std::uint8_t block = 0U; block < 4U; ++block) {
                    MdecMacroblockAssembler::ColoredBlockPixels pixels{};
                    (void)MdecMacroblockAssembler::assemble_colored_block(
                        macroblock_blocks_, block, output_signed_, pixels);
                    if (output_depth_ == 3U) {
                        for (std::size_t i = 0U; i < pixels.size(); i += 2U) {
                            const auto first = MdecOutputPacker::pack_rgb15(
                                pixels[i], output_bit15_);
                            const auto second = MdecOutputPacker::pack_rgb15(
                                pixels[i + 1U], output_bit15_);
                            words[word_count] = static_cast<std::uint32_t>(first) |
                                (static_cast<std::uint32_t>(second) << 16U);
                            block_tags[word_count++] = block;
                        }
                    } else {
                        std::array<std::uint8_t, 192U> bytes{};
                        for (std::size_t i = 0U; i < pixels.size(); ++i) {
                            const auto packed = MdecOutputPacker::pack_rgb24(pixels[i]);
                            bytes[i * 3U] = packed[0];
                            bytes[i * 3U + 1U] = packed[1];
                            bytes[i * 3U + 2U] = packed[2];
                        }
                        for (std::size_t i = 0U; i < bytes.size(); i += 4U) {
                            words[word_count] =
                                static_cast<std::uint32_t>(bytes[i]) |
                                (static_cast<std::uint32_t>(bytes[i + 1U]) << 8U) |
                                (static_cast<std::uint32_t>(bytes[i + 2U]) << 16U) |
                                (static_cast<std::uint32_t>(bytes[i + 3U]) << 24U);
                            block_tags[word_count++] = block;
                        }
                    }
                }
                stage_output(words.data(), word_count, block_tags.data(), 0U);
                macroblock_blocks_decoded_ = 0U;
                macroblock_blocks_ = {};
                pump_staged_output();
            }
        }

        if (parameter_words_remaining_ == 0U &&
            macroblock_blocks_decoded_ == 0U && input_size_ == 0U &&
            staged_output_size_ == 0U)
            busy_ = false;
    }

    auto stage_output(
        const std::uint32_t* words,
        std::size_t count,
        const std::uint8_t* block_tags,
        std::uint8_t default_block) noexcept -> void {
        staged_output_read_ = 0U;
        staged_output_size_ = count;
        for (std::size_t i = 0U; i < count; ++i) {
            staged_output_words_[i] = words[i];
            staged_output_blocks_[i] = block_tags == nullptr
                ? default_block : block_tags[i];
        }
    }

    auto pump_staged_output() noexcept -> void {
        while (staged_output_size_ != 0U &&
            output_size_ < output_fifo_capacity) {
            const auto write_index =
                (output_read_ + output_size_) % output_fifo_capacity;
            output_fifo_[write_index] =
                staged_output_words_[staged_output_read_];
            output_fifo_blocks_[write_index] =
                staged_output_blocks_[staged_output_read_++];
            ++output_size_;
            --staged_output_size_;
        }
        if (parameter_kind_ == 1U && parameter_words_remaining_ == 0U &&
            macroblock_blocks_decoded_ == 0U && input_size_ == 0U &&
            staged_output_size_ == 0U)
            busy_ = false;
    }

    auto push_input_halfword(std::uint16_t value) noexcept -> void {
        const auto write_index = (input_read_ + input_size_) %
            input_fifo_halfword_capacity;
        input_fifo_[write_index] = value;
        ++input_size_;
    }

    auto accept_parameter(std::uint32_t word) noexcept -> void {
        if (parameter_words_remaining_ == 0U) return;
        if (parameter_kind_ == 2U && parameter_words_received_ < 32U) {
            const auto base = static_cast<std::size_t>(parameter_words_received_) * 4U;
            for (std::size_t byte = 0U; byte < 4U; ++byte) {
                quantization_tables_[base + byte] = static_cast<std::uint8_t>(
                    (word >> (byte * 8U)) & 0xFFU);
            }
        } else if (parameter_kind_ == 3U && parameter_words_received_ < 32U) {
            const auto base = static_cast<std::size_t>(parameter_words_received_) * 2U;
            scale_table_[base] = static_cast<std::int16_t>(word & 0xFFFFU);
            scale_table_[base + 1U] = static_cast<std::int16_t>(word >> 16U);
        }
        ++parameter_words_received_;
        --parameter_words_remaining_;
        status_word_count_ = parameter_words_remaining_ == 0U
            ? 0xFFFFU : parameter_words_remaining_ - 1U;
        last_input_word_ = parameter_words_remaining_ == 0U;
        if (last_input_word_ && parameter_kind_ != 1U) busy_ = false;
    }

    std::array<std::uint32_t, output_fifo_capacity> output_fifo_{};
    std::array<std::uint8_t, output_fifo_capacity> output_fifo_blocks_{};
    std::array<std::uint16_t, input_fifo_halfword_capacity> input_fifo_{};
    std::array<std::uint8_t, 128U> quantization_tables_{};
    std::array<std::int16_t, 64U> scale_table_{};
    MdecMacroblockAssembler::ColoredBlocks macroblock_blocks_{};
    std::array<std::uint32_t, 192U> staged_output_words_{};
    std::array<std::uint8_t, 192U> staged_output_blocks_{};
    std::size_t staged_output_read_{};
    std::size_t staged_output_size_{};
    std::uint8_t macroblock_blocks_decoded_{};
    bool auto_decode_enabled_{true};
    bool deferred_decode_enabled_{};
    bool decode_work_unit_active_{};
    std::uint32_t parameter_kind_{};
    std::uint32_t parameter_words_received_{};
    std::size_t input_read_{};
    std::size_t input_size_{};
    std::size_t output_read_{};
    std::size_t output_size_{};
    bool data_in_enabled_{};
    bool data_out_enabled_{};
    bool busy_{};
    bool last_input_word_{};
    std::uint8_t output_depth_{};
    bool output_signed_{};
    bool output_bit15_{};
    bool chroma_quantization_loaded_{};
    std::uint8_t current_block_{4U};
    std::uint32_t parameter_words_remaining_{};
    std::uint32_t status_word_count_{};
    std::uint32_t last_output_word_{};
};

} // namespace nemesis::mips
