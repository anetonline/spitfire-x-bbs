#pragma once

#include "big_artwork.hpp"
#include "sfx/application/bulletin_image.hpp"
#include "sfx/application/display.hpp"
#include "sfx/application/terminal_stream.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <deque>
#include <set>

namespace sfx::apps::runtime {
// Art occupies pixels 0–159 in either ST color mode. SFX draws rows 21–24.
inline constexpr unsigned igs_art_height=160;

struct IgsArtwork {
    std::string commands;
    unsigned width{640};
};

inline std::optional<unsigned> igs_number(std::string_view text) {
    unsigned value{};
    const auto end=text.data()+text.size();
    if (text.empty())return {};
    const auto parsed=std::from_chars(text.data(),end,value);
    if (parsed.ec!=std::errc{} || parsed.ptr!=end)return {};
    return value;
}

inline std::optional<IgsArtwork> igs_visual_commands(std::string_view art) {
    IgsArtwork result;
    unsigned pens=4;
    unsigned glyph_width=8, glyph_top=6, glyph_bottom=1;
    bool drawing=false, resolution_declared=false;
    while (!art.empty()) {
        const auto start=art.find_first_not_of(" \r\n\t");
        if (start==art.npos)break;
        art.remove_prefix(start);
        if (art.size()<5 || art.compare(0,2,"G#")!=0 || art[3]!=' ')return {};
        const char id=art[2];
        const char separator=id=='W'?'@':':';
        const auto last=art.find(separator,4);
        if (last==art.npos || last>208)return {};
        auto fields=art.substr(4,last-4);
        const auto take=[&]() -> std::optional<unsigned> {
            const auto comma=fields.find(',');
            const auto value=igs_number(fields.substr(0,comma));
            fields=comma==fields.npos?std::string_view{}:fields.substr(comma+1);
            return value;
        };
        if (id=='W') {
            const auto x=take(),y=take();
            if (!x || !y || fields.empty() || fields.size()>79 ||
                *x>=result.width || fields.size()*glyph_width>result.width-*x ||
                *y<glyph_top || *y>=igs_art_height-glyph_bottom ||
                !std::all_of(fields.begin(),fields.end(),[](unsigned char c){return c>=32 && c<127;}))return {};
            drawing=true;
        } else {
            if (fields.empty() || fields.back()==',')return {};
            std::vector<unsigned> values;
            while (!fields.empty()) {
                const auto value=take();if (!value || *value>65535 || values.size()==24)return {};
                values.push_back(*value);
            }
            const auto within=[&](std::initializer_list<unsigned> exclusive) {
                if (values.size()!=exclusive.size())return false;
                return std::equal(values.begin(),values.end(),exclusive.begin(),
                    [](unsigned value,unsigned maximum){return value<maximum;});
            };
            switch (id) {
            case 'R':
                if (resolution_declared || !result.commands.empty() || !within({2,4}))return {};
                resolution_declared=true;
                if (values[0]==0) {result.width=320;pens=16;}
                // The host owns the screen mode and initial palette.
                art.remove_prefix(last+1); continue;
            case 'S': if (!within({pens,8,8,8}))return {}; break;
            case 'A': if (!within({5,25,2}))return {}; break;
            case 'C': if (!within({4,pens}))return {}; break;
            case 'M': if (!within({5}) || !values[0])return {}; break;
            case 'E':
                if (!within({1,11,1}) || values[1]<8)return {};
                glyph_width=values[1]==8?6:8;
                glyph_top=values[1]==8?4:values[1]==9?6:13;
                glyph_bottom=values[1]==10?2:1;
                break;
            case 'L': case 'Z':
                if (!within({result.width,igs_art_height,result.width,igs_art_height}))return {};
                drawing=true;break;
            case 'D':
                if (!within({result.width,igs_art_height}))return {};
                drawing=true;break;
            default:return {};
            }
        }
        result.commands.append(art.substr(0,last+1));
        art.remove_prefix(last+1);
    }
    return drawing?std::optional{std::move(result)}:std::nullopt;
}

class IgsRuntimeStream final : public application::IInteractiveSessionByteStream {
    enum class ScreenChange { none, igs, big, apc };
    using Outcome=application::InteractiveStreamOutcome;
    using Read=application::InteractiveStreamReadResult;
    using Write=application::InteractiveStreamWriteResult;
public:
    explicit IgsRuntimeStream(IInteractiveSessionByteStream& wire):wire_(wire) {}
    void choose(bool value) noexcept {
        requested_=value;big_requested_=false;rejected_=false;
        apc_selected_=false;apc_supported_=false;
        refused_320_=refused_640_=false;
    }
    void choose_big() noexcept {
        choose(false);
        big_requested_=true;
        big_refused_.fill(false);
    }
    void choose_apc(bool supported) noexcept {
        choose_big();
        apc_selected_=true;
        apc_supported_=supported;
    }
    bool apc_selected() const noexcept {return apc_selected_;}
    bool apc_preferred() const noexcept {return apc_supported_;}
    bool preferred() const noexcept {return requested_ && !rejected_;}
    bool big_selected() const noexcept {return big_requested_;}
    bool big_preferred() const noexcept {return big_selected() && !rejected_;}
    bool artwork_preferred() const noexcept {return preferred() || big_preferred() || apc_preferred();}
    bool active() const noexcept {return active_;}
    bool artwork_active() const noexcept {return active_ || big_enabled_ || apc_active_;}
    Outcome poll_output() override {return wire_.poll_output();}
    Read read_some(std::size_t n) override {return filtered(n,[&]{return wire_.read_some(n);});}
    Read read_ready(std::size_t n) override {return filtered(n,[&]{return wire_.read_ready(n);});}
    Read read_escape_tail(std::size_t n) override {return filtered(n,[&]{return wire_.read_escape_tail(n);});}
    Write write_some(std::string_view bytes) override {
        if (artwork_active() && bytes=="\a")return {Outcome::completed,bytes.size()};
        if (!restore())return {Outcome::failed,0};
        return wire_.write_some(bytes);
    }
    bool echo(std::string_view text) {return send(text);}

