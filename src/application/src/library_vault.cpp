#include "sfx/application/menu_session.hpp"
#include "sfx/application/file_presentation.hpp"
#include <algorithm>
#include "sfx/application/qwk.hpp"
#include <filesystem>
#include <set>

namespace sfx::application {
namespace {
namespace fs = std::filesystem;
using Entry = VaultDirectoryEntry;
using Route = std::vector<fs::path>;

std::string lower_ascii(std::string value) {
    for (char& c : value) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
    return value;
}
std::string extension(const fs::path& name) { return lower_ascii(name.extension().u8string()); }
bool jpeg_extension(std::string_view ext) { return ext == ".jpg" || ext == ".jpeg"; }

void prefer_jpeg_originals(std::vector<Entry>& entries) {
    std::set<std::string> originals;
    for (const auto& entry : entries) {
        if (!entry.directory && jpeg_extension(extension(entry.name)))
            originals.insert(lower_ascii(entry.name.stem().u8string()));
    }
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const Entry& entry) {
        return !entry.directory && extension(entry.name) == ".jxl" &&
            originals.count(lower_ascii(entry.name.stem().u8string())) != 0;
    }), entries.end());
}

bool eligible(const fs::path& name) {
    const auto ext = extension(name);
    return ext == ".ans" || ext == ".asc" || ext == ".txt" || ext == ".msg" || ext == ".ig" ||
        ext == ".big" || ext == ".jxl" || ext == ".png" || jpeg_extension(ext);
}
} // namespace

bool IVaultDirectory::safe_leaf(const fs::path& name) {
    const auto s = name.u8string();
    return !s.empty() && s.front() != '.' && s.find_first_of("\\/:") == s.npos &&
        std::none_of(s.begin(),s.end(),[](unsigned char c){return c < 32 || c == 127;});
}
void IVaultDirectory::add_entry(std::vector<VaultDirectoryEntry>& entries, const fs::path& name, bool directory) {
    if (safe_leaf(name) && (directory || eligible(name)))
        entries.push_back({name,file_terminal_text(name.u8string(),255),directory});
}

namespace {
using Rows=std::vector<std::string>;
struct Screen {
    const MenuSessionPorts& p;
    bool ansi;
    size_t width,height;
    Rows previous;
    bool draw(const Rows& rows,bool force=false) {
        if(!force && rows==previous) return true;
        std::string out;
        if(!ansi) {
            out="\r\n";
            for(const auto& row:rows) if(!row.empty()) out+=row+"\r\n";
        } else {
            if(force || previous.empty()) out="\x1b[0m\x1b[2J";
            for(size_t i=0;i<rows.size();++i) {
                if(!force && i<previous.size() && rows[i]==previous[i]) continue;
                out+="\x1b["+std::to_string(i+1)+";1H\x1b[0m\x1b[K"+rows[i];
            }
            // Leave the last row free for native menu input echo and CR/LF.
            const size_t prompt_column = std::min(width,rows[height-2].size()+1);
            out+="\x1b["+std::to_string(height-1)+";"+std::to_string(prompt_column)+"H\x1b[K\x1b[0m";
        }
        previous=rows;
        return p.write(out);
    }
};
void draw_folder_heading(Rows& rows,bool ansi) {
    const std::string label=" SFX Library Vault ";
    const size_t inner_width=label.size()+10; // Eight chevrons and two margins.
    if(ansi) {
        const auto dark=menu_text_sgr(8),gray=menu_text_sgr(7),white=menu_text_sgr(15);
        const std::string rule(inner_width,'\xcd');
        rows[0]=dark+"\xd5"+rule+"\xb8\x1b[0m";
        rows[1]=dark+"\xb3 >"+gray+">>"+white+">"+gray+label+
            white+"<"+gray+"<<"+dark+"< \xb3\x1b[0m";
        rows[2]=dark+"\xd4"+rule+"\xbe\x1b[0m";
    } else {
        rows[0]="+"+std::string(inner_width,'=')+"+";
        rows[1]="| >>>>"+label+"<<<< |";
        rows[2]=rows[0];
    }
    // The compact ASCII renderer skips empty strings. Keep the intended blank line.
    rows[3]=" ";
}
using Key=MenuInputKind;
bool quit(MenuInput k){ return k.kind==Key::command && k.value=='Q'; }
bool back(MenuInput k){ return k.kind==Key::back || (k.kind==Key::command && k.value=='B'); }
void navigate(MenuInput k,size_t& position,size_t last,size_t page) {
    if(k.kind==Key::up && position) --position;
    if(k.kind==Key::down && position<last) ++position;
    if(k.kind==Key::page_up || (k.kind==Key::command && k.value=='P')) position-=std::min(position,page);
    if(k.kind==Key::page_down || (k.kind==Key::command && k.value=='N')) position=std::min(last,position+page);
}
Rows text_lines(std::string_view source,size_t width,bool utf8) {
    Rows lines;
    if(source.substr(0,3)=="\xef\xbb\xbf"){source.remove_prefix(3);utf8=true;}
    while(!source.empty()){
        auto end=source.find_first_of("\r\n");
        auto raw=source.substr(0,end);
        std::string line;
        for(unsigned char c:raw){
            if(c=='\t') line.append(8-line.size()%8,' ');
            else if(c>=32 && c!=127) line+=static_cast<char>(c);
        }
        if(utf8){
            // Legacy zines use CP437; UTF-8 text is converted only if decodable.
            if(auto encoded=qwk_utf8_to_cp437(line)) line=std::move(*encoded);
        }
        if(line.empty()) lines.emplace_back();
        for(size_t at=0;at<line.size();at+=width) lines.push_back(line.substr(at,width));
        if(end==source.npos) break;
        source.remove_prefix(end+(source.substr(end,2)=="\r\n"?2:1));
    }
    return lines;
}
enum class ViewExit { folder, vault_menu, previous, next, disconnected };

struct FileNavigation {
    bool previous;
    bool next;

