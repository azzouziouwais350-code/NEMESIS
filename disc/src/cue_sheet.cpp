#include <nemesis/disc/cue_sheet.hpp>
#include <algorithm>
#include <charconv>
#include <iterator>
#include <string_view>
namespace nemesis::disc {
namespace {
auto equals_ascii_case_insensitive(std::string_view left,
                                   std::string_view right) noexcept -> bool {
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0U; i < left.size(); ++i) {
        const auto upper = [](char value) noexcept {
            return value >= 'a' && value <= 'z'
                ? static_cast<char>(value - 'a' + 'A') : value;
        };
        if (upper(left[i]) != upper(right[i])) return false;
    }
    return true;
}
auto trim(std::string_view v) noexcept -> std::string_view {
    const auto a=v.find_first_not_of(" \t\r");
    if(a==std::string_view::npos)return {};
    const auto b=v.find_last_not_of(" \t\r");
    return v.substr(a,b-a+1U);
}
auto token(std::string_view& v) noexcept -> std::string_view {
    v=trim(v); const auto e=v.find_first_of(" \t");
    if(e==std::string_view::npos){auto r=v;v={};return r;}
    auto r=v.substr(0U,e);v.remove_prefix(e);return r;
}
auto number(std::string_view v,unsigned& n) noexcept -> bool {
    if(v.empty())return false;
    const auto r=std::from_chars(v.data(),v.data()+v.size(),n);
    return r.ec==std::errc{}&&r.ptr==v.data()+v.size();
}
auto timestamp(std::string_view v,std::uint64_t& frames) noexcept -> bool {
    const auto a=v.find(':'); const auto b=a==v.npos?a:v.find(':',a+1U);
    if(a==v.npos||b==v.npos||v.find(':',b+1U)!=v.npos)return false;
    unsigned m=0,s=0,f=0;
    if(!number(v.substr(0,a),m)||!number(v.substr(a+1,b-a-1),s)||
       !number(v.substr(b+1),f)||s>=60U||f>=75U)return false;
    frames=static_cast<std::uint64_t>(m)*4500U+static_cast<std::uint64_t>(s)*75U+f;
    return true;
}
auto mode_info(std::string_view m,std::uint16_t& size,bool& audio,
               CueTrackMode& mode) noexcept -> bool {
    audio=equals_ascii_case_insensitive(m, "AUDIO");
    if(audio){size=2352;mode=CueTrackMode::audio;return true;}
    if(equals_ascii_case_insensitive(m,"MODE1/2048")){size=2048;mode=CueTrackMode::mode1_2048;return true;}
    if(equals_ascii_case_insensitive(m,"MODE1/2352")){size=2352;mode=CueTrackMode::mode1_2352;return true;}
    if(equals_ascii_case_insensitive(m,"MODE2/2352")){size=2352;mode=CueTrackMode::mode2_2352;return true;}
    if(equals_ascii_case_insensitive(m,"MODE2/2336")){size=2336;mode=CueTrackMode::mode2_2336;return true;}
    return false;
}
}
auto parse_cue_sheet(std::string_view text) -> CueParseResult {
    CueParseResult out{};
    if(trim(text).empty()){out.error=CueError::empty_input;return out;}
    CueTrack* track=nullptr; std::size_t file=0,line_no=0; bool have_file=false;
    while(!text.empty()){
        ++line_no; const auto nl=text.find('\n');
        auto line=trim(text.substr(0,nl));
        text=nl==text.npos?std::string_view{}:text.substr(nl+1);
        if(line.empty()||line.front()==';')continue;
        const auto cmd=token(line);
        if(equals_ascii_case_insensitive(cmd,"FILE")){
            track=nullptr; line=trim(line); std::string_view name;
            if(!line.empty()&&line.front()=='"'){
                const auto end=line.find('"',1);
                if(end==line.npos){out.error=CueError::malformed_line;out.line=line_no;return out;}
                name=line.substr(1,end-1);line.remove_prefix(end+1);
            }else name=token(line);
            const auto type=token(line);
            if(name.empty()||!equals_ascii_case_insensitive(type,"BINARY")||!trim(line).empty()){
                out.error=CueError::unsupported_file_type;out.line=line_no;return out;
            }
            const auto existing = std::find_if(
                out.sheet.files.begin(), out.sheet.files.end(),
                [name](const CueFile& candidate) {
                    return candidate.name == name;
                });
            if (existing == out.sheet.files.end()) {
                out.sheet.files.push_back({std::string(name)});
                file = out.sheet.files.size() - 1U;
            } else {
                file = static_cast<std::size_t>(
                    std::distance(out.sheet.files.begin(), existing));
            }
            have_file=true;
        }else if(equals_ascii_case_insensitive(cmd,"TRACK")){
            if(!have_file){out.error=CueError::track_without_file;out.line=line_no;return out;}
            unsigned n=0;const auto nt=token(line);const auto mt=token(line);
            std::uint16_t size=0;bool audio=false;CueTrackMode mode{};
            if(!number(nt,n)||n==0||n>99)out.error=CueError::invalid_track_number;
            else if(std::any_of(out.sheet.tracks.begin(),out.sheet.tracks.end(),
                [n](const CueTrack& t){return t.number==n;}))out.error=CueError::duplicate_track_number;
            else if(!mode_info(mt,size,audio,mode)||!trim(line).empty())out.error=CueError::unsupported_track_mode;
            if(out.error!=CueError::none){out.line=line_no;return out;}
            out.sheet.tracks.push_back({static_cast<std::uint8_t>(n),file,size,audio,{},0});
            track=&out.sheet.tracks.back();track->mode=mode;
        }else if(equals_ascii_case_insensitive(cmd,"INDEX")){
            if(!track){out.error=CueError::invalid_index;out.line=line_no;return out;}
            unsigned n=0;std::uint64_t frame=0;
            if(!number(token(line),n)||n>99||!timestamp(token(line),frame)||!trim(line).empty()){
                out.error=CueError::invalid_timestamp;out.line=line_no;return out;
            }
            if(std::any_of(track->indices.begin(),track->indices.end(),
                [n](const CueIndex& i){return i.number==n;})){
                out.error=CueError::duplicate_index;out.line=line_no;return out;
            }
            if(!track->indices.empty()&&
               (n<=track->indices.back().number||
                frame<track->indices.back().frame)){
                out.error=CueError::invalid_index;out.line=line_no;return out;
            }
            track->indices.push_back({static_cast<std::uint8_t>(n),frame});
        }else if(equals_ascii_case_insensitive(cmd,"PREGAP")){
            std::uint64_t frame=0;
            if(!track||!timestamp(token(line),frame)||!trim(line).empty()){
                out.error=CueError::invalid_timestamp;out.line=line_no;return out;
            }
            if(track->has_pregap){
                out.error=CueError::duplicate_pregap;out.line=line_no;return out;
            }
            track->has_pregap=true;
            track->pregap_frames=frame;
        }else if(equals_ascii_case_insensitive(cmd,"REM")||equals_ascii_case_insensitive(cmd,"TITLE")||equals_ascii_case_insensitive(cmd,"PERFORMER")||equals_ascii_case_insensitive(cmd,"SONGWRITER")||
                 equals_ascii_case_insensitive(cmd,"CATALOG")||equals_ascii_case_insensitive(cmd,"FLAGS")||equals_ascii_case_insensitive(cmd,"ISRC")||equals_ascii_case_insensitive(cmd,"CDTEXTFILE")){
            continue;
        }else{out.error=CueError::malformed_line;out.line=line_no;return out;}
    }
    if(out.sheet.files.empty()||out.sheet.tracks.empty()){
        out.error=CueError::malformed_line;out.line=line_no;return out;
    }
    for(std::size_t i=0;i<out.sheet.tracks.size();++i){
        const auto& t=out.sheet.tracks[i];
        if(std::none_of(t.indices.begin(),t.indices.end(),
            [](const CueIndex& x){return x.number==1;})){
            out.error=CueError::missing_index_one;out.line=line_no;return out;
        }
        if(i&&t.number<=out.sheet.tracks[i-1].number){
            out.error=CueError::invalid_track_number;out.line=line_no;return out;
        }
    }
    return out;
}
}