    std::optional<bool> screen(const IgsArtwork& art,const std::vector<std::string>& footer,
        std::string_view filename,std::optional<unsigned> sound,bool direct=false) {
        if (!direct && !artwork_preferred())return {};
        auto& refused=art.width==320?refused_320_:refused_640_;
        if (refused)return {};
        const std::size_t columns=art.width/8-1;
        std::vector<std::string> lines;
        for (std::string_view remaining:footer) {
            while (remaining.size()>columns) {
                auto end=remaining.rfind(' ',columns);
                if (end==0 || end==remaining.npos)end=columns;
                lines.emplace_back(remaining.substr(0,end));
                remaining.remove_prefix(end);
                const auto next=remaining.find_first_not_of(' ');
                remaining.remove_prefix(next==remaining.npos?remaining.size():next);
            }
            lines.emplace_back(remaining);
            if(lines.size()>4)return {};
        }
        if ((apc_active_ || big_enabled_ || (active_ && active_width_!=art.width)) && !restore())return false;
        if (!active_ && !enter(art.width)) {
            refused=true;
            return restore()?std::nullopt:std::optional{false};
        }
        const bool new_art=shown_art_!=art.commands || shown_name_!=filename;
        std::string out;
        if (new_art) {
            // Clear the available console with the artwork's background palette slot.
            // SyncTERM reserves its status row when enabled.
            out="G#I 3:\x1b" "c2\x1b" "E\x1b" "fG#M 1:G#A 1,1,0:G#C 2,3:G#Z 0,0,";
            out+=std::to_string(art.width-1)+",191:";
            out.append(art.commands);
        }
        for (unsigned clear=20;clear<24;++clear) {
            out+="\x1bY";out+=static_cast<char>(32+clear);out+=' ';
            out+="\x1b" "b0\x1b" "c2\x1bK";
        }
        unsigned row=24-static_cast<unsigned>(lines.size());
        for (const auto& line:lines) {
            out+="\x1bY";out+=static_cast<char>(32+row++);out+=' ';
            out+="\x1b" "b0\x1b" "c2";
            for (const unsigned char c:line)out+=c>=32 && c<127?static_cast<char>(c):'?';
        }
        if (sound && played_.size()<256 && played_.emplace(filename).second)
            out+="G#b "+std::to_string(*sound)+":";
        if (!send(out))return false;
        shown_name_=filename;shown_art_=art.commands;
        return true;
    }