    std::optional<ViewExit> command(MenuInput key) const {
        if (previous && key.kind == Key::left) return ViewExit::previous;
        if (next && key.kind == Key::right) return ViewExit::next;
        if (key.kind == Key::activate) return key.value == 'Q' ? ViewExit::vault_menu : ViewExit::folder;
        return {};
    }

    std::string footer(std::size_t width) const {
        std::string text;
        const bool compact = width < 60;
        if (previous) text += compact ? "<-  " : "[Left] Previous  ";
        if (next) text += compact ? "->  " : "[Right] Next  ";
        return text + "[B] Back  [Q] Vault Main Menu";
    }
};

ViewExit view_art(Screen& screen, const TerminalDisplayProgram* program, std::string_view notice,
                  FileNavigation navigation) {
    const auto& ports = screen.p;
    auto decoder = MenuInputDecoder::for_activation_keys('B','Q');
    if (!ports.write(screen.ansi ? "\x1b[0m\x1b[2J\x1b[H" : "\r\n")) return ViewExit::disconnected;
    if (program && ports.vault_display) {
        std::optional<ViewExit> interrupted;
        TerminalDisplayPresentationRequest request{"vault.art",program,{}};
        request.stop_on_input = [&](std::uint8_t byte) {
            interrupted = navigation.command(decoder.feed(byte));
            return interrupted.has_value();
        };
        const auto outcome = ports.vault_display(request);
        if (outcome == TerminalOutcome::cancelled && interrupted) return *interrupted;
        if (outcome != TerminalOutcome::completed) return ViewExit::disconnected;
    } else if (!ports.write(notice)) return ViewExit::disconnected;

    const auto footer = navigation.footer(screen.width);
    const auto hint = [&] {
        const auto position = screen.ansi ? "\x1b["+std::to_string(screen.height)+";1H\x1b[0m\x1b[K" : "\r\n";
        return ports.write(position + footer);
    };
    if (!hint()) return ViewExit::disconnected;
    for (;;) {
        const auto key = ports.read(decoder,hint);
        if (!key) return ViewExit::disconnected;
        if (const auto action = navigation.command(*key)) return *action;
    }
}

std::optional<ViewExit> view_graphics(Screen& screen,std::string_view file,std::string_view bytes,
        FileNavigation navigation,std::size_t width,
        const std::function<std::optional<bool>(std::string_view,std::string_view,std::string_view)>& show) {
    if(!screen.ansi || !show)return {};
    const auto footer=navigation.footer(width);
    const auto shown=show(file,bytes,footer);
    if(!shown)return {};
    if(!*shown)return ViewExit::disconnected;
    auto decoder=MenuInputDecoder::for_activation_keys('B','Q');
    const auto redraw=[&]{return show(file,bytes,footer).value_or(false);};
    for(;;) {
        const auto key=screen.p.read(decoder,redraw);
        if(!key)return ViewExit::disconnected;
        if(const auto action=navigation.command(*key))return *action;
    }
}

ViewExit view(Screen& s,const Entry& entry,std::string bytes,FileNavigation navigation) {
    const auto ext=extension(entry.name);
    if(ext==".ig")return view_art(s,nullptr,"IGS artwork is unavailable on this connection.",navigation);
    if(ext==".big")return view_art(s,nullptr,"BIG artwork is unavailable on this connection.",navigation);
    if (ext == ".jxl" || jpeg_extension(ext)) {
        if (ext == ".jxl" && !valid_jxl_display(bytes))
            return view_art(s,nullptr,"This JPEG XL file could not be displayed.",navigation);
        if (!s.ansi || !s.p.vault_supports_jxl || !s.p.vault_supports_jxl())
            return view_art(s,nullptr,"This terminal does not report JPEG XL support.",navigation);
        if (jpeg_extension(ext)) {
            const auto program = fit_jpeg_for_jxl(bytes,static_cast<unsigned>(s.width+1),
                static_cast<unsigned>(s.height),s.p.jxl_cache_directory,s.p.jxl_configuration);
            return view_art(s,program ? &*program : nullptr,"This JPEG file could not be displayed.",navigation);
        }
        auto program = jxl_still_program(std::move(bytes));
        return view_art(s,&program,{},navigation);
    }
    if (ext == ".ans" || ext == ".msg") {
        const auto program = render_library_art(bytes,ext==".msg",s.ansi?GraphicsMode::ansi:GraphicsMode::ascii,static_cast<unsigned>(s.width+1));
        const auto message = !s.ansi && ext==".ans" ? "Enable ANSI graphics to view this artwork." : "This artwork could not be displayed.";
        return view_art(s,program ? &*program : nullptr,message,navigation);
    }
    auto content=text_lines(bytes,s.width,ext==".txt");
    const size_t page=s.height-4;
    const size_t last=content.size()>page?content.size()-page:0;
    auto decoder=MenuInputDecoder::for_activation_keys('B','Q');
    decoder.enable_page_keys();
    std::string footer=navigation.footer(s.width);
    const std::string scroll_hint="Up/Down  PgUp/PgDn";
    const bool separate_hint=last && scroll_hint.size()+2+footer.size()>s.width;
    if(last && !separate_hint) footer=scroll_hint+"  "+footer;
    size_t top=0;
    s.previous.clear();
    for(;;) {
        Rows rows(s.height);
        rows[0]=entry.label.substr(0,s.width);
        for(size_t i=0;i<page && top+i<content.size();++i) rows[2+i]=content[top+i];
        if(separate_hint) rows[1]=scroll_hint;
        rows[s.height-2]=footer;
        if(!s.draw(rows))return ViewExit::disconnected;
        auto key=s.p.read(decoder,[&]{return s.draw(rows,true);});
        if(!key)return ViewExit::disconnected;
        if(const auto action=navigation.command(*key))return *action;
        if(key->kind==Key::back)return ViewExit::folder;
        navigate(*key,top,last,page);
    }
}
} // namespace

