#pragma once

#include <cstdint>
#include <span>

namespace nemesis::mips {

// Supplies one decoded 2048-byte user-data sector at an absolute CD MSF LBA.
// Implementations own track selection and raw-sector extraction policy.
class CdromSectorSource {
public:
    virtual ~CdromSectorSource() = default;
    [[nodiscard]] virtual auto read_user_data_sector(
        std::uint32_t absolute_lba, std::span<std::uint8_t> destination) noexcept -> bool = 0;
};

} // namespace nemesis::mips
