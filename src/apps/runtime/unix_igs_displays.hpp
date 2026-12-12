#pragma once

#include "alpha_trusted_displays.hpp"
#include "igs_runtime.hpp"
#include "sfx/application/caller_journal.hpp"
#include "sfx/application/menu_session.hpp"

#include <variant>

namespace sfx::apps::runtime {

class UnixIgsDisplays {
public:
    using Warn=std::function<void(application::AttentionKind,const std::string&,std::string,std::uint64_t)>;

    UnixIgsDisplays(std::filesystem::path display_root, Warn warn)
        :root_(std::move(display_root)),warn_(std::move(warn)) {}

    void bind(IgsRuntimeStream& wire,AlphaTrustedDisplays& displays) {
        wire_=&wire;
        displays.preferred_igs=[this]{return wire_->artwork_preferred();};
        displays.preferred_page_budget=[this]{
            return wire_->apc_preferred()?application::maximum_jxl_source_bytes:
                wire_->big_preferred()?big_welcome_budget:32768U;
        };
        displays.show_igs_page=[this](const auto& request,bool acknowledge){
            return show_igs(request,acknowledge?std::vector<std::string>{"Press <ENTER> to continue."}:
                std::vector<std::string>{});
        };
    }

    IgsRuntimeStream& stream() const {return *wire_;}

    std::optional<application::IgsDisplayInfo> inspect(
        const application::TrustedDisplaySelectionRequest& request) {
        if (!wire_->artwork_preferred() || request.graphics!=application::GraphicsMode::ansi)return {};
        const auto reader=open_native_display_reader(root_);
        std::optional<application::IgsDisplayInfo> info;
        if(reader)visit_display_artwork(*reader,request,[&](const SessionArtwork& asset){
            info=application::IgsDisplayInfo{asset.modified};return std::optional{true};
        },false);
        return info;
    }

    std::optional<bool> vault_igs(std::string_view file,std::string_view bytes,std::string_view footer) {
        if (!wire_->artwork_preferred())return {};
        const auto art=igs_visual_commands(bytes);
        if (!art)return {};
        return wire_->screen(*art,{std::string(footer)},file,{});
    }

    std::optional<bool> vault_apc(std::string_view file, std::string_view bytes,
        std::string_view footer, bool direct = false) {
        if (!direct && !wire_->apc_preferred())return {};
        const auto suffix=file.size()>=4?file.substr(file.size()-4):std::string_view{};
        const bool png=suffix.size()==4 && (suffix[1]=='p'||suffix[1]=='P') &&
            (suffix[2]=='n'||suffix[2]=='N') && (suffix[3]=='g'||suffix[3]=='G');
        if (!png)return wire_->screen_apc(bytes,{std::string(footer)},file,direct);
        const auto encoded=application::fit_png_for_apc(bytes,root_.parent_path()/"work");
        return wire_->screen_apc(encoded,{std::string(footer)},file,direct);
    }

    std::optional<bool> vault_direct(std::string_view file, std::string_view bytes,
        std::string_view footer, application::ICallerTerminal& terminal) {
        const auto dot=file.find_last_of('.');
        if (dot==file.npos)return {};
        auto extension=std::string(file.substr(dot));
        for (auto& c:extension) if (c>='A' && c<='Z') c=static_cast<char>(c+'a'-'A');
        const std::vector<std::string> rows{std::string(footer)};
        if (extension==".ig") {
            const auto art=igs_visual_commands(bytes);
            return art?wire_->screen(*art,rows,file,{},true):std::nullopt;
        }
        if (extension==".big") {
            const auto art=big_visual_commands(bytes);
            return art?wire_->screen(*art,rows,file,true,true):std::nullopt;
        }
        if (!terminal.supports_jxl())return {};
        return vault_apc(file,bytes,footer,true);
    }

    std::optional<bool> vault_big(std::string_view file,std::string_view bytes,std::string_view footer) {
        if (!wire_->big_preferred())return {};
        const auto art=big_visual_commands(bytes);
        if (!art) {
            if (warn_)warn_(application::AttentionKind::big_artwork_invalid,std::string(file),
                "invalid_or_out_of_bounds_big_commands",0);
            return {};
        }
        return wire_->screen(*art,{std::string(footer)},file,true);
    }

private:
    struct ApcArtwork { std::string bytes; };