    std::optional<bool> screen(const BigArtwork& art,const std::vector<std::string>& footer,
        std::string_view filename,bool allow_sound=false,bool direct=false) {
        if((!direct && !big_preferred()) || big_refused_[art.mode_index] || footer.size()>big_footer_rows)return {};
        if((apc_active_ || active_ || (big_enabled_ && big_mode_!=art.mode_index)) && !restore())return false;
        if(!big_enabled_ && !enter_big(art.mode_index)) {
            big_refused_[art.mode_index]=true;
            return restore()?std::nullopt:std::optional{false};
        }

        const bool new_art=shown_art_!=art.commands || shown_name_!=filename;
        std::string out;
        if(new_art) {
            // BIG's full reset selects its default 640x350 raster.
            out="\x1b[?25lI#g 0:I#s 0:I#M 1:I#A 1:I#C 0,15:I#C 2,15:";
            out.append(art.commands);
        }
        const auto footer_top=art.mode().usable_rows()-big_footer_rows+1;
        const auto first_line=art.mode().usable_rows()+1-static_cast<unsigned>(footer.size());
        for(auto row=footer_top;row<=art.mode().usable_rows();++row) {
            out+="\x1b["+std::to_string(row)+";1H\x1b[0;37;40m\x1b[2K";
            if(row<first_line)continue;
            for(const unsigned char c:std::string_view(footer[row-first_line]).substr(0,79))
                out+=c>=32 && c!=127?static_cast<char>(c):'?';
        }
        if(!footer.empty())out+="\x1b[?25h";
        if(allow_sound && !art.sound.empty() && played_.size()<256 && played_.emplace(filename).second)
            out+=art.sound;
        if(!send(out))return false;
        shown_name_=filename;shown_art_=art.commands;
        return true;
    }

    std::optional<bool> screen_apc(std::string_view bytes,const std::vector<std::string>& footer,
        std::string_view filename,bool direct=false) {
        if ((!direct && !apc_preferred()) || !application::valid_jxl_display(bytes) ||
            footer.size()>application::apc_footer_rows)return {};
        if ((active_ || big_enabled_) && !restore())return false;
        if (!apc_active_ && !enter_apc()) {
            apc_supported_=false;
            return restore()?std::nullopt:std::optional{false};
        }
        const bool new_art=std::string_view(shown_art_)!=bytes || std::string_view(shown_name_)!=filename;
        std::string output;
        if (new_art) {
            output="\x1b[?25l\x1b[0m\x1b[2J\x1b[H";
            output+=application::jxl_display_transfer(bytes,false);
        }
        constexpr unsigned usable_rows=29;
        const auto first_line=usable_rows+1-static_cast<unsigned>(footer.size());
        for (unsigned row=usable_rows+1-application::apc_footer_rows;row<=usable_rows;++row) {
            output+="\x1b["+std::to_string(row)+";1H\x1b[0;37;40m\x1b[2K";
            if (row<first_line)continue;
            for (const unsigned char c:std::string_view(footer[row-first_line]).substr(0,79))
                output+=c>=32 && c!=127?static_cast<char>(c):'?';
        }
        if (!footer.empty())output+="\x1b[?25h";
        if (!send(output))return false;
        shown_name_=filename;
        shown_art_=bytes;
        return true;
    }

