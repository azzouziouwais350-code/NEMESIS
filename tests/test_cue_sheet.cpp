#include <nemesis/disc/cue_sheet.hpp>
#include <string_view>
auto test_cue_sheet() -> bool {
    using nemesis::disc::CueError;using nemesis::disc::parse_cue_sheet;
    constexpr std::string_view cue=
        "REM SESSION 01\nFILE \"resident evil 3.bin\" BINARY\n"
        "TRACK 01 MODE2/2352\nINDEX 01 00:00:00\n"
        "TRACK 02 AUDIO\nPREGAP 00:02:00\n"
        "INDEX 00 12:34:00\nINDEX 01 12:36:00\n";
    const auto p=parse_cue_sheet(cue);
    if(!p||p.sheet.files.size()!=1||p.sheet.files[0].name!="resident evil 3.bin"||
       p.sheet.tracks.size()!=2)return false;
    const auto& d=p.sheet.tracks[0];const auto& a=p.sheet.tracks[1];
    if(d.sector_size!=2352||d.audio||d.indices.size()!=1||d.indices[0].frame!=0||
       a.sector_size!=2352||!a.audio||a.pregap_frames!=150||a.indices.size()!=2||
       a.indices[1].frame!=56700)return false;
    const auto multi=parse_cue_sheet(
        "FILE first.bin BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\n"
        "FILE second.bin BINARY\nTRACK 02 MODE2/2336\nINDEX 01 00:00:00\n");
    if(!multi||multi.sheet.files.size()!=2||multi.sheet.tracks[1].file_index!=1||
       multi.sheet.tracks[1].sector_size!=2336)return false;
    const auto reused=parse_cue_sheet(
        "FILE first.bin BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\n"
        "FILE second.bin BINARY\nTRACK 02 MODE1/2352\nINDEX 01 00:00:00\n"
        "FILE first.bin BINARY\nTRACK 03 MODE1/2048\nINDEX 01 00:00:02\n");
    if(!reused||reused.sheet.files.size()!=2||
       reused.sheet.tracks[0].file_index!=reused.sheet.tracks[2].file_index||
       reused.sheet.tracks[2].file_index!=0U)return false;
    const auto mixed_case=parse_cue_sheet(
        "file \"Case Sensitive.bin\" binary\n"
        "track 01 mode2/2352\nindex 01 00:00:00\n"
        "track 02 audio\npregap 00:00:02\n"
        "index 01 00:02:00\n");
    if(!mixed_case||mixed_case.sheet.files.size()!=1||
       mixed_case.sheet.files[0].name!="Case Sensitive.bin"||
       mixed_case.sheet.tracks.size()!=2||
       mixed_case.sheet.tracks[0].mode!=nemesis::disc::CueTrackMode::mode2_2352||
       mixed_case.sheet.tracks[1].mode!=nemesis::disc::CueTrackMode::audio||
       !mixed_case.sheet.tracks[1].has_pregap||
       mixed_case.sheet.tracks[1].pregap_frames!=2U)return false;
    const auto decreasing_index=parse_cue_sheet(
        "FILE x.bin BINARY\\nTRACK 01 MODE1/2352\\n"
        "INDEX 00 00:01:00\\nINDEX 01 00:00:59\\n");
    if(decreasing_index.error!=CueError::invalid_index||
       decreasing_index.line!=4)return false;
    const auto bad=parse_cue_sheet("FILE x.bin BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:60:00\n");
    if(bad.error!=CueError::invalid_timestamp||bad.line!=3)return false;
    const auto missing=parse_cue_sheet("FILE x.bin BINARY\nTRACK 01 MODE1/2048\nINDEX 00 00:00:00\n");
    if(missing.error!=CueError::missing_index_one)return false;
    const auto duplicate_zero_pregap=parse_cue_sheet(
        "FILE x.bin BINARY\nTRACK 01 MODE1/2048\nPREGAP 00:00:00\n"
        "PREGAP 00:00:01\nINDEX 01 00:00:00\n");
    if(duplicate_zero_pregap.error!=CueError::duplicate_pregap ||
       duplicate_zero_pregap.line!=4)return false;
    const auto dup=parse_cue_sheet("FILE x.bin BINARY\nTRACK 01 AUDIO\nINDEX 01 00:00:00\nTRACK 01 AUDIO\nINDEX 01 00:01:00\n");
    if(dup.error!=CueError::duplicate_track_number)return false;
    const auto unsupported=parse_cue_sheet("FILE x.bin MOTOROLA\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n");
    if(unsupported.error!=CueError::unsupported_file_type)return false;
    return parse_cue_sheet("").error==CueError::empty_input;
}