    struct SessionArtwork {
        std::string name;
        std::variant<IgsArtwork,BigArtwork,ApcArtwork> artwork;
        std::optional<std::int64_t> modified;
    };

    std::optional<SessionArtwork> read_artwork(application::ITrustedDisplayAssetReader& reader,std::string filename,bool big) {
        using namespace application;
        if(big)filename.replace(filename.size()-3,3,".BIG");
        const auto file=reader.read_asset(filename,big?big_artwork_limit:32768);
        const auto warn=[&](std::string reason) {
            if (warn_)warn_(big?AttentionKind::big_artwork_invalid:AttentionKind::igs_artwork_invalid,
                filename,std::move(reason),
                static_cast<std::uint64_t>(file.modified_utc_100ns.value_or(0)));
        };
        if (file.code==TrustedDisplayAssetReadCode::invalid)warn("unreadable_or_oversized_asset");
        if (file.code!=TrustedDisplayAssetReadCode::available)return {};
        if(big) {
            if(auto art=big_visual_commands(file.bytes))
                return SessionArtwork{std::move(filename),std::move(*art),file.modified_utc_100ns};
        } else {
            if(auto art=igs_visual_commands(file.bytes))
                return SessionArtwork{std::move(filename),std::move(*art),file.modified_utc_100ns};
        }
        warn(big?"invalid_or_out_of_bounds_big_commands":"invalid_or_out_of_bounds_igs_commands");
        return {};
    }

    template<class Visit>
    std::optional<bool> visit_apc_artwork(application::ITrustedDisplayAssetReader& reader,
        const std::string& name,std::optional<unsigned> bulletin_number,const Visit& visit,bool prepare) {
        using namespace application;
        auto leaf=name;
        leaf.replace(leaf.size()-3,3,".JXL");
        auto image=reader.read_asset(leaf,maximum_jxl_source_bytes);
        if(image.code==TrustedDisplayAssetReadCode::available && valid_jxl_display(image.bytes))
            if(const auto shown=visit(SessionArtwork{leaf,ApcArtwork{std::move(image.bytes)},image.modified_utc_100ns}))
                return shown;
        if (!wire_->apc_preferred())return {};
        leaf.replace(leaf.size()-4,4,".PNG");
        image=reader.read_asset(leaf,maximum_apc_png_bytes);
        if(image.code==TrustedDisplayAssetReadCode::available) {
            auto encoded=fit_png_for_apc(image.bytes,(root_.parent_path()/"work"));
            if(!encoded.empty())
                if(const auto shown=visit(SessionArtwork{leaf,ApcArtwork{std::move(encoded)},image.modified_utc_100ns}))
                    return shown;
        }
        if(bulletin_number && wire_->apc_preferred()) {
            const auto jxl_configuration=root_.parent_path()/"config"/"jxl.ini";
            if(auto jpeg=read_apc_bulletin_jpeg(reader,*bulletin_number,(root_.parent_path()/"work"),jxl_configuration,prepare)) {
                ApcArtwork art;
                if(prepare)art.bytes=std::move(jpeg->program.operations.front().bytes);
                leaf.replace(leaf.size()-4,4,".JPG");
                return visit(SessionArtwork{std::move(leaf),std::move(art),jpeg->modified});
            }
        }
        return {};
    }


    template<class Visit>
    std::optional<bool> visit_artwork(application::ITrustedDisplayAssetReader& reader,
        const std::string& name,const Visit& visit,std::optional<unsigned> bulletin={},bool prepare=true) {
        if(wire_->apc_preferred())
            if(const auto shown=visit_apc_artwork(reader,name,bulletin,visit,prepare))return shown;
        if(wire_->big_preferred()) {
            if(const auto big=read_artwork(reader,name,true))
                if(const auto shown=visit(*big))return shown;
        }
        if(wire_->artwork_preferred() && (bulletin || !wire_->apc_selected())) {
            if(const auto igs=read_artwork(reader,name,false))return visit(*igs);
        }
        return {};
    }

