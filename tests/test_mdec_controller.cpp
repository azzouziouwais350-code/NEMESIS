#include <nemesis/mips/mdec_controller.hpp>
#include <nemesis/mips/mdec_color_converter.hpp>
#include <nemesis/mips/mdec_idct.hpp>
#include <nemesis/mips/mdec_macroblock.hpp>
#include <nemesis/mips/mdec_output_packer.hpp>
#include <nemesis/mips/mdec_rle_decoder.hpp>
#include <nemesis/mips/psx_bus.hpp>
#include <nemesis/mips/cpu_shared_clock_scheduler.hpp>

#include <cstdint>
#include <cstdio>
#include <memory>

auto test_mdec_controller() -> bool {
    const auto fail = [](int line) noexcept {
        std::fprintf(stderr, "MDEC controller failure at line %d\n", line);
        return false;
    };
    using namespace nemesis::mips;

    // MDEC status FIFO0 bit 30 is asserted when the input FIFO is full,
    // independently of the final-command-word condition.
    {
        auto input_fifo = std::make_unique<MdecController>();
        input_fifo->set_auto_decode_enabled(false);
        input_fifo->write_control(1U << 30U);
        input_fifo->write_data((1U << 29U) | 40U);
        auto status = input_fifo->read_status();
        if ((status & (1U << 28U)) == 0U ||
            (status & (1U << 30U)) != 0U)
            return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 32U; ++i) {
            if (!input_fifo->write_input(0x12345678U))
                return fail(__LINE__);
        }
        status = input_fifo->read_status();
        if (input_fifo->input_fifo_size() !=
                MdecController::input_fifo_halfword_capacity ||
            input_fifo->can_accept_input() ||
            (status & (1U << 30U)) == 0U ||
            (status & (1U << 28U)) != 0U ||
            input_fifo->write_input(0x12345678U))
            return fail(__LINE__);
    }
    // MDEC RLE expansion, signed 10-bit values, dequantization and zig-zag.
    {
        std::array<std::uint8_t, 64U> quantization{};
        quantization.fill(1U);
        std::array<std::int16_t, 64U> coefficients{};
        constexpr std::array<std::uint16_t, 4U> encoded{
            0xFE00U, 0x2005U, 0x07FDU, 0xFE00U
        };
        const auto decoded = MdecRleDecoder::decode_block(
            encoded, quantization, coefficients);
        if (decoded.status != MdecRleDecodeStatus::complete ||
            decoded.consumed_halfwords != encoded.size() ||
            coefficients[0] != 5 || coefficients[5] != -2 ||
            coefficients[1] != 0) return fail(__LINE__);

        // Q=0 uses linear coefficient order and doubles signed values.
        constexpr std::array<std::uint16_t, 3U> raw_encoded{
            0x0200U, 0x040AU, 0xFE00U
        };
        const auto raw_decoded = MdecRleDecoder::decode_block(
            raw_encoded, quantization, coefficients);
        if (raw_decoded.status != MdecRleDecodeStatus::complete ||
            coefficients[0] != -1024 || coefficients[2] != 20)
            return fail(__LINE__);

        // Incomplete blocks remain distinguishable from a valid EOB.
        constexpr std::array<std::uint16_t, 1U> truncated{0x2005U};
        const auto partial = MdecRleDecoder::decode_block(
            truncated, quantization, coefficients);
        if (partial.status != MdecRleDecodeStatus::input_exhausted ||
            coefficients[0] != 5) return fail(__LINE__);

        quantization.fill(255U);
        constexpr std::array<std::uint16_t, 1U> saturated{0xFDFFU};
        const auto saturated_result = MdecRleDecoder::decode_block(
            saturated, quantization, coefficients);
        if (saturated_result.status != MdecRleDecodeStatus::input_exhausted ||
            coefficients[0] != 1023) return fail(__LINE__);
    }

    // YUV/RGB and monochrome conversion: clipping and signedness boundaries.
    {
        const auto neutral_signed = MdecColorConverter::convert_yuv(0, 0, 0, true);
        const auto neutral_unsigned = MdecColorConverter::convert_yuv(0, 0, 0, false);
        if (neutral_signed.red != 0U || neutral_signed.green != 0U ||
            neutral_signed.blue != 0U || neutral_unsigned.red != 128U ||
            neutral_unsigned.green != 128U || neutral_unsigned.blue != 128U)
            return fail(__LINE__);

        const auto red_clipped = MdecColorConverter::convert_yuv(0, 100, 0, true);
        const auto blue_clipped = MdecColorConverter::convert_yuv(0, 0, 100, true);
        if (red_clipped.red != 127U || red_clipped.green != 0xB9U ||
            red_clipped.blue != 0U || blue_clipped.red != 0U ||
            blue_clipped.green != 0xDEU || blue_clipped.blue != 127U)
            return fail(__LINE__);

        if (MdecColorConverter::convert_monochrome(127, false) != 255U ||
            MdecColorConverter::convert_monochrome(256, false) != 0U ||
            MdecColorConverter::convert_monochrome(511, true) != 0xFFU ||
            MdecColorConverter::convert_monochrome(-129, true) != 0x80U)
            return fail(__LINE__);
    }

    // Six-block macroblock assembly, 2x2 chroma reuse and mono conversion.
    {
        MdecMacroblockAssembler::ColoredBlocks blocks{};
        blocks.y1.fill(0);
        blocks.y2.fill(10);
        blocks.y3.fill(20);
        blocks.y4.fill(30);
        auto pixels = MdecMacroblockAssembler::assemble_colored(blocks, false);
        if (pixels[0].red != 128U || pixels[15].red != 138U ||
            pixels[15U * 16U].red != 148U || pixels[255].red != 158U)
            return fail(__LINE__);

        // The four hardware-visible output blocks must be independently
        // extractable and map to the matching 8x8 quadrant of the macroblock.
        for (std::uint8_t block = 0U; block < 4U; ++block) {
            MdecMacroblockAssembler::ColoredBlockPixels block_pixels{};
            if (!MdecMacroblockAssembler::assemble_colored_block(
                    blocks, block, false, block_pixels))
                return fail(__LINE__);
            const auto origin_x = (block & 1U) != 0U ? 8U : 0U;
            const auto origin_y = (block & 2U) != 0U ? 8U : 0U;
            for (std::size_t y = 0U; y < 8U; ++y) {
                for (std::size_t x = 0U; x < 8U; ++x) {
                    const auto& expected = pixels[
                        (origin_x + x) + (origin_y + y) * 16U];
                    const auto& actual = block_pixels[x + y * 8U];
                    if (actual.red != expected.red ||
                        actual.green != expected.green ||
                        actual.blue != expected.blue)
                        return fail(__LINE__);
                }
            }
        }
        MdecMacroblockAssembler::ColoredBlockPixels invalid_block{};
        if (MdecMacroblockAssembler::assemble_colored_block(
                blocks, 4U, false, invalid_block))
            return fail(__LINE__);

        blocks.y1.fill(0);
        blocks.cr.fill(0);
        blocks.cb.fill(0);
        blocks.cr[0] = 100;
        pixels = MdecMacroblockAssembler::assemble_colored(blocks, true);
        if (pixels[0].red != 127U || pixels[0].green != 0xB9U ||
            pixels[1].red != pixels[0].red ||
            pixels[16].green != pixels[0].green ||
            pixels[2].red != 0U || pixels[2].green != 0U)
            return fail(__LINE__);

        MdecMacroblockAssembler::Block mono{};
        mono.fill(511);
        const auto mono_pixels =
            MdecMacroblockAssembler::convert_monochrome(mono, true);
        for (const auto sample : mono_pixels)
            if (sample != 0xFFU) return fail(__LINE__);
    }

    // Exhaustive independent raster oracle for the four 8x8 colored blocks.
    // Every packed word must map to exactly one word in the row-major 16x16
    // destination for both pixel depths, including all four tile quadrants.
    {
        for (const bool rgb15 : {true, false}) {
            const std::size_t words_per_block_row = rgb15 ? 4U : 6U;
            const std::size_t words_per_block = rgb15 ? 32U : 48U;
            const std::size_t words_per_macroblock_row = rgb15 ? 8U : 12U;
            const std::size_t total_words = rgb15 ? 128U : 192U;
            std::array<bool, 192U> occupied{};
            std::array<std::uint32_t, 192U> raster{};
            for (std::uint8_t block = 0U; block < 4U; ++block) {
                // Construct the expected tile placement independently by rows.
                const std::size_t tile_x_words =
                    (block & 1U) != 0U ? words_per_block_row : 0U;
                const std::size_t tile_y_rows =
                    (block & 2U) != 0U ? 8U : 0U;
                for (std::size_t word = 0U; word < words_per_block; ++word) {
                    const std::size_t local_row = word / words_per_block_row;
                    const std::size_t local_column = word % words_per_block_row;
                    const std::size_t expected_offset =
                        (tile_y_rows + local_row) * words_per_macroblock_row +
                        tile_x_words + local_column;
                    std::size_t actual_offset = 0U;
                    if (!MdecMacroblockAssembler::colored_output_word_offset(
                            block, word, rgb15, actual_offset) ||
                        actual_offset != expected_offset ||
                        actual_offset >= total_words || occupied[actual_offset])
                        return fail(__LINE__);
                    occupied[actual_offset] = true;
                    raster[actual_offset] =
                        (static_cast<std::uint32_t>(block) << 24U) |
                        static_cast<std::uint32_t>(word);
                }
            }
            for (std::size_t i = 0U; i < total_words; ++i)
                if (!occupied[i] || raster[i] == 0xFFFFFFFFU)
                    return fail(__LINE__);
            std::size_t invalid_offset = 0U;
            if (MdecMacroblockAssembler::colored_output_word_offset(
                    4U, 0U, rgb15, invalid_offset) ||
                MdecMacroblockAssembler::colored_output_word_offset(
                    0U, words_per_block, rgb15, invalid_offset))
                return fail(__LINE__);
        }
    }

    // Output packing: PS1 15-bit channel lanes, STP and RGB24 byte order.
    {
        const MdecColorConverter::RgbPixel pixel{255U, 128U, 64U};
        if (MdecOutputPacker::pack_rgb15(pixel, false) != 0x221FU ||
            MdecOutputPacker::pack_rgb15(pixel, true) != 0xA21FU ||
            MdecOutputPacker::pack_rgb15(
                MdecColorConverter::RgbPixel{4U, 12U, 20U}, false) != 0x0C41U ||
            MdecOutputPacker::pack_rgb15(
                MdecColorConverter::RgbPixel{4U, 12U, 20U}, true) != 0x8C41U)
            return fail(__LINE__);
        const auto rgb24 = MdecOutputPacker::pack_rgb24(pixel);
        constexpr std::array<std::uint8_t, 8U> gray_samples{
            0x10U, 0x20U, 0x30U, 0x40U, 0x50U, 0x60U, 0x70U, 0x80U
        };
        if (rgb24[0] != 255U || rgb24[1] != 128U || rgb24[2] != 64U ||
            MdecOutputPacker::pack_monochrome8(0xA5U) != 0xA5U ||
            MdecOutputPacker::pack_monochrome4(gray_samples) != 0x87654321U)
            return fail(__LINE__);
    }

    // Programmable two-pass IDCT: deterministic DC-only and zero vectors.
    {
        MdecIdct::Coefficients coefficients{};
        MdecIdct::ScaleTable scale_table{};
        MdecIdct::Samples samples{};
        coefficients[0] = 8;
        scale_table.fill(0x5A82);
        MdecIdct::transform(coefficients, scale_table, samples);
        for (std::size_t i = 0U; i < samples.size(); ++i) {
            const auto expected = 1;
            if (samples[i] != expected) return fail(__LINE__);
        }
        coefficients.fill(0);
        scale_table.fill(0);
        MdecIdct::transform(coefficients, scale_table, samples);
        for (const auto sample : samples)
            if (sample != 0) return fail(__LINE__);

        // A sparse scale matrix makes the impulse response independently
        // observable at one sample, including the negative rounding path.
        scale_table.fill(0);
        scale_table[0] = 0x4000;
        coefficients.fill(0);
        coefficients[0] = 32;
        MdecIdct::transform(coefficients, scale_table, samples);
        for (std::size_t i = 0U; i < samples.size(); ++i)
            if (samples[i] != (i == 0U ? 2 : 0)) return fail(__LINE__);

        coefficients[0] = -32;
        MdecIdct::transform(coefficients, scale_table, samples);
        for (std::size_t i = 0U; i < samples.size(); ++i)
            if (samples[i] != (i == 0U ? -1 : 0)) return fail(__LINE__);

        // Two adjacent input coefficients produce a 2x2 output footprint.
        scale_table[1] = 0x4000;
        coefficients.fill(0);
        coefficients[0] = 32;
        coefficients[1] = 32;
        MdecIdct::transform(coefficients, scale_table, samples);
        for (std::size_t y = 0U; y < 8U; ++y) {
            for (std::size_t x = 0U; x < 8U; ++x) {
                const auto expected = (x < 2U && y < 2U) ? 2 : 0;
                if (samples[y * 8U + x] != expected) return fail(__LINE__);
            }
        }
    }

    // Full MDEC(1) path: six decoded blocks -> 16x16 RGB24 -> output FIFO.
    {
        auto rendered = std::make_unique<MdecController>();
        rendered->write_control((1U << 30U) | (1U << 29U));
        rendered->write_data(2U << 29U);
        for (std::uint32_t i = 0U; i < 16U; ++i)
            if (!rendered->write_input(0x01010101U)) return fail(__LINE__);
        rendered->write_data(3U << 29U);
        for (std::uint32_t i = 0U; i < 32U; ++i)
            if (!rendered->write_input(0x5A825A82U)) return fail(__LINE__);
        rendered->write_data((1U << 29U) | (2U << 27U) | 6U);
        for (std::uint32_t i = 0U; i < 6U; ++i)
            if (!rendered->write_input(0xFE000408U)) return fail(__LINE__);

        if (rendered->input_fifo_size() != 0U ||
            rendered->output_fifo_size() != MdecController::output_fifo_capacity ||
            (rendered->read_status() & (1U << 29U)) == 0U)
            return fail(__LINE__);
        // Consume the actual RGB24 producer stream with its FIFO block tags,
        // then reconstruct the logical 16x16 raster independently of DMA1.
        constexpr std::size_t words_per_block = 48U;
        constexpr std::size_t words_per_block_row = 6U;
        constexpr std::size_t words_per_macroblock_row = 12U;
        std::array<bool, 192U> occupied{};
        std::array<std::uint32_t, 192U> raster{};
        for (std::size_t stream_word = 0U; stream_word < 192U; ++stream_word) {
            std::uint32_t word = 0U;
            std::uint8_t block = 0xFFU;
            if (!rendered->read_output_with_block(word, block))
                return fail(__LINE__);
            const auto expected_block = static_cast<std::uint8_t>(
                stream_word / words_per_block);
            const auto local_word = stream_word % words_per_block;
            if (block != expected_block ||
                (stream_word == 0U && word != 0x82838082U))
                return fail(__LINE__);

            // Independent tile-row oracle: Y1/Y2 occupy the upper half,
            // Y3/Y4 the lower half; Y2/Y4 start six words into each row.
            const std::size_t tile_x_words =
                (block & 1U) != 0U ? words_per_block_row : 0U;
            const std::size_t tile_y_rows =
                (block & 2U) != 0U ? 8U : 0U;
            const std::size_t expected_offset =
                (tile_y_rows + local_word / words_per_block_row) *
                    words_per_macroblock_row +
                tile_x_words + local_word % words_per_block_row;
            std::size_t actual_offset = 0U;
            if (!MdecMacroblockAssembler::colored_output_word_offset(
                    block, local_word, false, actual_offset) ||
                actual_offset != expected_offset || actual_offset >= raster.size() ||
                occupied[actual_offset])
                return fail(__LINE__);
            occupied[actual_offset] = true;
            raster[actual_offset] = word;
        }
        for (std::size_t i = 0U; i < raster.size(); ++i)
            if (!occupied[i]) return fail(__LINE__);
        if (rendered->output_fifo_size() != 0U ||
            (rendered->read_status() & (1U << 29U)) != 0U)
            return fail(__LINE__);
    }

    // Live RGB15 producer stream: independently reconstruct all four tagged
    // 8x8 tiles into the logical 16x16 packed-word raster.
    {
        auto rendered = std::make_unique<MdecController>();
        rendered->write_control((1U << 30U) | (1U << 29U));
        rendered->write_data(2U << 29U);
        for (std::uint32_t i = 0U; i < 16U; ++i)
            if (!rendered->write_input(0x01010101U)) return fail(__LINE__);
        rendered->write_data(3U << 29U);
        for (std::uint32_t i = 0U; i < 32U; ++i)
            if (!rendered->write_input(0x5A825A82U)) return fail(__LINE__);
        rendered->write_data((1U << 29U) | (3U << 27U) | 6U);
        for (std::uint32_t i = 0U; i < 6U; ++i)
            if (!rendered->write_input(0xFE000408U)) return fail(__LINE__);

        constexpr std::size_t words_per_block = 32U;
        constexpr std::size_t words_per_block_row = 4U;
        constexpr std::size_t words_per_macroblock_row = 8U;
        std::array<bool, 128U> occupied{};
        std::array<std::uint32_t, 128U> raster{};
        for (std::size_t stream_word = 0U; stream_word < 128U; ++stream_word) {
            std::uint32_t word = 0U;
            std::uint8_t block = 0xFFU;
            if (!rendered->read_output_with_block(word, block))
                return fail(__LINE__);
            const auto expected_block = static_cast<std::uint8_t>(
                stream_word / words_per_block);
            const auto local_word = stream_word % words_per_block;
            if (block != expected_block) return fail(__LINE__);

            const std::size_t tile_x_words =
                (block & 1U) != 0U ? words_per_block_row : 0U;
            const std::size_t tile_y_rows =
                (block & 2U) != 0U ? 8U : 0U;
            const std::size_t expected_offset =
                (tile_y_rows + local_word / words_per_block_row) *
                    words_per_macroblock_row +
                tile_x_words + local_word % words_per_block_row;
            std::size_t actual_offset = 0U;
            if (!MdecMacroblockAssembler::colored_output_word_offset(
                    block, local_word, true, actual_offset) ||
                actual_offset != expected_offset || actual_offset >= raster.size() ||
                occupied[actual_offset])
                return fail(__LINE__);
            occupied[actual_offset] = true;
            raster[actual_offset] = word;
        }
        for (std::size_t i = 0U; i < raster.size(); ++i)
            if (!occupied[i]) return fail(__LINE__);
        if (rendered->output_fifo_size() != 0U ||
            (rendered->read_status() & (1U << 29U)) != 0U)
            return fail(__LINE__);
    }

    // Integrated monochrome 4-bit mode: eight high nibbles per output word.
    {
        auto mono4 = std::make_unique<MdecController>();
        mono4->write_control((1U << 30U) | (1U << 29U));
        mono4->write_data(2U << 29U);
        for (std::uint32_t i = 0U; i < 16U; ++i)
            if (!mono4->write_input(0x01010101U)) return fail(__LINE__);
        mono4->write_data(3U << 29U);
        for (std::uint32_t i = 0U; i < 32U; ++i)
            if (!mono4->write_input(0x5A825A82U)) return fail(__LINE__);
        mono4->write_data((1U << 29U) | 1U);
        if (!mono4->write_input(0xFE000408U) || mono4->output_fifo_size() != 8U)
            return fail(__LINE__);
        std::uint32_t first = 0U;
        if (!mono4->read_output(first) || first != 0x88888888U)
            return fail(__LINE__);
        std::uint32_t drained = 1U;
        while (mono4->read_output(first)) ++drained;
        if (drained != 8U || (mono4->read_status() & (1U << 29U)) != 0U)
            return fail(__LINE__);
    }

    // Integrated monochrome 8-bit block output and FIFO completion.
    {
        auto mono = std::make_unique<MdecController>();
        mono->write_control((1U << 30U) | (1U << 29U));
        mono->write_data(2U << 29U);
        for (std::uint32_t i = 0U; i < 16U; ++i)
            if (!mono->write_input(0x01010101U)) return fail(__LINE__);
        mono->write_data(3U << 29U);
        for (std::uint32_t i = 0U; i < 32U; ++i)
            if (!mono->write_input(0x5A825A82U)) return fail(__LINE__);
        mono->write_data((1U << 29U) | (1U << 27U) | 1U);
        if (!mono->write_input(0xFE000408U) || mono->output_fifo_size() != 16U)
            return fail(__LINE__);
        std::uint32_t first = 0U;
        if (!mono->read_output(first) || first != 0x81818181U)
            return fail(__LINE__);
        std::uint32_t drained = 1U;
        while (mono->read_output(first)) ++drained;
        if (drained != 16U || (mono->read_status() & (1U << 29U)) != 0U)
            return fail(__LINE__);
    }

    // Controller integration: packed MDEC(1) words enter the FIFO and are
    // consumed by the block decoder using the previously uploaded luma table.
    {
        auto stream = std::make_unique<MdecController>();
        stream->set_auto_decode_enabled(false);
        stream->write_data(2U << 29U);
        stream->write_control(1U << 30U);
        for (std::uint32_t i = 0U; i < 16U; ++i)
            if (!stream->write_input(0x01010101U)) return fail(__LINE__);
        stream->write_data((1U << 29U) | (3U << 27U) | 2U);
        if (!stream->write_input(0x07FD2005U) ||
            !stream->write_input(0x0000FE00U) ||
            stream->input_fifo_size() != 4U) return fail(__LINE__);
        std::array<std::int16_t, 64U> block_coefficients{};
        if (!stream->decode_next_block(block_coefficients) ||
            block_coefficients[0] != 5 ||
            block_coefficients[5] != -2 ||
            stream->input_fifo_size() != 1U ||
            (stream->read_status() & (7U << 16U)) != (5U << 16U))
            return fail(__LINE__);
    }

    // Colored macroblock input order is Cr, Cb, then Y1..Y4.
    // Status block indices remain Y1..Y4 = 0..3, Cr = 4, Cb = 5.
    {
        auto ordered = std::make_unique<MdecController>();
        ordered->set_auto_decode_enabled(false);
        ordered->write_data((2U << 29U) | 1U);
        ordered->write_control(1U << 30U);
        for (std::uint32_t i = 0U; i < 16U; ++i)
            if (!ordered->write_input(0x01010101U)) return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 16U; ++i)
            if (!ordered->write_input(0x07070707U)) return fail(__LINE__);

        ordered->write_data((1U << 29U) | (3U << 27U) | 6U);
        for (std::uint32_t i = 0U; i < 6U; ++i)
            if (!ordered->write_input(0xFE000401U)) return fail(__LINE__);

        std::array<std::int16_t, 64U> decoded_block{};
        constexpr std::array<std::int16_t, 6U> expected_dc{7, 7, 1, 1, 1, 1};
        constexpr std::array<std::uint8_t, 6U> expected_status{5, 0, 1, 2, 3, 4};
        for (std::size_t i = 0U; i < expected_dc.size(); ++i) {
            if (!ordered->decode_next_block(decoded_block) ||
                decoded_block[0] != expected_dc[i] ||
                ((ordered->read_status() >> 16U) & 0x7U) != expected_status[i])
                return fail(__LINE__);
        }
        if (ordered->input_fifo_size() != 0U) return fail(__LINE__);
    }

    // Input-side DREQ0 deasserts at FIFO capacity and resumes when a
    // complete RLE block consumes enough buffered halfwords.
    {
        auto input_backpressure = std::make_unique<MdecController>();
        input_backpressure->set_auto_decode_enabled(false);
        input_backpressure->write_control(1U << 30U);
        input_backpressure->write_data((1U << 29U) | (1U << 27U) | 40U);
        for (std::uint32_t i = 0U; i < 32U; ++i) {
            if (!input_backpressure->write_input(0xFE000408U))
                return fail(__LINE__);
        }
        if (input_backpressure->input_fifo_size() !=
                MdecController::input_fifo_halfword_capacity ||
            input_backpressure->parameter_words_remaining() != 8U ||
            input_backpressure->can_accept_input() ||
            (input_backpressure->read_status() & (1U << 28U)) != 0U)
            return fail(__LINE__);

        std::array<std::int16_t, 64U> consumed_block{};
        if (!input_backpressure->decode_next_block(consumed_block) ||
            input_backpressure->input_fifo_size() !=
                MdecController::input_fifo_halfword_capacity - 2U ||
            !input_backpressure->can_accept_input() ||
            (input_backpressure->read_status() & (1U << 28U)) == 0U ||
            !input_backpressure->write_input(0xFE000408U))
            return fail(__LINE__);
    }

    // DMA0 request mode must pause when MDEC input FIFO reaches capacity,
    // then resume one word at a time as the decoder consumes complete blocks.
    {
        auto dma0_backpressure = std::make_unique<PsxBus>();
        constexpr std::uint32_t dma_source = 0x0000B000U;
        constexpr std::uint32_t dma0_madr = DmaController::channel_base;
        constexpr std::uint32_t dma0_bcr = DmaController::channel_base + 4U;
        constexpr std::uint32_t dma0_chcr = DmaController::channel_base + 8U;
        dma0_backpressure->mdec().set_auto_decode_enabled(false);
        if (dma0_backpressure->write32(MdecController::control_status_address,
                1U << 30U) != MemoryAccess::success ||
            dma0_backpressure->write32(MdecController::data_address,
                (1U << 29U) | (1U << 27U) | 40U) != MemoryAccess::success)
            return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 40U; ++i)
            if (dma0_backpressure->write32(dma_source + i * 4U,
                    0xFE000408U) != MemoryAccess::success)
                return fail(__LINE__);
        if (dma0_backpressure->write32(DmaController::dpcr_address, 0x08U) !=
                MemoryAccess::success ||
            dma0_backpressure->write32(dma0_madr, dma_source) !=
                MemoryAccess::success ||
            dma0_backpressure->write32(dma0_bcr, (40U << 16U) | 1U) !=
                MemoryAccess::success ||
            dma0_backpressure->write32(dma0_chcr, 0x01000201U) !=
                MemoryAccess::success)
            return fail(__LINE__);

        dma0_backpressure->advance_cpu_cycles(256U);
        std::uint32_t dma0_status = 0U;
        if (dma0_backpressure->mdec().input_fifo_size() !=
                MdecController::input_fifo_halfword_capacity ||
            dma0_backpressure->mdec().parameter_words_remaining() != 8U ||
            (dma0_backpressure->mdec().read_status() & (1U << 28U)) != 0U ||
            dma0_backpressure->read32(dma0_chcr, dma0_status) !=
                MemoryAccess::success || (dma0_status & (1U << 24U)) == 0U)
            return fail(__LINE__);

        std::array<std::int16_t, 64U> consumed_block{};
        for (std::uint32_t remaining = 7U; ; --remaining) {
            if (!dma0_backpressure->mdec().decode_next_block(consumed_block))
                return fail(__LINE__);
            dma0_backpressure->advance_cpu_cycles(2U);
            if (dma0_backpressure->mdec().parameter_words_remaining() != remaining)
                return fail(__LINE__);
            if (remaining == 0U) break;
        }
        if (dma0_backpressure->mdec().input_fifo_size() !=
                MdecController::input_fifo_halfword_capacity ||
            dma0_backpressure->mdec().can_accept_input() ||
            dma0_backpressure->read32(dma0_chcr, dma0_status) !=
                MemoryAccess::success || (dma0_status & (1U << 24U)) != 0U)
            return fail(__LINE__);
    }

    // Differential shared-clock replay through the real MDEC input FIFO.
    // Compare direct PsxBus clocks with scheduler-owned clocks at every DMA
    // grant, including DREQ0 starvation and decoder-driven resume.
    {
        struct ClockProbe final {
            std::uint64_t cycles{};
            auto advance_hilo_cycles(std::uint32_t count) noexcept -> void {
                cycles += count;
            }
        } cpu{};
        auto direct_bus = std::make_unique<PsxBus>();
        auto scheduled_bus = std::make_unique<PsxBus>();
        constexpr std::uint32_t source = 0x0000B000U;
        constexpr std::uint32_t words = 40U;
        constexpr std::uint32_t dma_madr = DmaController::channel_base;
        constexpr std::uint32_t dma_bcr = DmaController::channel_base + 4U;
        constexpr std::uint32_t dma_chcr = DmaController::channel_base + 8U;
        constexpr std::uint32_t dma_dicr = DmaController::dicr_address;

        const auto configure = [&](PsxBus& target) {
            target.mdec().set_auto_decode_enabled(false);
            if (target.write32(MdecController::control_status_address,
                    1U << 30U) != MemoryAccess::success ||
                target.write32(MdecController::data_address,
                    (1U << 29U) | (1U << 27U) | words) != MemoryAccess::success)
                return false;
            for (std::uint32_t i = 0U; i < words; ++i) {
                if (target.write32(source + i * 4U, 0xFE000408U) !=
                        MemoryAccess::success)
                    return false;
            }
            return target.write32(dma_dicr, (1U << 16U) | (1U << 23U)) ==
                    MemoryAccess::success &&
                target.write32(DmaController::dpcr_address, 0x08U) ==
                    MemoryAccess::success &&
                target.write32(dma_madr, source) == MemoryAccess::success &&
                target.write32(dma_bcr, (words << 16U) | 1U) ==
                    MemoryAccess::success &&
                target.write32(dma_chcr, 0x01000201U) == MemoryAccess::success;
        };
        if (!configure(*direct_bus) || !configure(*scheduled_bus))
            return fail(__LINE__);

        CpuSharedClockScheduler scheduler{};
        std::uint64_t elapsed = 0U;
        const auto state_matches = [&]() {
            std::uint32_t direct_madr = 0U, scheduled_madr = 0U;
            std::uint32_t direct_bcr = 0U, scheduled_bcr = 0U;
            std::uint32_t direct_chcr = 0U, scheduled_chcr = 0U;
            std::uint32_t direct_dicr = 0U, scheduled_dicr = 0U;
            return direct_bus->read32(dma_madr, direct_madr) == MemoryAccess::success &&
                scheduled_bus->read32(dma_madr, scheduled_madr) == MemoryAccess::success &&
                direct_bus->read32(dma_bcr, direct_bcr) == MemoryAccess::success &&
                scheduled_bus->read32(dma_bcr, scheduled_bcr) == MemoryAccess::success &&
                direct_bus->read32(dma_chcr, direct_chcr) == MemoryAccess::success &&
                scheduled_bus->read32(dma_chcr, scheduled_chcr) == MemoryAccess::success &&
                direct_bus->read32(dma_dicr, direct_dicr) == MemoryAccess::success &&
                scheduled_bus->read32(dma_dicr, scheduled_dicr) == MemoryAccess::success &&
                direct_madr == scheduled_madr && direct_bcr == scheduled_bcr &&
                direct_chcr == scheduled_chcr && direct_dicr == scheduled_dicr &&
                direct_bus->mdec().input_fifo_size() ==
                    scheduled_bus->mdec().input_fifo_size() &&
                direct_bus->mdec().parameter_words_remaining() ==
                    scheduled_bus->mdec().parameter_words_remaining() &&
                direct_bus->mdec().read_status() == scheduled_bus->mdec().read_status() &&
                direct_bus->cpu_bus_available() == scheduled_bus->cpu_bus_available() &&
                direct_bus->interrupts().status() == scheduled_bus->interrupts().status() &&
                direct_bus->interrupts().pending() == scheduled_bus->interrupts().pending() &&
                cpu.cycles == elapsed &&
                scheduler.ledger().total_cycles == elapsed &&
                scheduler.ledger().bus_cycles == elapsed &&
                scheduler.ledger().hilo_cycles == elapsed &&
                scheduler.ledger().irq_sync_points == elapsed;
        };
        const auto advance_one = [&]() {
            direct_bus->advance_cpu_cycles(1U);
            if (!scheduler.advance_cycles(*scheduled_bus, cpu, 1U,
                    []() noexcept {})) return false;
            ++elapsed;
            return state_matches();
        };

        for (std::uint32_t cycle = 0U; cycle < 256U; ++cycle)
            if (!advance_one()) return fail(__LINE__);
        std::uint32_t chcr = 0U;
        if (direct_bus->mdec().input_fifo_size() !=
                MdecController::input_fifo_halfword_capacity ||
            direct_bus->mdec().parameter_words_remaining() != 8U ||
            direct_bus->mdec().can_accept_input() ||
            direct_bus->read32(dma_chcr, chcr) != MemoryAccess::success ||
            (chcr & (1U << 24U)) == 0U ||
            !direct_bus->cpu_bus_available())
            return fail(__LINE__);

        std::array<std::int16_t, 64U> direct_block{};
        std::array<std::int16_t, 64U> scheduled_block{};
        for (std::uint32_t remaining = 7U; ; --remaining) {
            if (!direct_bus->mdec().decode_next_block(direct_block) ||
                !scheduled_bus->mdec().decode_next_block(scheduled_block) ||
                direct_block != scheduled_block || !state_matches())
                return fail(__LINE__);
            if (!advance_one() || !advance_one() ||
                direct_bus->mdec().parameter_words_remaining() != remaining)
                return fail(__LINE__);
            if (remaining == 0U) break;
        }
        if (direct_bus->mdec().input_fifo_size() !=
                MdecController::input_fifo_halfword_capacity ||
            direct_bus->mdec().can_accept_input() ||
            direct_bus->read32(dma_chcr, chcr) != MemoryAccess::success ||
            (chcr & (1U << 24U)) != 0U || !state_matches())
            return fail(__LINE__);
    }

    // Differential shared-clock replay through the real MDEC output FIFO.
    // DMA1 must pause on an empty FIFO and resume as decoded words become ready.
    {
        struct ClockProbe final {
            std::uint64_t cycles{};
            auto advance_hilo_cycles(std::uint32_t count) noexcept -> void {
                cycles += count;
            }
        } cpu{};
        auto direct_bus = std::make_unique<PsxBus>();
        auto scheduled_bus = std::make_unique<PsxBus>();
        constexpr std::uint32_t destination = 0x0000C000U;
        constexpr std::uint32_t words = 40U;
        constexpr std::uint32_t dma_madr = DmaController::channel_base + 0x10U;
        constexpr std::uint32_t dma_bcr = DmaController::channel_base + 0x14U;
        constexpr std::uint32_t dma_chcr = DmaController::channel_base + 0x18U;
        constexpr std::uint32_t dma_dicr = DmaController::dicr_address;
        std::array<std::uint32_t, words> payload{};
        for (std::uint32_t i = 0U; i < words; ++i)
            payload[i] = 0xD1000000U + i * 0x101U;

        const auto configure = [&](PsxBus& target) {
            if (target.write32(MdecController::control_status_address,
                    1U << 29U) != MemoryAccess::success ||
                target.write32(dma_dicr, (1U << 17U) | (1U << 23U)) !=
                    MemoryAccess::success ||
                target.write32(DmaController::dpcr_address, 0x80U) !=
                    MemoryAccess::success ||
                target.write32(dma_madr, destination) != MemoryAccess::success ||
                target.write32(dma_bcr, words) != MemoryAccess::success ||
                target.write32(dma_chcr, 0x11000000U) != MemoryAccess::success)
                return false;
            return true;
        };
        if (!configure(*direct_bus) || !configure(*scheduled_bus))
            return fail(__LINE__);

        CpuSharedClockScheduler scheduler{};
        std::uint64_t elapsed = 0U;
        const auto state_matches = [&]() {
            std::uint32_t direct_madr = 0U, scheduled_madr = 0U;
            std::uint32_t direct_bcr = 0U, scheduled_bcr = 0U;
            std::uint32_t direct_chcr = 0U, scheduled_chcr = 0U;
            std::uint32_t direct_dicr = 0U, scheduled_dicr = 0U;
            if (direct_bus->read32(dma_madr, direct_madr) != MemoryAccess::success ||
                scheduled_bus->read32(dma_madr, scheduled_madr) != MemoryAccess::success ||
                direct_bus->read32(dma_bcr, direct_bcr) != MemoryAccess::success ||
                scheduled_bus->read32(dma_bcr, scheduled_bcr) != MemoryAccess::success ||
                direct_bus->read32(dma_chcr, direct_chcr) != MemoryAccess::success ||
                scheduled_bus->read32(dma_chcr, scheduled_chcr) != MemoryAccess::success ||
                direct_bus->read32(dma_dicr, direct_dicr) != MemoryAccess::success ||
                scheduled_bus->read32(dma_dicr, scheduled_dicr) != MemoryAccess::success)
                return false;
            if (direct_madr != scheduled_madr || direct_bcr != scheduled_bcr ||
                direct_chcr != scheduled_chcr || direct_dicr != scheduled_dicr ||
                direct_bus->mdec().output_fifo_size() !=
                    scheduled_bus->mdec().output_fifo_size() ||
                direct_bus->mdec().read_status() != scheduled_bus->mdec().read_status() ||
                direct_bus->mdec().has_output() != scheduled_bus->mdec().has_output() ||
                direct_bus->cpu_bus_available() != scheduled_bus->cpu_bus_available() ||
                direct_bus->interrupts().status() != scheduled_bus->interrupts().status() ||
                direct_bus->interrupts().pending() != scheduled_bus->interrupts().pending() ||
                cpu.cycles != elapsed ||
                scheduler.ledger().total_cycles != elapsed ||
                scheduler.ledger().bus_cycles != elapsed ||
                scheduler.ledger().hilo_cycles != elapsed ||
                scheduler.ledger().irq_sync_points != elapsed)
                return false;
            for (std::uint32_t i = 0U; i < words; ++i) {
                std::uint32_t direct_word = 0U, scheduled_word = 0U;
                if (direct_bus->read32(destination + i * 4U, direct_word) !=
                        MemoryAccess::success ||
                    scheduled_bus->read32(destination + i * 4U, scheduled_word) !=
                        MemoryAccess::success || direct_word != scheduled_word)
                    return false;
                const auto transferred = direct_madr > destination
                    ? (direct_madr - destination) / 4U : 0U;
                if (i < transferred && direct_word != payload[i]) return false;
                if (i >= transferred && direct_word != 0U) return false;
            }
            return true;
        };
        const auto push_output_pair = [&](std::uint32_t index) {
            return direct_bus->mdec().push_output(payload[index]) &&
                scheduled_bus->mdec().push_output(payload[index]);
        };
        const auto advance_one = [&]() {
            direct_bus->advance_cpu_cycles(1U);
            if (!scheduler.advance_cycles(*scheduled_bus, cpu, 1U,
                    []() noexcept {})) return false;
            ++elapsed;
            return state_matches();
        };

        if (!push_output_pair(0U) || !push_output_pair(1U) ||
            !state_matches() || !advance_one() || !advance_one())
            return fail(__LINE__);
        std::uint32_t chcr = 0U;
        if (direct_bus->mdec().output_fifo_size() != 0U ||
            direct_bus->cpu_bus_available() == false ||
            direct_bus->read32(dma_chcr, chcr) != MemoryAccess::success ||
            (chcr & (1U << 24U)) == 0U)
            return fail(__LINE__);

        for (std::uint32_t i = 2U; i < 34U; ++i)
            if (!push_output_pair(i)) return fail(__LINE__);
        if (!state_matches()) return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 32U; ++i)
            if (!advance_one()) return fail(__LINE__);
        if (direct_bus->mdec().output_fifo_size() != 0U ||
            direct_bus->read32(dma_chcr, chcr) != MemoryAccess::success ||
            (chcr & (1U << 24U)) == 0U || !direct_bus->cpu_bus_available())
            return fail(__LINE__);

        for (std::uint32_t i = 34U; i < words; ++i)
            if (!push_output_pair(i)) return fail(__LINE__);
        if (!state_matches()) return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 6U; ++i)
            if (!advance_one()) return fail(__LINE__);
        std::uint32_t dicr = 0U;
        if (direct_bus->mdec().output_fifo_size() != 0U ||
            direct_bus->read32(dma_chcr, chcr) != MemoryAccess::success ||
            (chcr & (1U << 24U)) != 0U ||
            direct_bus->read32(dma_dicr, dicr) != MemoryAccess::success ||
            (dicr & (1U << 25U)) == 0U || (dicr & (1U << 31U)) == 0U ||
            (direct_bus->interrupts().status() & (1U << 3U)) == 0U ||
            !state_matches())
            return fail(__LINE__);
    }

    // End-to-end automatic MDEC decode shared-clock differential:
    // DMA0 supplies two colored macroblocks while DMA1 drains their packed
    // RGB24 output. Run both channel-priority orders against the same clock
    // oracle and compare every observable boundary.
    {
        struct ClockProbe final {
            std::uint64_t cycles{};
            auto advance_hilo_cycles(std::uint32_t count) noexcept -> void {
                cycles += count;
            }
        };
        constexpr std::uint32_t source = 0x0000B000U;
        constexpr std::uint32_t destination = 0x0000C000U;
        constexpr std::uint32_t input_words = 12U;
        constexpr std::uint32_t output_words = 384U;
        constexpr std::uint32_t dma0_madr = DmaController::channel_base;
        constexpr std::uint32_t dma0_bcr = DmaController::channel_base + 4U;
        constexpr std::uint32_t dma0_chcr = DmaController::channel_base + 8U;
        constexpr std::uint32_t dma1_madr = DmaController::channel_base + 0x10U;
        constexpr std::uint32_t dma1_bcr = DmaController::channel_base + 0x14U;
        constexpr std::uint32_t dma1_chcr = DmaController::channel_base + 0x18U;
        constexpr std::uint32_t dma_dicr = DmaController::dicr_address;

        for (const auto dpcr : {0x000000F8U, 0x0000008FU}) {
          for (const std::uint32_t dma_block_words : {2U, 8U, 32U}) {
           for (const bool decrement : {false, true}) {
            auto direct_bus = std::make_unique<PsxBus>();
            auto scheduled_bus = std::make_unique<PsxBus>();
            const auto dma1_start = decrement
                ? destination + (output_words - 1U) * 4U : destination;
            const auto configure = [&](PsxBus& target) {
                if (target.write32(MdecController::data_address,
                        (1U << 29U) | (2U << 27U) | input_words) !=
                        MemoryAccess::success ||
                    target.write32(MdecController::control_status_address,
                        (1U << 30U) | (1U << 29U)) != MemoryAccess::success)
                    return false;
                for (std::uint32_t i = 0U; i < input_words; ++i) {
                    if (target.write32(source + i * 4U, 0xFE000408U) !=
                            MemoryAccess::success) return false;
                }
                return target.write32(dma_dicr,
                        (1U << 16U) | (1U << 17U) | (1U << 23U)) ==
                        MemoryAccess::success &&
                    target.write32(DmaController::dpcr_address, dpcr) ==
                        MemoryAccess::success &&
                    target.write32(dma0_madr, source) == MemoryAccess::success &&
                    target.write32(dma0_bcr, (1U << 16U) | input_words) ==
                        MemoryAccess::success &&
                    target.write32(dma1_madr, dma1_start) == MemoryAccess::success &&
                    target.write32(dma1_bcr,
                        ((output_words / dma_block_words) << 16U) | dma_block_words) ==
                        MemoryAccess::success &&
                    target.write32(dma0_chcr, 0x01000201U) ==
                        MemoryAccess::success &&
                    target.write32(dma1_chcr, decrement ? 0x01000202U : 0x01000200U) ==
                        MemoryAccess::success;
            };
            if (!configure(*direct_bus) || !configure(*scheduled_bus))
                return fail(__LINE__);

            ClockProbe cpu{};
            CpuSharedClockScheduler scheduler{};
            std::uint64_t elapsed = 0U;
            const auto state_matches = [&]() {
                std::uint32_t direct0_madr = 0U, scheduled0_madr = 0U;
                std::uint32_t direct0_bcr = 0U, scheduled0_bcr = 0U;
                std::uint32_t direct0_chcr = 0U, scheduled0_chcr = 0U;
                std::uint32_t direct1_madr = 0U, scheduled1_madr = 0U;
                std::uint32_t direct1_bcr = 0U, scheduled1_bcr = 0U;
                std::uint32_t direct1_chcr = 0U, scheduled1_chcr = 0U;
                std::uint32_t direct_dicr = 0U, scheduled_dicr = 0U;
                if (direct_bus->read32(dma0_madr, direct0_madr) != MemoryAccess::success ||
                    scheduled_bus->read32(dma0_madr, scheduled0_madr) != MemoryAccess::success ||
                    direct_bus->read32(dma0_bcr, direct0_bcr) != MemoryAccess::success ||
                    scheduled_bus->read32(dma0_bcr, scheduled0_bcr) != MemoryAccess::success ||
                    direct_bus->read32(dma0_chcr, direct0_chcr) != MemoryAccess::success ||
                    scheduled_bus->read32(dma0_chcr, scheduled0_chcr) != MemoryAccess::success ||
                    direct_bus->read32(dma1_madr, direct1_madr) != MemoryAccess::success ||
                    scheduled_bus->read32(dma1_madr, scheduled1_madr) != MemoryAccess::success ||
                    direct_bus->read32(dma1_bcr, direct1_bcr) != MemoryAccess::success ||
                    scheduled_bus->read32(dma1_bcr, scheduled1_bcr) != MemoryAccess::success ||
                    direct_bus->read32(dma1_chcr, direct1_chcr) != MemoryAccess::success ||
                    scheduled_bus->read32(dma1_chcr, scheduled1_chcr) != MemoryAccess::success ||
                    direct_bus->read32(dma_dicr, direct_dicr) != MemoryAccess::success ||
                    scheduled_bus->read32(dma_dicr, scheduled_dicr) != MemoryAccess::success)
                    return false;
                if (direct0_madr != scheduled0_madr || direct0_bcr != scheduled0_bcr ||
                    direct0_chcr != scheduled0_chcr || direct1_madr != scheduled1_madr ||
                    direct1_bcr != scheduled1_bcr || direct1_chcr != scheduled1_chcr ||
                    direct_dicr != scheduled_dicr ||
                    direct_bus->mdec().input_fifo_size() != scheduled_bus->mdec().input_fifo_size() ||
                    direct_bus->mdec().output_fifo_size() != scheduled_bus->mdec().output_fifo_size() ||
                    direct_bus->mdec().parameter_words_remaining() !=
                        scheduled_bus->mdec().parameter_words_remaining() ||
                    direct_bus->mdec().read_status() != scheduled_bus->mdec().read_status() ||
                    direct_bus->cpu_bus_available() != scheduled_bus->cpu_bus_available() ||
                    direct_bus->interrupts().status() != scheduled_bus->interrupts().status() ||
                    direct_bus->interrupts().pending() != scheduled_bus->interrupts().pending() ||
                    cpu.cycles != elapsed ||
                    scheduler.ledger().total_cycles != elapsed ||
                    scheduler.ledger().bus_cycles != elapsed ||
                    scheduler.ledger().hilo_cycles != elapsed ||
                    scheduler.ledger().irq_sync_points != elapsed)
                    return false;
                for (std::uint32_t i = 0U; i < output_words; ++i) {
                    std::uint32_t direct_word = 0U, scheduled_word = 0U;
                    if (direct_bus->read32(destination + i * 4U, direct_word) !=
                            MemoryAccess::success ||
                        scheduled_bus->read32(destination + i * 4U, scheduled_word) !=
                            MemoryAccess::success || direct_word != scheduled_word)
                        return false;
                    const auto transferred = decrement
                        ? (dma1_start >= direct1_madr
                            ? (dma1_start - direct1_madr) / 4U : 0U)
                        : (direct1_madr >= destination
                            ? (direct1_madr - destination) / 4U : 0U);
                    const bool written = decrement
                        ? i >= output_words - transferred
                        : i < transferred;
                    if (written && direct_word != 0x80808080U) return false;
                    if (!written && direct_word != 0U) return false;
                }
                return true;
            };
            const auto advance_one = [&]() {
                direct_bus->advance_cpu_cycles(1U);
                if (!scheduler.advance_cycles(*scheduled_bus, cpu, 1U,
                        []() noexcept {})) return false;
                ++elapsed;
                return state_matches();
            };

            bool complete = false;
            for (std::uint32_t cycle = 0U; cycle < 1024U; ++cycle) {
                if (!advance_one()) return fail(__LINE__);
                std::uint32_t chcr0 = 0U, chcr1 = 0U;
                if (direct_bus->read32(dma0_chcr, chcr0) != MemoryAccess::success ||
                    direct_bus->read32(dma1_chcr, chcr1) != MemoryAccess::success)
                    return fail(__LINE__);
                if ((chcr0 & (1U << 24U)) == 0U &&
                    (chcr1 & (1U << 24U)) == 0U) {
                    complete = true;
                    break;
                }
            }
            std::uint32_t chcr0 = 0U, chcr1 = 0U, dicr = 0U;
            if (!complete ||
                direct_bus->read32(dma0_chcr, chcr0) != MemoryAccess::success ||
                direct_bus->read32(dma1_chcr, chcr1) != MemoryAccess::success ||
                direct_bus->read32(dma_dicr, dicr) != MemoryAccess::success ||
                (chcr0 & (1U << 24U)) != 0U || (chcr1 & (1U << 24U)) != 0U ||
                (dicr & (1U << 24U)) == 0U || (dicr & (1U << 25U)) == 0U ||
                (dicr & (1U << 31U)) == 0U ||
                (direct_bus->interrupts().status() & (1U << 3U)) == 0U ||
                direct_bus->mdec().input_fifo_size() != 0U ||
                direct_bus->mdec().output_fifo_size() != 0U ||
                direct_bus->mdec().parameter_words_remaining() != 0U ||
                !direct_bus->cpu_bus_available() || !state_matches())
                return fail(__LINE__);
           }
          }
        }
    }

    // End-to-end block path: MDEC(1) FIFO -> RLE/dequantization -> MDEC(3) IDCT.
    {
        auto pipeline = std::make_unique<MdecController>();
        pipeline->set_auto_decode_enabled(false);
        pipeline->write_control(1U << 30U);
        pipeline->write_data(2U << 29U);
        for (std::uint32_t i = 0U; i < 16U; ++i)
            if (!pipeline->write_input(0x01010101U)) return fail(__LINE__);
        pipeline->write_data(3U << 29U);
        for (std::uint32_t i = 0U; i < 32U; ++i)
            if (!pipeline->write_input(0x5A825A82U)) return fail(__LINE__);
        pipeline->write_data((1U << 29U) | (1U << 27U) | 1U);
        if (!pipeline->write_input(0xFE000408U)) return fail(__LINE__);

        MdecIdct::Samples samples{};
        if (!pipeline->decode_next_block_samples(samples)) return fail(__LINE__);
        for (std::size_t i = 0U; i < samples.size(); ++i) {
            const auto expected = 1;
            if (samples[i] != expected) return fail(__LINE__);
        }
        if (pipeline->input_fifo_size() != 0U ||
            ((pipeline->read_status() >> 16U) & 0x7U) != 4U)
            return fail(__LINE__);
    }

    auto mdec = std::make_unique<MdecController>();
    if (mdec->read_status() != 0x80040000U) return fail(__LINE__);

    // MDEC(1): depth/sign flags and the parameter-word countdown.
    constexpr std::uint32_t decode_command =
        (1U << 29U) | (3U << 27U) | (1U << 26U) | (1U << 25U) | 2U;
    mdec->write_data(decode_command);
    auto status = mdec->read_status();
    if ((status & (1U << 29U)) == 0U ||
        ((status >> 25U) & 0x3U) != 3U ||
        (status & (1U << 24U)) == 0U ||
        (status & (1U << 23U)) == 0U ||
        (status & 0xFFFFU) != 1U ||
        mdec->can_accept_input()) return fail(__LINE__);

    mdec->write_control(1U << 30U);
    if (!mdec->can_accept_input() ||
        (mdec->read_status() & (1U << 28U)) == 0U) return fail(__LINE__);
    if (!mdec->write_input(0x11223344U) ||
        mdec->parameter_words_remaining() != 1U ||
        (mdec->read_status() & 0xFFFFU) != 0U ||
        (mdec->read_status() & (1U << 29U)) == 0U) return fail(__LINE__);
    if (!mdec->write_input(0x55667788U) ||
        mdec->parameter_words_remaining() != 0U) return fail(__LINE__);
    status = mdec->read_status();
    if ((status & (1U << 29U)) == 0U ||
        (status & (1U << 30U)) == 0U ||
        (status & (1U << 28U)) != 0U ||
        mdec->write_input(0xDEADBEEFU)) return fail(__LINE__);

    // A decode command remains busy while its accepted bitstream has not
    // produced a complete block. Reset before testing independent table loads.
    mdec->write_control(1U << 31U);
    mdec->write_control(1U << 30U);

    // MDEC(2) consumes 16 or 32 parameter words; MDEC(3) consumes 32.
    mdec->write_data(2U << 29U);
    if (mdec->parameter_words_remaining() != 16U ||
        (mdec->read_status() & 0xFFFFU) != 15U) return fail(__LINE__);
    for (std::uint32_t i = 0U; i < 16U; ++i)
        if (!mdec->write_input(0x03020100U + i * 0x04040404U)) return fail(__LINE__);
    if (mdec->quantization_tables()[0] != 0U ||
        mdec->quantization_tables()[1] != 1U ||
        mdec->quantization_tables()[63] != 63U) return fail(__LINE__);
    mdec->write_data((2U << 29U) | 1U);
    if (mdec->parameter_words_remaining() != 32U) return fail(__LINE__);
    for (std::uint32_t i = 0U; i < 32U; ++i)
        if (!mdec->write_input(0x03020100U + i * 0x04040404U)) return fail(__LINE__);
    if (mdec->quantization_tables()[64] != 64U ||
        mdec->quantization_tables()[127] != 127U) return fail(__LINE__);
    mdec->write_data(3U << 29U);
    if (mdec->parameter_words_remaining() != 32U) return fail(__LINE__);
    for (std::uint32_t i = 0U; i < 32U; ++i)
        if (!mdec->write_input(i == 0U ? 0xFFFE0001U : i)) return fail(__LINE__);
    if (mdec->scale_table()[0] != 1 || mdec->scale_table()[1] != -2 ||
        mdec->scale_table()[2] != 1 || mdec->scale_table()[63] != 0)
        return fail(__LINE__);

    // Output FIFO backpressure, DMA enable and FIFO pop order.
    if (!mdec->push_output(0xAABBCCDDU) ||
        !mdec->push_output(0x12345678U) ||
        mdec->has_output()) return fail(__LINE__);
    mdec->write_control((1U << 30U) | (1U << 29U));
    if (!mdec->has_output() ||
        (mdec->read_status() & (1U << 27U)) == 0U ||
        mdec->read_data() != 0xAABBCCDDU) return fail(__LINE__);
    std::uint32_t output = 0U;
    if (!mdec->read_output(output) || output != 0x12345678U ||
        mdec->has_output() || mdec->output_fifo_size() != 0U) return fail(__LINE__);

    // Exercise the bounded FIFO's full condition and ring wrap-around.
    for (std::uint32_t i = 0U; i < MdecController::output_fifo_capacity; ++i)
        if (!mdec->push_output(0x90000000U + i)) return fail(__LINE__);
    if (mdec->push_output(0xFFFFFFFFU) ||
        mdec->output_fifo_size() != MdecController::output_fifo_capacity)
        return fail(__LINE__);
    for (std::uint32_t i = 0U; i < 12U; ++i) {
        if (!mdec->read_output(output) || output != 0x90000000U + i)
            return fail(__LINE__);
    }
    for (std::uint32_t i = 0U; i < 12U; ++i)
        if (!mdec->push_output(0xA0000000U + i)) return fail(__LINE__);
    for (std::uint32_t i = 12U; i < MdecController::output_fifo_capacity; ++i) {
        if (!mdec->read_output(output) || output != 0x90000000U + i)
            return fail(__LINE__);
    }
    for (std::uint32_t i = 0U; i < 12U; ++i) {
        if (!mdec->read_output(output) || output != 0xA0000000U + i)
            return fail(__LINE__);
    }
    if (mdec->output_fifo_size() != 0U || mdec->has_output()) return fail(__LINE__);

    // Output block identity follows FIFO order, including ring wrap and
    // producer backpressure. STATUS selects the readable output block while
    // data is queued, then falls back to decoder/input progress when empty.
    {
        auto tagged = std::make_unique<MdecController>();
        tagged->set_current_block(5U);
        if (!tagged->push_output_block(0x11111111U, 0U) ||
            !tagged->push_output_block(0x22222222U, 1U) ||
            !tagged->push_output_block(0x33333333U, 2U))
            return fail(__LINE__);
        tagged->write_control(1U << 29U);
        if (((tagged->read_status() >> 16U) & 7U) != 0U)
            return fail(__LINE__);
        for (std::uint32_t expected = 0U; expected < 3U; ++expected) {
            if (!tagged->read_output(output) ||
                output != (0x11111111U + expected * 0x11111111U) ||
                ((tagged->read_status() >> 16U) & 7U) !=
                    (expected == 2U ? 5U : expected + 1U))
                return fail(__LINE__);
        }
        if (((tagged->read_status() >> 16U) & 7U) != 5U)
            return fail(__LINE__);

        // The DMA-facing endpoint read preserves each queued word's block tag.
        if (!tagged->push_output_block(0xABCDEF01U, 2U))
            return fail(__LINE__);
        std::uint8_t output_block = 0xFFU;
        if (!tagged->read_output_with_block(output, output_block) ||
            output != 0xABCDEF01U || output_block != 2U)
            return fail(__LINE__);

        for (std::uint32_t i = 0U; i < MdecController::output_fifo_capacity; ++i)
            if (!tagged->push_output_block(i, static_cast<std::uint8_t>(i % 4U)))
                return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 13U; ++i)
            if (!tagged->read_output(output)) return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 13U; ++i)
            if (!tagged->push_output_block(0x80000000U + i, 3U))
                return fail(__LINE__);
        if (((tagged->read_status() >> 16U) & 7U) != 1U)
            return fail(__LINE__);
        for (std::uint32_t i = 13U; i < MdecController::output_fifo_capacity; ++i)
            if (!tagged->read_output(output)) return fail(__LINE__);
        if (((tagged->read_status() >> 16U) & 7U) != 3U)
            return fail(__LINE__);
    }

    // Reset aborts command/FIFO state and restores the documented idle status.
    mdec->write_data(3U << 29U);
    mdec->push_output(0xCAFEBABEU);
    mdec->write_control(1U << 31U);
    if (mdec->read_status() != 0x80040000U ||
        mdec->parameter_words_remaining() != 0U ||
        mdec->output_fifo_size() != 0U ||
        mdec->can_accept_input() || mdec->has_output()) return fail(__LINE__);

    // MMIO integration and default DMA0/DMA1 endpoint wiring.
    auto bus = std::make_unique<PsxBus>();
    constexpr std::uint32_t source = 0x00003000U;
    constexpr std::uint32_t destination = 0x00004000U;
    constexpr std::uint32_t dma0_madr = DmaController::channel_base;
    constexpr std::uint32_t dma0_bcr = DmaController::channel_base + 4U;
    constexpr std::uint32_t dma0_chcr = DmaController::channel_base + 8U;
    constexpr std::uint32_t dma1_madr = DmaController::channel_base + 0x10U;
    constexpr std::uint32_t dma1_bcr = DmaController::channel_base + 0x14U;
    constexpr std::uint32_t dma1_chcr = DmaController::channel_base + 0x18U;
    if (bus->write32(source, 0x0BADF00DU) != MemoryAccess::success ||
        bus->write32(MdecController::data_address,
            (1U << 29U) | 1U) != MemoryAccess::success ||
        bus->write32(MdecController::control_status_address,
            1U << 30U) != MemoryAccess::success ||
        bus->write32(DmaController::dpcr_address, 1U << 3U) !=
            MemoryAccess::success ||
        bus->write32(dma0_madr, source) != MemoryAccess::success ||
        bus->write32(dma0_bcr, 1U) != MemoryAccess::success ||
        bus->write32(dma0_chcr, 0x11000001U) != MemoryAccess::success)
        return fail(__LINE__);
    bus->advance_cpu_cycles(1U);
    if (bus->mdec().parameter_words_remaining() != 0U ||
        (bus->mdec().read_status() & (1U << 30U)) == 0U ||
        bus->read32(dma0_chcr, status) != MemoryAccess::success ||
        (status & (1U << 24U)) != 0U) return fail(__LINE__);

    if (!bus->mdec().push_output(0x76543210U) ||
        bus->write32(MdecController::control_status_address,
            1U << 29U) != MemoryAccess::success ||
        bus->write32(DmaController::dpcr_address, 1U << 7U) !=
            MemoryAccess::success ||
        bus->write32(dma1_madr, destination) != MemoryAccess::success ||
        bus->write32(dma1_bcr, 1U) != MemoryAccess::success ||
        bus->write32(dma1_chcr, 0x11000000U) != MemoryAccess::success)
        return fail(__LINE__);
    bus->advance_cpu_cycles(1U);
    if (bus->read32(destination, status) != MemoryAccess::success ||
        status != 0x76543210U ||
        bus->mdec().output_fifo_size() != 0U ||
        bus->read32(dma1_chcr, status) != MemoryAccess::success ||
        (status & (1U << 24U)) != 0U) return fail(__LINE__);
    // Full MDEC DMA0 -> decode -> staged RGB24 FIFO -> DMA1 -> RAM path.
    {
        auto render_bus = std::make_unique<PsxBus>();
        constexpr std::uint32_t render_source = 0x00005000U;
        constexpr std::uint32_t render_destination = 0x00006000U;
        constexpr std::uint32_t render_dpcr = 0x00000088U;
        if (render_bus->write32(MdecController::control_status_address,
                (1U << 30U) | (1U << 29U)) != MemoryAccess::success ||
            render_bus->write32(MdecController::data_address,
                2U << 29U) != MemoryAccess::success)
            return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 16U; ++i)
            if (render_bus->write32(MdecController::data_address, 0x01010101U) !=
                MemoryAccess::success) return fail(__LINE__);
        if (render_bus->write32(MdecController::data_address,
                3U << 29U) != MemoryAccess::success)
            return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 32U; ++i)
            if (render_bus->write32(MdecController::data_address, 0x5A825A82U) !=
                MemoryAccess::success) return fail(__LINE__);
        if (render_bus->write32(MdecController::data_address,
                (1U << 29U) | (2U << 27U) | 12U) != MemoryAccess::success)
            return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 12U; ++i)
            if (render_bus->write32(render_source + i * 4U, 0xFE000408U) !=
                MemoryAccess::success) return fail(__LINE__);

        if (render_bus->write32(DmaController::dpcr_address, render_dpcr) !=
                MemoryAccess::success ||
            render_bus->write32(DmaController::channel_base, render_source) !=
                MemoryAccess::success ||
            render_bus->write32(DmaController::channel_base + 4U, 12U) !=
                MemoryAccess::success ||
            render_bus->write32(DmaController::channel_base + 8U,
                0x11000001U) != MemoryAccess::success)
            return fail(__LINE__);
        render_bus->advance_cpu_cycles(12U);
        if (render_bus->mdec().input_fifo_size() != 12U ||
            render_bus->mdec().output_fifo_size() !=
                MdecController::output_fifo_capacity)
            return fail(__LINE__);

        // Drain only the first 32 words, then stop DMA1. The output FIFO
        // must refill from the staging buffer and remain request-ready.
        if (render_bus->write32(DmaController::channel_base + 0x10U,
                render_destination) != MemoryAccess::success ||
            render_bus->write32(DmaController::channel_base + 0x14U,
                32U) != MemoryAccess::success ||
            render_bus->write32(DmaController::channel_base + 0x18U,
                0x11000000U) != MemoryAccess::success)
            return fail(__LINE__);
        render_bus->advance_cpu_cycles(48U);
        std::uint32_t rendered_word = 0U;
        std::uint32_t mdec_status = render_bus->mdec().read_status();
        if (render_bus->read32(render_destination, rendered_word) !=
                MemoryAccess::success || rendered_word != 0x82838082U ||
            render_bus->mdec().output_fifo_size() !=
                MdecController::output_fifo_capacity ||
            (mdec_status & (1U << 27U)) == 0U ||
            render_bus->read32(DmaController::channel_base + 0x18U, status) !=
                MemoryAccess::success || (status & (1U << 24U)) != 0U)
            return fail(__LINE__);

        // Restart DMA1 at the next RAM word. It drains the remaining 352
        // words, including the second macroblock, while the FIFO refills.
        if (render_bus->write32(DmaController::channel_base + 0x10U,
                render_destination + 32U * 4U) != MemoryAccess::success ||
            render_bus->write32(DmaController::channel_base + 0x14U,
                352U) != MemoryAccess::success ||
            render_bus->write32(DmaController::channel_base + 0x18U,
                0x11000000U) != MemoryAccess::success)
            return fail(__LINE__);
        render_bus->advance_cpu_cycles(400U);
        std::uint32_t second_macroblock_word = 0U;
        if (render_bus->read32(render_destination + 192U * 4U,
                second_macroblock_word) != MemoryAccess::success ||
            second_macroblock_word != 0x82838082U ||
            render_bus->mdec().output_fifo_size() != 0U ||
            (render_bus->mdec().read_status() & (1U << 27U)) != 0U ||
            render_bus->read32(DmaController::channel_base + 0x18U, status) !=
                MemoryAccess::success || (status & (1U << 24U)) != 0U)
            return fail(__LINE__);
    }


    // Full DMA0 -> monochrome MDEC output -> DMA1 coverage for 4-bit and 8-bit.
    // These cases verify that the staged output is not limited to RGB24.
    const auto verify_monochrome_dma = [&](std::uint32_t depth,
        std::uint32_t output_words, std::uint32_t expected_word) -> bool {
        auto mono_bus = std::make_unique<PsxBus>();
        constexpr std::uint32_t mono_source = 0x00007000U;
        constexpr std::uint32_t mono_destination = 0x00008000U;
        if (mono_bus->write32(MdecController::control_status_address,
                (1U << 30U) | (1U << 29U)) != MemoryAccess::success ||
            mono_bus->write32(MdecController::data_address,
                2U << 29U) != MemoryAccess::success)
            return false;
        for (std::uint32_t i = 0U; i < 16U; ++i)
            if (mono_bus->write32(MdecController::data_address, 0x01010101U) !=
                MemoryAccess::success) return false;
        if (mono_bus->write32(MdecController::data_address,
                3U << 29U) != MemoryAccess::success)
            return false;
        for (std::uint32_t i = 0U; i < 32U; ++i)
            if (mono_bus->write32(MdecController::data_address, 0x5A825A82U) !=
                MemoryAccess::success) return false;
        if (mono_bus->write32(MdecController::data_address,
                (1U << 29U) | (depth << 27U) | 1U) != MemoryAccess::success ||
            mono_bus->write32(mono_source, 0xFE000408U) != MemoryAccess::success ||
            mono_bus->write32(DmaController::dpcr_address, 0x88U) !=
                MemoryAccess::success ||
            mono_bus->write32(DmaController::channel_base, mono_source) !=
                MemoryAccess::success ||
            mono_bus->write32(DmaController::channel_base + 4U, 1U) !=
                MemoryAccess::success ||
            mono_bus->write32(DmaController::channel_base + 8U, 0x11000001U) !=
                MemoryAccess::success)
            return false;
        mono_bus->advance_cpu_cycles(2U);
        if (mono_bus->mdec().output_fifo_size() != output_words)
            return false;
        if (mono_bus->write32(DmaController::channel_base + 0x10U,
                mono_destination) != MemoryAccess::success ||
            mono_bus->write32(DmaController::channel_base + 0x14U,
                output_words) != MemoryAccess::success ||
            mono_bus->write32(DmaController::channel_base + 0x18U,
                0x11000000U) != MemoryAccess::success)
            return false;
        mono_bus->advance_cpu_cycles(output_words + 8U);
        for (std::uint32_t i = 0U; i < output_words; ++i) {
            std::uint32_t actual = 0U;
            if (mono_bus->read32(mono_destination + i * 4U, actual) !=
                    MemoryAccess::success || actual != expected_word)
                return false;
        }
        std::uint32_t dma_status = 0U;
        return mono_bus->mdec().output_fifo_size() == 0U &&
            mono_bus->read32(DmaController::channel_base + 0x18U,
                dma_status) == MemoryAccess::success &&
            (dma_status & (1U << 24U)) == 0U;
    };
    if (!verify_monochrome_dma(0U, 8U, 0x88888888U) ||
        !verify_monochrome_dma(1U, 16U, 0x81818181U))
        return fail(__LINE__);


    // Full RGB15 DMA0 -> MDEC -> DMA1 -> RAM integration.
    {
        auto rgb15_bus = std::make_unique<PsxBus>();
        constexpr std::uint32_t source = 0x00009000U;
        constexpr std::uint32_t destination = 0x0000A000U;
        if (rgb15_bus->write32(MdecController::control_status_address,
                (1U << 30U) | (1U << 29U)) != MemoryAccess::success ||
            rgb15_bus->write32(MdecController::data_address,
                2U << 29U) != MemoryAccess::success)
            return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 16U; ++i)
            if (rgb15_bus->write32(MdecController::data_address, 0x01010101U) !=
                MemoryAccess::success) return fail(__LINE__);
        if (rgb15_bus->write32(MdecController::data_address,
                3U << 29U) != MemoryAccess::success)
            return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 32U; ++i)
            if (rgb15_bus->write32(MdecController::data_address, 0x5A825A82U) !=
                MemoryAccess::success) return fail(__LINE__);
        if (rgb15_bus->write32(MdecController::data_address,
                (1U << 29U) | (3U << 27U) | 6U) != MemoryAccess::success)
            return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 6U; ++i)
            if (rgb15_bus->write32(source + i * 4U, 0xFE000408U) !=
                MemoryAccess::success) return fail(__LINE__);
        if (rgb15_bus->write32(DmaController::dpcr_address, 0x88U) !=
                MemoryAccess::success ||
            rgb15_bus->write32(DmaController::channel_base, source) !=
                MemoryAccess::success ||
            rgb15_bus->write32(DmaController::channel_base + 4U, 6U) !=
                MemoryAccess::success ||
            rgb15_bus->write32(DmaController::channel_base + 8U, 0x11000001U) !=
                MemoryAccess::success)
            return fail(__LINE__);
        rgb15_bus->advance_cpu_cycles(8U);
        if (rgb15_bus->mdec().output_fifo_size() !=
                MdecController::output_fifo_capacity)
            return fail(__LINE__);
        if (rgb15_bus->write32(DmaController::channel_base + 0x10U,
                destination) != MemoryAccess::success ||
            rgb15_bus->write32(DmaController::channel_base + 0x14U,
                128U) != MemoryAccess::success ||
            rgb15_bus->write32(DmaController::channel_base + 0x18U,
                0x11000000U) != MemoryAccess::success)
            return fail(__LINE__);
        rgb15_bus->advance_cpu_cycles(160U);
        std::uint32_t first_rgb15_word = 0U;
        std::uint32_t dma_status = 0U;
        if (rgb15_bus->read32(destination, first_rgb15_word) !=
                MemoryAccess::success ||
            first_rgb15_word != 0x42104210U ||
            rgb15_bus->mdec().output_fifo_size() != 0U ||
            rgb15_bus->read32(DmaController::channel_base + 0x18U,
                dma_status) != MemoryAccess::success ||
            (dma_status & (1U << 24U)) != 0U)
            return fail(__LINE__);
    }

    // Deferred decode progression: FIFO writes only enqueue compressed input.
    // The live colored producer emits four contiguous 8x8 output blocks.
    // STATUS follows each block through FIFO refill for both packed depths.
    {
        const auto verify_block_status = [](std::uint32_t depth,
            std::size_t words_per_block) {
            auto target_controller = std::make_unique<MdecController>();
            target_controller->write_control((1U << 30U) | (1U << 29U));
            target_controller->write_data(2U << 29U);
            for (std::uint32_t i = 0U; i < 16U; ++i)
                if (!target_controller->write_input(0x01010101U)) return false;
            target_controller->write_data(3U << 29U);
            for (std::uint32_t i = 0U; i < 32U; ++i)
                if (!target_controller->write_input(0x5A825A82U)) return false;
            target_controller->write_data((1U << 29U) | (depth << 27U) | 6U);
            for (std::uint32_t i = 0U; i < 6U; ++i)
                if (!target_controller->write_input(0xFE000408U)) return false;

            std::uint32_t word = 0U;
            for (std::uint32_t block = 0U; block < 4U; ++block) {
                for (std::size_t i = 0U; i < words_per_block; ++i) {
                    if (target_controller->output_fifo_size() == 0U ||
                        ((target_controller->read_status() >> 16U) & 7U) != block ||
                        !target_controller->read_output(word)) return false;
                }
            }
            return target_controller->output_fifo_size() == 0U &&
                ((target_controller->read_status() >> 16U) & 7U) == 4U &&
                (target_controller->read_status() & (1U << 29U)) == 0U;
        };
        if (!verify_block_status(3U, 32U) ||
            !verify_block_status(2U, 48U)) return fail(__LINE__);
    }

    // Six explicit work units produce one RGB24 macroblock, one DCT block at a time.
    // These are decoder work units, not claimed hardware clock counts.
    {
        auto deferred = std::make_unique<MdecController>();
        deferred->write_control((1U << 30U) | (1U << 29U));
        deferred->write_data(2U << 29U);
        for (std::uint32_t i = 0U; i < 16U; ++i)
            if (!deferred->write_input(0x01010101U)) return fail(__LINE__);
        deferred->write_data(3U << 29U);
        for (std::uint32_t i = 0U; i < 32U; ++i)
            if (!deferred->write_input(0x5A825A82U)) return fail(__LINE__);

        deferred->set_deferred_decode_enabled(true);
        deferred->write_data((1U << 29U) | (2U << 27U) | 6U);
        for (std::uint32_t i = 0U; i < 6U; ++i)
            if (!deferred->write_input(0xFE000408U)) return fail(__LINE__);
        if (deferred->input_fifo_size() != 12U ||
            deferred->output_fifo_size() != 0U ||
            (deferred->read_status() & (1U << 29U)) == 0U)
            return fail(__LINE__);

        for (std::uint32_t block = 0U; block < 5U; ++block) {
            deferred->advance_decode_work_unit();
            if (deferred->output_fifo_size() != 0U ||
                deferred->input_fifo_size() != 12U - (block + 1U) * 2U)
                return fail(__LINE__);
        }
        deferred->advance_decode_work_unit();
        if (deferred->input_fifo_size() != 0U ||
            deferred->output_fifo_size() != MdecController::output_fifo_capacity)
            return fail(__LINE__);
        std::uint32_t first_deferred_word = 0U;
        if (!deferred->read_output(first_deferred_word) ||
            first_deferred_word != 0x82838082U)
            return fail(__LINE__);

        // Staged macroblock output is also advanced explicitly. Draining one
        // word does not synchronously refill the FIFO; a work unit pumps the
        // next staged word while preserving the already-decoded input state.
        if (deferred->output_fifo_size() !=
                MdecController::output_fifo_capacity - 1U)
            return fail(__LINE__);
        deferred->advance_decode_work_unit();
        if (deferred->output_fifo_size() !=
                MdecController::output_fifo_capacity ||
            deferred->input_fifo_size() != 0U)
            return fail(__LINE__);

        std::uint32_t staged_word = 0U;
        for (std::size_t i = 0U; i < MdecController::output_fifo_capacity; ++i)
            if (!deferred->read_output(staged_word)) return fail(__LINE__);
        if (deferred->output_fifo_size() != 0U) return fail(__LINE__);
        deferred->advance_decode_work_unit();
        if (deferred->output_fifo_size() !=
                MdecController::output_fifo_capacity ||
            deferred->input_fifo_size() != 0U)
            return fail(__LINE__);
    }


    // Deferred RGB15 progression must preserve the complete payload, not just
    // the first FIFO window. Compare against the established immediate path.
    {
        const auto configure_rgb15 = [](MdecController& target, bool deferred) {
            target.write_control((1U << 30U) | (1U << 29U));
            target.write_data(2U << 29U);
            for (std::uint32_t i = 0U; i < 16U; ++i)
                if (!target.write_input(0x01010101U)) return false;
            target.write_data(3U << 29U);
            for (std::uint32_t i = 0U; i < 32U; ++i)
                if (!target.write_input(0x5A825A82U)) return false;
            target.set_deferred_decode_enabled(deferred);
            target.write_data((1U << 29U) | (3U << 27U) | 6U);
            for (std::uint32_t i = 0U; i < 6U; ++i)
                if (!target.write_input(0xFE000408U)) return false;
            return true;
        };

        auto immediate = std::make_unique<MdecController>();
        auto deferred = std::make_unique<MdecController>();
        if (!configure_rgb15(*immediate, false) ||
            !configure_rgb15(*deferred, true) ||
            immediate->output_fifo_size() != MdecController::output_fifo_capacity ||
            deferred->output_fifo_size() != 0U ||
            deferred->input_fifo_size() != 12U)
            return fail(__LINE__);

        std::array<std::uint32_t, 128U> immediate_payload{};
        std::array<std::uint32_t, 128U> deferred_payload{};
        for (std::size_t i = 0U; i < immediate_payload.size(); ++i) {
            if (!immediate->read_output(immediate_payload[i]))
                return fail(__LINE__);
        }
        if (immediate_payload[0] != 0x42104210U ||
            immediate->output_fifo_size() != 0U ||
            (immediate->read_status() & (1U << 29U)) != 0U)
            return fail(__LINE__);

        for (std::uint32_t block = 0U; block < 6U; ++block) {
            deferred->advance_decode_work_unit();
            if (deferred->input_fifo_size() !=
                    12U - static_cast<std::size_t>(block + 1U) * 2U)
                return fail(__LINE__);
        }
        if (deferred->output_fifo_size() != MdecController::output_fifo_capacity)
            return fail(__LINE__);

        for (std::size_t i = 0U; i < deferred_payload.size(); ++i) {
            if (deferred->output_fifo_size() == 0U)
                deferred->advance_decode_work_unit();
            if (!deferred->read_output(deferred_payload[i]))
                return fail(__LINE__);
        }
        if (deferred->output_fifo_size() != 0U ||
            deferred->input_fifo_size() != 0U ||
            (deferred->read_status() & (1U << 29U)) != 0U ||
            deferred_payload != immediate_payload)
            return fail(__LINE__);
    }


    // Deferred monochrome modes must match immediate output in both packing
    // formats, including exact payload length and final command state.
    const auto verify_deferred_monochrome = [](
        std::uint32_t depth, std::size_t expected_words,
        std::uint32_t expected_first) -> bool {
        const auto configure = [depth](MdecController& target, bool deferred) {
            target.write_control((1U << 30U) | (1U << 29U));
            target.write_data(2U << 29U);
            for (std::uint32_t i = 0U; i < 16U; ++i)
                if (!target.write_input(0x01010101U)) return false;
            target.write_data(3U << 29U);
            for (std::uint32_t i = 0U; i < 32U; ++i)
                if (!target.write_input(0x5A825A82U)) return false;
            target.set_deferred_decode_enabled(deferred);
            target.write_data((1U << 29U) | (depth << 27U) | 1U);
            return target.write_input(0xFE000408U);
        };

        auto immediate = std::make_unique<MdecController>();
        auto deferred = std::make_unique<MdecController>();
        if (!configure(*immediate, false) || !configure(*deferred, true) ||
            immediate->output_fifo_size() != expected_words ||
            deferred->output_fifo_size() != 0U ||
            deferred->input_fifo_size() != 2U)
            return false;

        std::array<std::uint32_t, 16U> immediate_payload{};
        std::array<std::uint32_t, 16U> deferred_payload{};
        for (std::size_t i = 0U; i < expected_words; ++i)
            if (!immediate->read_output(immediate_payload[i])) return false;
        if (immediate_payload[0] != expected_first ||
            immediate->output_fifo_size() != 0U ||
            (immediate->read_status() & (1U << 29U)) != 0U)
            return false;

        deferred->advance_decode_work_unit();
        if (deferred->input_fifo_size() != 0U ||
            deferred->output_fifo_size() != expected_words)
            return false;
        for (std::size_t i = 0U; i < expected_words; ++i)
            if (!deferred->read_output(deferred_payload[i])) return false;
        return deferred->output_fifo_size() == 0U &&
            (deferred->read_status() & (1U << 29U)) == 0U &&
            deferred_payload == immediate_payload;
    };
    if (!verify_deferred_monochrome(0U, 8U, 0x88888888U) ||
        !verify_deferred_monochrome(1U, 16U, 0x81818181U))
        return fail(__LINE__);


    // Deferred RGB24 must preserve every packed output word and block tag
    // across repeated 32-word FIFO refills, matching the immediate producer.
    {
        const auto configure_rgb24 = [](MdecController& target, bool deferred) {
            target.write_control((1U << 30U) | (1U << 29U));
            target.write_data(2U << 29U);
            for (std::uint32_t i = 0U; i < 16U; ++i)
                if (!target.write_input(0x01010101U)) return false;
            target.write_data(3U << 29U);
            for (std::uint32_t i = 0U; i < 32U; ++i)
                if (!target.write_input(0x5A825A82U)) return false;
            target.set_deferred_decode_enabled(deferred);
            target.write_data((1U << 29U) | (2U << 27U) | 6U);
            for (std::uint32_t i = 0U; i < 6U; ++i)
                if (!target.write_input(0xFE000408U)) return false;
            return true;
        };

        auto immediate = std::make_unique<MdecController>();
        auto deferred = std::make_unique<MdecController>();
        if (!configure_rgb24(*immediate, false) ||
            !configure_rgb24(*deferred, true) ||
            immediate->output_fifo_size() != MdecController::output_fifo_capacity ||
            deferred->output_fifo_size() != 0U ||
            deferred->input_fifo_size() != 12U)
            return fail(__LINE__);

        std::array<std::uint32_t, 192U> immediate_payload{};
        std::array<std::uint32_t, 192U> deferred_payload{};
        std::array<std::uint8_t, 192U> immediate_blocks{};
        std::array<std::uint8_t, 192U> deferred_blocks{};

        for (std::size_t i = 0U; i < immediate_payload.size(); ++i) {
            if (immediate->output_fifo_size() == 0U)
                return fail(__LINE__);
            if (!immediate->read_output_with_block(
                    immediate_payload[i], immediate_blocks[i]))
                return fail(__LINE__);
        }
        if (immediate_payload[0] != 0x82838082U ||
            immediate->output_fifo_size() != 0U ||
            (immediate->read_status() & (1U << 29U)) != 0U)
            return fail(__LINE__);

        for (std::uint32_t block = 0U; block < 6U; ++block) {
            deferred->advance_decode_work_unit();
            if (deferred->input_fifo_size() !=
                    12U - static_cast<std::size_t>(block + 1U) * 2U)
                return fail(__LINE__);
        }
        if (deferred->output_fifo_size() != MdecController::output_fifo_capacity)
            return fail(__LINE__);

        for (std::size_t i = 0U; i < deferred_payload.size(); ++i) {
            if (deferred->output_fifo_size() == 0U)
                deferred->advance_decode_work_unit();
            if (!deferred->read_output_with_block(
                    deferred_payload[i], deferred_blocks[i]))
                return fail(__LINE__);
        }
        if (deferred->output_fifo_size() != 0U ||
            deferred->input_fifo_size() != 0U ||
            (deferred->read_status() & (1U << 29U)) != 0U ||
            deferred_payload != immediate_payload ||
            deferred_blocks != immediate_blocks)
            return fail(__LINE__);

        for (std::size_t i = 0U; i < deferred_blocks.size(); ++i)
            if (deferred_blocks[i] != static_cast<std::uint8_t>(i / 48U))
                return fail(__LINE__);
    }

    return true;
}
