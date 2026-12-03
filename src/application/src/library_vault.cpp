#include "sfx/application/menu_session.hpp"
#include "sfx/application/file_presentation.hpp"
#include <algorithm>
#include "sfx/application/qwk.hpp"
#include <cerrno>
#include <filesystem>
#include <memory>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace sfx::application {
namespace {
namespace fs = std::filesystem;
struct Entry { fs::path name; std::string label; bool directory; };
using Route = std::vector<fs::path>;

std::string lower_ascii(std::string value) {
    for (char& c : value) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
    return value;
}
std::string extension(const fs::path& name) { return lower_ascii(name.extension().u8string()); }
bool eligible(const fs::path& name) {
    const auto ext = extension(name);
    return ext == ".ans" || ext == ".asc" || ext == ".txt" || ext == ".msg";
}
bool safe_leaf(const fs::path& name) {
    const auto s = name.u8string();
    return !s.empty() && s.front() != '.' && s.find_first_of("\\/:") == s.npos &&
        std::none_of(s.begin(),s.end(),[](unsigned char c){return c < 32 || c == 127;});
}
void add_entry(std::vector<Entry>& entries, const fs::path& name, bool directory) {
    if (safe_leaf(name) && (directory || eligible(name)))
        entries.push_back({name,file_terminal_text(name.u8string(),255),directory});
}

// Keep directory handles open throughout each listing or read. A selected name
// is always reopened beneath the Vault, including after a sysop moves a file.
#ifdef _WIN32
struct Close { void operator()(void* h) const { CloseHandle(h); } };
using Handle = std::unique_ptr<void,Close>;
Handle open_normal(const fs::path& path, bool directory) {
    HANDLE h = CreateFileW(path.c_str(), directory ? FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES : GENERIC_READ,
        FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|
        (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0),nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    Handle file(h);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h,&info) || GetFileType(h) != FILE_TYPE_DISK ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory) return {};
    return file;
}
class Directory {
    fs::path path_;
    std::vector<Handle> held_;
public:
    bool open(const fs::path& root, const Route& route) {
        path_ = root.parent_path();
        held_.push_back(open_normal(path_,true));
        if (!held_.back()) return false;
        path_ /= root.filename();
        held_.push_back(open_normal(path_,true));
        for (const auto& part : route) {
            if (!held_.back() || !safe_leaf(part)) return false;
            path_ /= part;
            held_.push_back(open_normal(path_,true));
        }
        return bool(held_.back());
    }
    std::vector<Entry> list() const {
        std::vector<Entry> out;
        WIN32_FIND_DATAW info{};
        HANDLE scan = FindFirstFileW((path_/L"*").c_str(),&info);
        if (scan == INVALID_HANDLE_VALUE) return out;
        struct End { HANDLE h; ~End(){ FindClose(h); } } end{scan};
        do {
            if (!(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DEVICE|FILE_ATTRIBUTE_HIDDEN)))
                add_entry(out,info.cFileName,(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)!=0);
        } while (out.size() < 10000 && FindNextFileW(scan,&info));
        return out;
    }
    std::optional<std::string> read(const fs::path& name) const {
        auto file=open_normal(path_/name,false);
        LARGE_INTEGER size{};
        if (!file || !GetFileSizeEx(file.get(),&size) || size.QuadPart<0 ||
            size.QuadPart>static_cast<LONGLONG>(kMaximumTrustedDisplaySourceBytes)) return {};
        std::string data(static_cast<size_t>(size.QuadPart),'\0');
        DWORD count{};
        if (!ReadFile(file.get(),data.data(),static_cast<DWORD>(data.size()),&count,nullptr) || count!=data.size()) return {};
        return data;
    }
};
#else
class Directory {
    int fd_{-1};
public:
    ~Directory(){ if(fd_>=0) close(fd_); }
    bool open(const fs::path& root,const Route& route) {
        constexpr int flags=O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC;
        fd_=::open(root.parent_path().c_str(),flags);
        const auto descend=[&](const fs::path& leaf) {
            if(fd_<0 || !safe_leaf(leaf)) return false;
            const int child=openat(fd_,leaf.c_str(),flags);
            close(fd_);fd_=child;
            return fd_>=0;
        };
        return descend(root.filename()) && std::all_of(route.begin(),route.end(),descend);
    }
    std::vector<Entry> list() const {
        std::vector<Entry> out;
        int copy=dup(fd_);
        if(copy<0) return out;
        DIR* scan=fdopendir(copy);
        if(!scan){close(copy);return out;}
        struct End { DIR* d; ~End(){closedir(d);} } end{scan};
        while(out.size()<10000) {
            const auto* e=readdir(scan);
            if(!e) break;
            struct stat st{};
            if(fstatat(fd_,e->d_name,&st,AT_SYMLINK_NOFOLLOW)==0 && (S_ISREG(st.st_mode)||S_ISDIR(st.st_mode)))
                add_entry(out,e->d_name,S_ISDIR(st.st_mode));
        }
        return out;
    }
    std::optional<std::string> read(const fs::path& name) const {
        const int file=openat(fd_,name.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
        if(file<0) return {};
        struct End {int fd;~End(){close(fd);} } end{file};
        struct stat st{};
        if(fstat(file,&st)!=0 || !S_ISREG(st.st_mode) || st.st_size<0 ||
            static_cast<std::uint64_t>(st.st_size)>kMaximumTrustedDisplaySourceBytes) return {};
        std::string data(static_cast<size_t>(st.st_size),'\0');
        for(size_t at=0;at<data.size();) {
            const auto n=::read(file,data.data()+at,data.size()-at);
            if(n<0 && errno==EINTR) continue;
            if(n<=0) return {};
            at+=static_cast<size_t>(n);
        }
        return data;
    }
};
#endif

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
std::string title(const Screen& s){
    return s.ansi ? "\x1b[1;30m>>>>\x1b[0;37m SFX Library Vault \x1b[1;30m<<<<\x1b[0m" :
        ">>>> SFX Library Vault <<<<";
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
bool view(Screen& s,MenuInputDecoder& decoder,const Entry& entry,const std::string& bytes) {
    const auto ext=extension(entry.name);
    const bool art=ext==".ans" || ext==".msg";
    Rows content;
    if(art){
        auto program=render_library_art(bytes,ext==".msg",s.ansi?GraphicsMode::ansi:GraphicsMode::ascii,static_cast<unsigned>(s.width+1));
        if(program && s.p.vault_display){
            if(!s.p.write(s.ansi?"\x1b[0m\x1b[2J\x1b[H":"\r\n")) return false;
            const auto outcome=s.p.vault_display(*program);
            if(outcome==TerminalOutcome::cancelled) return true;
            if(outcome!=TerminalOutcome::completed) return false;
            const auto hint=[&](){return s.p.write(s.ansi ? "\x1b["+std::to_string(s.height)+";1H\x1b[0m\x1b[K[Q] Return to Library Vault" : "\r\n[Q] Return to Library Vault");};
            if(!hint()) return false;
            for(;;){auto key=s.p.read(decoder,hint);if(!key)return false;if(quit(*key)||back(*key))return true;}
        }
        content.push_back(!s.ansi && ext==".ans" ? "Enable ANSI graphics to view this artwork." : "This artwork could not be displayed.");
    }else content=text_lines(bytes,s.width,ext==".txt");
    const size_t page=s.height-4;
    const size_t last=content.size()>page?content.size()-page:0;
    size_t top=0;
    s.previous.clear();
    for(;;) {
        Rows rows(s.height);
        rows[0]=entry.label.substr(0,s.width);
        for(size_t i=0;i<page && top+i<content.size();++i) rows[2+i]=content[top+i];
        rows[s.height-2]="Up/Down  PgUp/PgDn  [P] Prev  [N] Next  [Q] Back";
        rows[s.height-2].resize(std::min(s.width,rows[s.height-2].size()));
        if(!s.draw(rows))return false;
        auto key=s.p.read(decoder,[&]{return s.draw(rows,true);});
        if(!key)return false;
        if(quit(*key)||back(*key))return true;
        navigate(*key,top,last,page);
        if(key->kind==Key::redraw)top=std::min(last,top+page);
    }
}
} // namespace

bool run_library_vault(const MenuSessionPorts& ports,const MenuSessionSnapshot& state) {
    Screen screen{ports,state.graphics==GraphicsMode::ansi,std::clamp(state.columns,40U,200U)-1U,
        std::clamp(state.rows,10U,100U),{}};
    const size_t page=screen.height-6;
    Route route;
    std::vector<fs::path> selected(1);
    MenuInputDecoder decoder(true,true);
    decoder.enable_page_keys();
    decoder.set_numeric_digits(5);
    std::string notice;
    for(;;){
        Directory dir;
        std::vector<Entry> entries;
        if(!ports.vault_root.empty() && dir.open(ports.vault_root,route))entries=dir.list();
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
        screen.previous.clear();
        for(;;){
            Rows rows(screen.height);
            rows[0]=title(screen);rows[1]=crumb;
            size_t first=cursor/page*page;
            if(entries.empty()) {
                const std::string message="This section of the Library is currently empty";
                rows[3]=message.substr(0,screen.width);
                if(message.size()>screen.width) rows[4]=message.substr(screen.width);
            }
            for(size_t i=first;i<std::min(entries.size(),first+page);++i){
                std::string line=std::to_string(i+1)+". "+entries[i].label+(entries[i].directory?"/":"");
                line.resize(std::min(line.size(),screen.width-2));
                const bool light=screen.ansi && state.lightbars_enabled && state.preferences.preferences.lightbar;
                if(i==cursor && light)line=menu_text_sgr(state.selected_foreground,state.selected_background)+"  "+line+"\x1b[0m";
                else line=(i==cursor?"> ":"  ")+line;
                rows[3+i-first]=std::move(line);
            }
            std::string footer=route.empty()?"[Q] Quit":"[B] Back  [Q] Quit";
            if(!entries.empty())footer=screen.width>=65 ? "Enter opens  # selects  PgUp/PgDn  "+footer : "Enter/#  "+footer;
            rows[screen.height-3]=footer.substr(0,screen.width);
            rows[screen.height-2]=notice.empty()?"Select: ":notice+"  Select: ";
            if(!screen.draw(rows))return false;
            auto key=ports.read(decoder,[&]{return screen.draw(rows,true);});
            if(!key)return false;
            notice.clear();
            if(quit(*key))return true;
            if(back(*key)){
                if(route.empty())return true;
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
                auto bytes=dir.read(entry.name);
                if(!bytes)notice="File unavailable.";
                else if(!view(screen,decoder,entry,*bytes))return false;
            }
            decoder.completed_action();
            break;
        }
    }
}
} // namespace sfx::application
