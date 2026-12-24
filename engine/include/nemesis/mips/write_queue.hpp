#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// One pending CPU store. address is a physical, word-aligned address;
// byte_enable uses bit 0 for the least-significant byte lane.
struct CpuWriteQueueEntry final {
    std::uint32_t address{};
    std::uint32_t value{};
    std::uint8_t byte_enable{0x0FU};
    // Stable identity lets a suspended CPU store observe its exact FIFO entry.
    std::uint64_t entry_id{};
};

// Structural model of the PS1 R3000A's four-entry W-buffer.
// Bus retirement and cycle timing deliberately belong to the bus/interpreter
// integration layer; this class only guarantees capacity and FIFO ordering.
class CpuWriteQueue final {
public:
    static constexpr std::size_t capacity = 4U;

    [[nodiscard]] auto size() const noexcept -> std::size_t { return size_; }
    [[nodiscard]] auto empty() const noexcept -> bool { return size_ == 0U; }
    [[nodiscard]] auto full() const noexcept -> bool { return size_ == capacity; }

    [[nodiscard]] auto enqueue(
        std::uint32_t physical_address,
        std::uint32_t value,
        std::uint8_t byte_enable = 0x0FU) noexcept -> bool {
        std::uint64_t ignored_id = 0U;
        return enqueue_with_id(
            physical_address, value, byte_enable, ignored_id);
    }

    // The returned identity travels with the entry through FIFO retirement.
    // It is independent of the ring slot, which is reused as the queue wraps.
    [[nodiscard]] auto enqueue_with_id(
        std::uint32_t physical_address,
        std::uint32_t value,
        std::uint8_t byte_enable,
        std::uint64_t& entry_id) noexcept -> bool {
        if (full() || (byte_enable & 0x0FU) == 0U) return false;
        auto id = next_entry_id_++;
        if (id == 0U) id = next_entry_id_++;
        const auto tail = (head_ + size_) % capacity;
        entries_[tail] = CpuWriteQueueEntry{
            physical_address & ~3U,
            value,
            static_cast<std::uint8_t>(byte_enable & 0x0FU),
            id};
        ++size_;
        entry_id = id;
        return true;
    }

    [[nodiscard]] auto front() const noexcept -> const CpuWriteQueueEntry* {
        return empty() ? nullptr : &entries_[head_];
    }

    [[nodiscard]] auto pop(CpuWriteQueueEntry& entry) noexcept -> bool {
        if (empty()) return false;
        entry = entries_[head_];
        head_ = (head_ + 1U) % capacity;
        --size_;
        return true;
    }

    // A read from a word with a pending store must wait until that store and
    // every older entry have retired, preserving externally visible order.
    [[nodiscard]] auto entries_through(std::uint32_t physical_address) const noexcept
        -> std::size_t {
        const auto word_address = physical_address & ~3U;
        std::size_t last_match = 0U;
        for (std::size_t i = 0U; i < size_; ++i) {
            const auto index = (head_ + i) % capacity;
            if (entries_[index].address == word_address) last_match = i + 1U;
        }
        return last_match;
    }

    // A RAM read must wait through the newest queued store in the same
    // physical 64-byte region. Retiring through that entry also preserves FIFO
    // order for any older stores in other regions.
    [[nodiscard]] auto entries_through_64_byte_region(
        std::uint32_t physical_address) const noexcept -> std::size_t {
        constexpr std::uint32_t region_mask = ~0x3FU;
        const auto region = physical_address & region_mask;
        std::size_t last_match = 0U;
        for (std::size_t i = 0U; i < size_; ++i) {
            const auto index = (head_ + i) % capacity;
            if ((entries_[index].address & region_mask) == region)
                last_match = i + 1U;
        }
        return last_match;
    }

    auto clear() noexcept -> void {
        head_ = 0U;
        size_ = 0U;
    }

private:
    std::array<CpuWriteQueueEntry, capacity> entries_{};
    std::size_t head_{};
    std::size_t size_{};
    std::uint64_t next_entry_id_{1U};
};

} // namespace nemesis::mips