bool run_library_vault(const MenuSessionPorts& ports,const MenuSessionSnapshot& state) {
    Screen screen{ports,state.graphics==GraphicsMode::ansi,std::clamp(state.columns,40U,200U)-1U,
        std::clamp(state.rows,10U,100U),{}};
    const size_t footer_row=screen.height-3;
    const size_t first_entry_row=std::min<size_t>(6,footer_row-2);
    const size_t page=footer_row-first_entry_row;
    Rows heading(screen.height);
    draw_folder_heading(heading,screen.ansi);
    if(first_entry_row>5)heading[5]=" ";
    Route route;
    std::vector<fs::path> selected(1);
    const auto vault_main=[&]{route.clear();selected.resize(1);};
    MenuInputDecoder decoder(true,true);
    decoder.enable_page_keys();
    decoder.set_numeric_digits(5);
    std::string notice;
    for(;;){
        auto dir = ports.open_vault_directory ? ports.open_vault_directory(route) : nullptr;
        auto entries = dir ? dir->list() : std::vector<Entry>{};
        const bool apc=screen.ansi && ports.vault_apc_selected && ports.vault_apc_selected();
        entries.erase(std::remove_if(entries.begin(),entries.end(),[&](const auto& entry){
            if(entry.directory)return false;
            const auto ext=extension(entry.name);
            return (ext==".ig" && !ports.vault_igs) ||
                (ext==".big" && !ports.vault_big) ||
                (ext==".png" && !apc && (!screen.ansi || !ports.vault_direct_graphics));
        }),entries.end());
        if(!apc)prefer_jpeg_originals(entries);
        std::sort(entries.begin(),entries.end(),[](const Entry& a,const Entry& b){
            if(a.directory!=b.directory)return a.directory;
            auto al=lower_ascii(a.label),bl=lower_ascii(b.label);
            return al==bl ? a.name<b.name : al<bl;
        });
        auto pos=std::find_if(entries.begin(),entries.end(),[&](const Entry& e){return e.name==selected.back();});
        size_t cursor=pos==entries.end()?0:static_cast<size_t>(pos-entries.begin());
        std::string crumb="Library Vault";
        for(const auto& leaf:route)crumb+=" / "+file_terminal_text(leaf.u8string(),255);
        if(crumb.size()>screen.width)crumb="..."+crumb.substr(crumb.size()-screen.width+3);
        heading[4]=std::move(crumb);
        const size_t number_width=std::to_string(entries.size()).size();
        screen.previous.clear();
        for(;;){
            Rows rows=heading;
            size_t first=cursor/page*page;
            if(entries.empty()) {
                const std::string message="This section of the Library is currently empty";
                rows[first_entry_row]=message.substr(0,screen.width);
                if(message.size()>screen.width) rows[first_entry_row+1]=message.substr(screen.width);
            }
            for(size_t i=first;i<std::min(entries.size(),first+page);++i){
                const auto number=std::to_string(i+1);
                std::string line=std::string(number_width-number.size(),' ')+number+". "+
                    entries[i].label+(entries[i].directory?"/":"");
                line.resize(std::min(line.size(),screen.width-2));
                const bool light=screen.ansi && state.lightbars_enabled && state.preferences.preferences.lightbar;
                if(i==cursor && light)line=menu_text_sgr(state.selected_foreground,state.selected_background)+"  "+line+"\x1b[0m";
                else line=(i==cursor?"> ":"  ")+line;
                rows[first_entry_row+i-first]=std::move(line);
            }
            std::string footer=route.empty()?"[Q] Quit the Vault":"[B] Back  [Q] Vault Main Menu";
            if(!entries.empty())footer=screen.width>=65 ? "Enter opens  # selects  PgUp/PgDn  "+footer : "Enter/#  "+footer;
            rows[footer_row]=footer.substr(0,screen.width);
            rows[screen.height-2]=notice.empty()?"Select: ":notice+"  Select: ";
            if(!screen.draw(rows))return false;
            auto key=ports.read(decoder,[&]{return screen.draw(rows,true);});
            if(!key)return false;
            notice.clear();
            if(quit(*key)){
                if(route.empty())return true;
                vault_main();decoder.completed_action();break;
            }
            if(back(*key)){
                if(route.empty())continue;
                route.pop_back();selected.pop_back();decoder.completed_action();break;
            }
            if(entries.empty())continue;
            if(key->kind==Key::number && key->value && key->value<=entries.size())cursor=key->value-1;
            else if(key->kind!=Key::redraw && key->kind!=Key::activate){
                navigate(*key,cursor,entries.size()-1,page);continue;
            }
            const auto& entry=entries[cursor];
            selected.back()=entry.name;
            if(entry.directory){
                route.push_back(entry.name);selected.emplace_back();
            }else{
                auto current = entries.begin() + cursor;
                while (true) {
                    selected.back() = current->name;
                    const auto ext = extension(current->name);
                    auto limit = kMaximumTrustedDisplaySourceBytes;
                    if (ext == ".jxl") limit = maximum_jxl_source_bytes;
                    if (jpeg_extension(ext)) limit = maximum_jpeg_source_bytes;
                    // Folders sort before all files, so adjacent files are direct neighbors.
                    const FileNavigation navigation{current!=entries.begin() && !(current-1)->directory,
                                                    current+1!=entries.end()};
                    std::optional<ViewExit> result;
                    if (screen.ansi && ports.vault_direct_graphics &&
                        (ext==".ig" || ext==".big" || ext==".png" || ext==".jxl")) {
                        const auto artwork_limit=ext==".ig"?32768U:ext==".big"?65536U:
                            ext==".png"?maximum_apc_png_bytes:maximum_jxl_source_bytes;
                        if (const auto bytes=dir->read(current->name,artwork_limit))
                            result=view_graphics(screen,current->name.u8string(),*bytes,navigation,
                                ext==".ig"?39U:79U,ports.vault_direct_graphics);
                    }
                    const auto companion_name = [&](const char* suffix) {
                        auto preferred = current->name;
                        preferred.replace_extension(suffix);
                        const auto stem = current->name.stem().u8string();
                        const auto match = std::find_if(entries.begin(), entries.end(), [&](const Entry& entry) {
                            if(entry.directory || extension(entry.name)!=suffix)return false;
                            const auto candidate=entry.name.stem().u8string();
                            return apc?lower_ascii(candidate)==lower_ascii(stem):candidate==stem;
                        });
                        if (match == entries.end()) return preferred;
                        const auto exact = std::find_if(entries.begin(), entries.end(), [&](const Entry& entry) {
                            return !entry.directory && entry.name == preferred;
                        });
                        return exact == entries.end() ? match->name : preferred;
                    };
                    const bool apc_companion=apc && (ext==".jxl" || ext==".png" || ext==".ans" ||
                        ext==".asc" || ext==".big" || ext==".ig" || jpeg_extension(ext));
                    const auto try_graphics=[&](const char* suffix,std::size_t artwork_limit,std::size_t width,
                        const auto& show) {
                        if(result || !show || (!apc_companion && ext!=".ans" && ext!=suffix))return;
                        const auto companion=ext==suffix?current->name:companion_name(suffix);
                        if(const auto bytes=dir->read(companion,artwork_limit))
                            result=view_graphics(screen,companion.u8string(),*bytes,navigation,width,show);
                    };
                    if(apc_companion) {
                        try_graphics(".jxl",maximum_jxl_source_bytes,79,ports.vault_apc);
                        try_graphics(".png",maximum_apc_png_bytes,79,ports.vault_apc);
                    }
                    try_graphics(".big",65536,79,ports.vault_big);
                    try_graphics(".ig",32768,39,ports.vault_igs);
                    if(!result) {
                        const bool graphic=ext==".ig" || ext==".big" || ext==".png" || (apc_companion && ext!=".ans");
                        auto fallback=*current;
                        if(graphic && screen.ansi)fallback.name=companion_name(".ans");
                        auto bytes=dir->read(fallback.name,limit);
                        if(!bytes && apc_companion && graphic) {
                            fallback.name=companion_name(".asc");
                            bytes=dir->read(fallback.name,kMaximumTrustedDisplaySourceBytes);
                            if(!bytes && jpeg_extension(ext)) {
                                fallback=*current;
                                bytes=dir->read(current->name,limit);
                            }
                        }
                        if(!bytes && graphic) {
                            if(apc_companion || ext==".png")
                                result=view_art(screen,nullptr,"This artwork is unavailable on this connection.",navigation);
                            else {fallback=*current;bytes=std::string{};}
                        }
                        if(!result) {
                            if(!bytes) {notice="File unavailable.";break;}
                            result=view(screen,fallback,std::move(*bytes),navigation);
                        }
                    }
                    const auto action=*result;
                    if (action == ViewExit::next) { ++current; continue; }
                    if (action == ViewExit::previous) { --current; continue; }
                    if (action == ViewExit::disconnected) return false;
                    if (action == ViewExit::vault_menu) vault_main();
                    break;
                }
            }
            decoder.completed_action();
            break;
        }
    }
}
} // namespace sfx::application