    template<class Visit>
    std::optional<bool> visit_display_artwork(application::ITrustedDisplayAssetReader& reader,
        const application::TrustedDisplaySelectionRequest& selection,const Visit& visit,bool prepare=true) {
        using namespace application;
        if (!wire_ || !wire_->artwork_preferred())return {};
        const auto names=trusted_igs_display_names(selection);
        if (names.generic.empty())return {};
        const auto show = [&](const std::string& name) {
            if (selection.identity == TrustedDisplayIdentity::bulletin_page)
                return visit_artwork(reader, name, visit, selection.bulletin_number, prepare);
            return visit_artwork(reader, name, visit, std::nullopt, prepare);
        };
        if(!names.exact.empty()) {
            if (const auto shown = show(names.exact)) return shown;
            TrustedDisplaySelector selector(reader);
            const auto existing=selector.select(selection);
            if(existing.available() && existing.program->exact_security_match)return {};
        }
        return show(names.generic);
    }

    std::optional<bool> show_artwork(const SessionArtwork& selected,
        const std::vector<std::string>& footer,std::optional<unsigned> igs_effect={}) {
        if(const auto* apc=std::get_if<ApcArtwork>(&selected.artwork))
            return wire_->screen_apc(apc->bytes,footer,selected.name);
        if(const auto* big=std::get_if<BigArtwork>(&selected.artwork))
            return wire_->screen(*big,footer,selected.name);
        return wire_->screen(std::get<IgsArtwork>(selected.artwork),footer,selected.name,igs_effect);
    }

    std::optional<bool> show_igs(const application::TrustedDisplaySelectionRequest& selection,
        const std::vector<std::string>& footer) {
        using namespace application;
        if (!wire_ || !wire_->artwork_preferred() || selection.graphics!=GraphicsMode::ansi)return {};
        const auto reader=open_native_display_reader(root_);
        if(!reader)return {};
        return visit_display_artwork(*reader,selection,[&](const SessionArtwork& selected){
            if(!std::holds_alternative<IgsArtwork>(selected.artwork))return show_artwork(selected,footer);
            const auto cue=reader->read_asset(selected.name.substr(0,selected.name.size()-3)+".SND",64);
            std::optional<unsigned> effect;
            if (cue.code==TrustedDisplayAssetReadCode::available) {
                const auto end=cue.bytes.find_last_not_of(" \r\n\t");
                if(end!=cue.bytes.npos)effect=igs_number(std::string_view(cue.bytes).substr(0,end+1));
                if(effect && *effect>19)effect.reset();
            }
            return show_artwork(selected,footer,effect);
        });
    }

public:
    std::optional<bool> show_private_chat() {
        if (!wire_ || !wire_->artwork_preferred())return {};
        const auto reader=open_native_display_reader(root_);
        if (!reader)return {};
        return visit_artwork(*reader,"PCHAT.IG",[&](const SessionArtwork& selected){
            return show_artwork(selected,{"Press <ENTER> to continue."});
        });
    }

    std::optional<bool> present_igs_page(const application::TrustedDisplaySelectionRequest& selection,
        application::ICallerTerminal& terminal,bool acknowledge) {
        const auto shown=show_igs(selection,acknowledge?std::vector<std::string>{"Press <ENTER> to continue."}:
            std::vector<std::string>{});
        if(!shown || !*shown || !acknowledge)return shown;
        return terminal.pause({"caller.igs.continue"})==application::TerminalOutcome::completed;
    }

    std::optional<bool> show_igs_menu(const application::TrustedDisplaySelectionRequest& selection,
        const std::vector<application::MenuTextRow>& rows) {
        using namespace application;
        if (!wire_ || !wire_->artwork_preferred() || selection.graphics!=GraphicsMode::ansi)return {};
        std::vector<std::string> footer;
        for (const auto& row:rows) {
            if (row.role==MenuTextRole::heading || row.role==MenuTextRole::command || row.text.empty())continue;
            if (rows.size()>3 && row.text.compare(0,16,"It is presently ")==0)continue;
            if (row.text.size()>79)return {}; // use the ordinary full-width presentation
            footer.push_back(row.text);
        }
        return show_igs(selection,footer);
    }

private:
    std::filesystem::path root_;
    Warn warn_;
    IgsRuntimeStream* wire_{};
};

} // namespace sfx::apps::runtime
