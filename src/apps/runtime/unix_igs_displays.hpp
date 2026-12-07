#pragma once

#include "alpha_trusted_displays.hpp"
#include "igs_runtime.hpp"
#include "sfx/application/menu_session.hpp"

namespace sfx::apps::runtime {

class UnixIgsDisplays {
public:
    using Warn=std::function<void(const std::string&,std::string,std::uint64_t)>;

    UnixIgsDisplays(std::filesystem::path display_root, Warn warn)
        :root_(std::move(display_root)),warn_(std::move(warn)) {}

    void bind(IgsRuntimeStream& wire,AlphaTrustedDisplays& displays) {
        wire_=&wire;
        displays.preferred_igs=[this]{return wire_->preferred();};
        displays.show_igs_page=[this](const auto& request,bool acknowledge){
            return show_igs(request,acknowledge?std::vector<std::string>{"Press <ENTER> to continue."}:
                std::vector<std::string>{});
        };
    }

    IgsRuntimeStream& stream() const {return *wire_;}

    std::optional<application::IgsDisplayInfo> inspect(
        const application::TrustedDisplaySelectionRequest& request) {
        if (!wire_->preferred() || request.graphics!=application::GraphicsMode::ansi)return {};
        const auto reader=open_native_display_reader(root_);
        if (reader) if (const auto asset=select_igs(*reader,request))
            return application::IgsDisplayInfo{asset->modified};
        return {};
    }

    std::optional<bool> vault(std::string_view file,std::string_view bytes,std::string_view footer) {
        if (!wire_->preferred())return {};
        const auto art=igs_visual_commands(bytes);
        if (!art)return {};
        return wire_->screen(*art,{std::string(footer)},file,{});
    }

    struct IgsDisplay {
        std::string name;
        IgsArtwork artwork;
        std::optional<std::int64_t> modified;
    };

    std::optional<IgsDisplay> read_igs(application::ITrustedDisplayAssetReader& reader,std::string filename) {
        using namespace application;
        const auto file=reader.read_asset(filename,32768);
        const auto warn=[&](std::string reason) {
            if (!warn_) return;
            warn_(filename,std::move(reason),
                static_cast<std::uint64_t>(file.modified_utc_100ns.value_or(0)));
        };
        if (file.code==TrustedDisplayAssetReadCode::invalid)warn("unreadable_or_oversized_asset");
        if (file.code!=TrustedDisplayAssetReadCode::available)return {};
        auto art=igs_visual_commands(file.bytes);
        if (!art){warn("invalid_or_out_of_bounds_igs_commands");return {};}
        return IgsDisplay{std::move(filename),std::move(*art),file.modified_utc_100ns};
    }

    std::optional<IgsDisplay> select_igs(application::ITrustedDisplayAssetReader& reader,
        const application::TrustedDisplaySelectionRequest& selection) {
        using namespace application;
        if (!wire_ || !wire_->preferred())return {};
        const auto names=trusted_igs_display_names(selection);
        if (names.generic.empty())return {};
        if(!names.exact.empty()) {
            if(auto exact=read_igs(reader,names.exact))return exact;
            TrustedDisplaySelector selector(reader);
            const auto existing=selector.select(selection);
            if(existing.available() && existing.program->exact_security_match)return {};
        }
        return read_igs(reader,names.generic);
    }

    std::optional<bool> show_igs(const application::TrustedDisplaySelectionRequest& selection,
        const std::vector<std::string>& footer) {
        using namespace application;
        if (!wire_ || !wire_->preferred() || selection.graphics!=GraphicsMode::ansi)return {};
        const auto reader=open_native_display_reader(root_);
        if(!reader)return {};
        const auto selected=select_igs(*reader,selection);
        if(!selected)return {};
        const auto cue=reader->read_asset(selected->name.substr(0,selected->name.size()-3)+".SND",64);
        std::optional<unsigned> effect;
        if (cue.code==TrustedDisplayAssetReadCode::available) {
            const auto end=cue.bytes.find_last_not_of(" \r\n\t");
            if(end!=cue.bytes.npos)effect=igs_number(std::string_view(cue.bytes).substr(0,end+1));
            if(effect && *effect>19)effect.reset();
        }
        return wire_->screen(selected->artwork,footer,selected->name,effect);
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
        if (!wire_ || !wire_->preferred() || selection.graphics!=GraphicsMode::ansi)return {};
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
