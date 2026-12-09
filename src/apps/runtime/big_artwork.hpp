#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

namespace sfx::apps::runtime {
inline constexpr std::size_t big_artwork_limit=65536;
// A compact file can expand when each chained command gains its own prefix.
inline constexpr std::size_t big_welcome_budget=2*big_artwork_limit+512;
inline constexpr unsigned big_footer_rows=4;

struct BigMode {
    unsigned height;
    unsigned cell_height;
    unsigned usable_rows() const {return height/cell_height-1;}
    unsigned art_height() const {return (usable_rows()-big_footer_rows)*cell_height;}
};
inline constexpr std::array<BigMode,3> big_modes{{{200,8},{350,14},{480,16}}};

struct BigArtwork {
    std::string commands;
    std::string sound;
    unsigned mode_index{};
    const BigMode& mode() const {return big_modes[mode_index];}
};

inline std::optional<BigArtwork> big_visual_commands(std::string_view input) {
    if (input.size()>big_artwork_limit)return {};
    BigArtwork result;
    bool drawing=false, resolution_declared=false, chained=false;
    while (!input.empty()) {
        const auto start=input.find_first_not_of(" \r\n\t");
        if(start==input.npos)break;
        input.remove_prefix(start);
        if(input.substr(0,2)=="I#")input.remove_prefix(2);
        else if(!chained)return {};
        if(input.size()<4 || (input[1]!=' ' && input[1]!='>'))return {};
        chained=input[1]=='>';
        const char id=input[0];
        const auto end=input.find(':',2);
        if(end==input.npos || end>45)return {};
        auto fields=input.substr(2,end-2);
        if(fields.empty() || fields.back()==',')return {};
        std::array<unsigned,5> values{};
        std::size_t count=0;
        while(!fields.empty()) {
            if(count==values.size())return {};
            const auto comma=fields.find(',');
            const auto field=fields.substr(0,comma);
            const auto parsed=std::from_chars(field.data(),field.data()+field.size(),values[count]);
            if(parsed.ec!=std::errc{} || parsed.ptr!=field.data()+field.size())return {};
            ++count;
            fields=comma==fields.npos?std::string_view{}:fields.substr(comma+1);
        }
        const auto within=[&](std::initializer_list<unsigned> bounds) {
            return count==bounds.size() && std::equal(bounds.begin(),bounds.end(),values.begin(),
                [](unsigned bound,unsigned value){return value<bound;});
        };
        const auto height=result.mode().art_height();
        bool emit=true;
        switch(id) {
        case 'I': case 'g': case 's':
            if(!within({1}) || !result.commands.empty())return {};
            emit=false;
            break;
        case 'R':
            if(resolution_declared || !result.commands.empty() || !within({4}) || !values[0])return {};
            result.mode_index=values[0]-1;
            resolution_declared=true;
            emit=false;
            break;
        case 'S': if(!within({16,64}))return {};break;
        case 'A': case 'M': if(!within({2}) || values[0]!=1)return {};break;
        case 'C': if(!within({4,16}))return {};break;
        case 'B': if(!within({640,height,640,height,1}))return {};drawing=true;break;
        case 'L': if(!within({640,height,640,height}))return {};drawing=true;break;
        case 'P': if(!within({640,height}))return {};drawing=true;break;
        case 'n':
            if(!within({1,2001,251,2}) || values[1]<220 || values[2]<30 ||
                values[3]!=1 || !result.sound.empty())return {};
            result.sound="I#n "+std::string(input.substr(2,end-1));
            emit=false;
            break;
        default:return {};
        }
        if(emit) {
            result.commands+="I#";
            result.commands+=id;
            result.commands+=' ';
            result.commands.append(input.substr(2,end-1));
        }
        input.remove_prefix(end+1);
    }
    if(!drawing || chained)return {};
    return result;
}
} // namespace sfx::apps::runtime
