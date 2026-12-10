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
        displays.preferred_page_budget=[this]{return wire_->big_preferred()?big_welcome_budget:32768U;};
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
        });
        return info;
    }

    std::optional<bool> vault_igs(std::string_view file,std::string_view bytes,std::string_view footer) {
        if (!wire_->artwork_preferred())return {};
        const auto art=igs_visual_commands(bytes);
        if (!art)return {};
        return wire_->screen(*art,{std::string(footer)},file,{});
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
    struct SessionArtwork {
        std::string name;
        std::variant<IgsArtwork,BigArtwork> artwork;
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
    std::optional<bool> visit_artwork(application::ITrustedDisplayAssetReader& reader,
        const std::string& name,const Visit& visit) {
        if(wire_->big_preferred()) {
            if(const auto big=read_artwork(reader,name,true))
                if(const auto shown=visit(*big))return shown;
        }
        if(wire_->artwork_preferred()) {
            if(const auto igs=read_artwork(reader,name,false))return visit(*igs);
        }
        return {};
    }

    template<class Visit>
    std::optional<bool> visit_display_artwork(application::ITrustedDisplayAssetReader& reader,
        const application::TrustedDisplaySelectionRequest& selection,const Visit& visit) {
        using namespace application;
        if (!wire_ || !wire_->artwork_preferred())return {};
        const auto names=trusted_igs_display_names(selection);
        if (names.generic.empty())return {};
        if(!names.exact.empty()) {
            if(const auto shown=visit_artwork(reader,names.exact,visit))return shown;
            TrustedDisplaySelector selector(reader);
            const auto existing=selector.select(selection);
            if(existing.available() && existing.program->exact_security_match)return {};
        }
        return visit_artwork(reader,names.generic,visit);
    }

    std::optional<bool> show_artwork(const SessionArtwork& selected,
        const std::vector<std::string>& footer,std::optional<unsigned> igs_effect={}) {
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
            if(std::holds_alternative<BigArtwork>(selected.artwork))return show_artwork(selected,footer);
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