    bool restore() {
        if (screen_change_==ScreenChange::none)return true;
        if(big_enabled_) {
            if(!send("\x1b[?25h") || !apc('_',"SyncTERM:G;6;0"))return false;
            const auto reply=receive("SyncTERM:Graphics;Result;");
            if(!reply || *reply!="0;1")return false;
            big_enabled_=false;
        }
        if(active_ && !send("G#b 21:"))return false;
        active_=false;
        if (apc_active_ && !send("\x1b[?25h"))return false;
        apc_active_=false;
        shown_name_.clear();shown_art_.clear();
        for (const char framing:{';','_'}) {
            // BIG keeps ANSI emulation even while its graphics engine is enabled.
            if(framing==';' && screen_change_!=ScreenChange::igs)continue;
            if (!apc(framing,restore_command_))break;
            if (const auto reply=receive("SyncTERM:ScreenMode;Result;"); reply && *reply=="0;1") {
                screen_change_=ScreenChange::none;return true;
            }
        }
        return false;
    }
private:
    bool send(std::string_view bytes) {
        while (!bytes.empty()) {
            const auto result=wire_.write_some(bytes);
            if (result.outcome!=Outcome::completed || !result.bytes_written || result.bytes_written>bytes.size())return false;
            bytes.remove_prefix(result.bytes_written);
        }
        return true;
    }
    bool apc(char framing,std::string_view command) {
        std::string bytes(1,'\x1b');bytes+=framing;bytes+=command;bytes+="\x1b\\";
        return send(bytes);
    }
    void queue(std::string_view data) {
        const auto available=1024U-keys_.size();
        for (const unsigned char value:data.substr(0,available))keys_.push_back(value);
    }
    void parse(std::uint8_t value) {
        const char ch=static_cast<char>(value);
        if (frame_.empty()) {
            if (ch=='\x1b')frame_=ch;
            else if(keys_.size()<1024)keys_.push_back(value);
            return;
        }
        frame_+=ch;
        if (frame_.size()==2) {
            if (ch=='_' || ch==';' || ch=='[')return;
        } else if (frame_[1]=='[') {
            if (ch<'@' || ch>'~') {
                if (frame_.size()<40)return;
            } else if (ch=='t' && (frame_.compare(0,4,"\x1b[4;")==0 || frame_.compare(0,4,"\x1b[6;")==0)) {
                if (replies_.size()<16)replies_.push_back(frame_.substr(2,frame_.size()-3));
                frame_.clear();return;
            }
        } else {
            if (frame_.compare(frame_.size()-2,2,"\x1b\\")==0) {
                const auto body=std::string_view(frame_).substr(2,frame_.size()-4);
                if(body.compare(0,18,"SyncTERM:Graphics;")==0 || body.compare(0,27,"SyncTERM:ScreenMode;Result;")==0) {
                    if(replies_.size()<16)replies_.emplace_back(body);
                    frame_.clear();return;
                }
            } else if(frame_.size()<192)return;
        }
        queue(frame_);frame_.clear();
    }
    template<class ReadWire>
    Read filtered(std::size_t n,ReadWire wire) {
        if(keys_.empty() && frame_.empty())return wire();
        if (keys_.empty()) {
            auto input=wire();
            if (input.outcome==Outcome::timed_out && frame_=="\x1b") {
                queue(frame_);frame_.clear();
            } else if(input.outcome!=Outcome::completed)return input;
            else for (auto byte:input.bytes)parse(byte);
        }
        std::vector<std::uint8_t> data;
        while (!keys_.empty() && data.size()<n) {
            data.push_back(keys_.front());keys_.pop_front();
        }
        return {data.empty()?Outcome::timed_out:Outcome::completed,std::move(data)};
    }
    std::optional<std::string> receive(std::string_view prefix) {
        const auto limit=std::chrono::steady_clock::now()+std::chrono::milliseconds(650);
        do {
            for (auto it=replies_.begin();it!=replies_.end();++it) {
                if(it->compare(0,prefix.size(),prefix)!=0)continue;
                auto value=it->substr(prefix.size());replies_.erase(it);return value;
            }
            const auto got=wire_.read_some(512);
            if(got.outcome!=Outcome::completed && got.outcome!=Outcome::timed_out)return {};
            for (auto byte:got.bytes)parse(byte);
        } while(std::chrono::steady_clock::now()<limit);
        return {};
    }
    std::optional<std::string> available_graphics() {
        if(!apc('_',"SyncTERM:Q;Graphics"))return {};
        auto available=receive("SyncTERM:Graphics;");
        if(!available || (*available!="0" && available->compare(0,2,"0;")!=0))return {};
        return available;
    }
    bool remember_ansi_layout() {
        if (!send("\x1b[14t\x1b[16t"))return false;
        const auto plane=receive("4;"),cell=receive("6;");
        if (!plane || !cell)return false;
        const auto pair=[](std::string_view data){
            const auto split=data.find(';');
            return split==data.npos ? std::pair<std::optional<unsigned>,std::optional<unsigned>>{} :
                std::pair{igs_number(data.substr(0,split)),igs_number(data.substr(split+1))};
        };
        const auto [height,width]=pair(*plane);
        const auto [cell_height,cell_width]=pair(*cell);
        if (!height || !width || !cell_height || !cell_width || *height<160 || *height>1600 ||
            *width<320 || *width>2400 || *cell_height<8 || *cell_height>32 ||
            (*cell_width!=8 && *cell_width!=9))return false;
        restore_command_="SyncTERM:ScreenMode;"+std::to_string(*cell_width==9?1:0)+";"+
            std::to_string(*width)+";"+std::to_string(*height)+";"+std::to_string(*cell_height);
        return true;
    }
    bool prepare_screen_change() {
        replies_.clear();
        // Both engines need the same ANSI handshake and geometry for restoration.
        rejected_=!available_graphics() || !remember_ansi_layout();
        return !rejected_;
    }
    bool enter(unsigned art_width) {
        if(!prepare_screen_change())return false;
        screen_change_=ScreenChange::igs;
        if (!apc('_',art_width==320?"SyncTERM:ScreenMode;20":"SyncTERM:ScreenMode;21"))return false;
        const auto mode=receive("SyncTERM:ScreenMode;Result;");
        if (mode && *mode=="0;0"){
            screen_change_=ScreenChange::none;
            return false;
        }
        if (!mode || *mode!="0;1" || !apc(';',"SyncTERM:G;5;1"))return false;
        const auto graphics=receive("SyncTERM:Graphics;Result;");
        if (!graphics || *graphics!="5;1")return false;
        active_=true;active_width_=art_width;return true;
    }
    bool enter_apc() {
        replies_.clear();
        if (!remember_ansi_layout())return false;
        screen_change_=ScreenChange::apc;
        if (!apc('_',"SyncTERM:ScreenMode;0;640;480;16"))return false;
        const auto switched=receive("SyncTERM:ScreenMode;Result;");
        if (switched && *switched=="0;0")screen_change_=ScreenChange::none;
        apc_active_=switched && *switched=="0;1";
        return apc_active_;
    }
    bool enter_big(unsigned index) {
        if(!prepare_screen_change())return false;
        const auto& mode=big_modes[index];
        screen_change_=ScreenChange::big;
        const auto target="SyncTERM:ScreenMode;0;640;"+std::to_string(mode.height)+";"+
            std::to_string(mode.cell_height);
        if(!apc('_',target))return false;
        const auto switched=receive("SyncTERM:ScreenMode;Result;");
        if(switched && *switched=="0;0")screen_change_=ScreenChange::none;
        if(!switched || *switched!="0;1")return false;
        const auto graphics=available_graphics();
        if(!graphics || (*graphics+";").find(";6;")==std::string::npos)return false;
        big_enabled_=true;
        if(!apc('_',"SyncTERM:G;6;1"))return false;
        const auto enabled=receive("SyncTERM:Graphics;Result;");
        if(!enabled || *enabled!="6;1") {
            if(enabled && *enabled=="0;0")big_enabled_=false;
            return false;
        }
        big_mode_=index;return true;
    }
    IInteractiveSessionByteStream& wire_;
    std::deque<std::uint8_t> keys_;
    std::deque<std::string> replies_;
    std::string frame_, restore_command_, shown_name_, shown_art_;
    std::set<std::string,std::less<>> played_;
    unsigned active_width_{};
    unsigned big_mode_{};
    std::array<bool,3> big_refused_{};
    ScreenChange screen_change_{ScreenChange::none};
    bool big_requested_{}, big_enabled_{};
    bool apc_selected_{}, apc_supported_{}, apc_active_{};
    bool requested_{}, rejected_{}, active_{}, refused_320_{}, refused_640_{};
};
} // namespace sfx::apps::runtime
