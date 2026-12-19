#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nemesis::disc {

enum class CueError : std::uint8_t {
    none,
    empty_input,
    malformed_line,
    unsupported_file_type,
    unsupported_track_mode,
    invalid_track_number,
    duplicate_track_number,
    track_without_file,
    invalid_index,
    duplicate_index,
    duplicate_pregap,
    invalid_timestamp,
    missing_index_one,
};

struct CueFile {
    std::string name;
};

struct CueIndex {
    std::uint8_t number{};
    std::uint64_t frame{};
};

enum class CueTrackMode : std::uint8_t {
    audio,
    mode1_2048,
    mode1_2352,
    mode2_2336,
    mode2_2352,
};

struct CueTrack {
    std::uint8_t number{};
    std::size_t file_index{};
    std::uint16_t sector_size{};
    bool audio{};
    std::vector<CueIndex> indices;
    std::uint64_t pregap_frames{};
    CueTrackMode mode{CueTrackMode::mode1_2048};
    bool has_pregap{};
};

struct CueSheet {
    std::vector<CueFile> files;
    std::vector<CueTrack> tracks;
};

struct CueParseResult {
    CueSheet sheet;
    CueError error{CueError::none};
    std::size_t line{};

    [[nodiscard]] explicit operator bool() const noexcept {
        return error == CueError::none;
    }
};

// Parses CUE metadata only. It does not open files or claim that a referenced
// binary image is readable or that its sector layout has been validated.
[[nodiscard]] auto parse_cue_sheet(std::string_view text) -> CueParseResult;

} // namespace nemesis::disc
