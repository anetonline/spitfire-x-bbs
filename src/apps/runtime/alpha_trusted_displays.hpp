#pragma once
#include "sfx/application/display.hpp"
#include "sfx/application/terminal.hpp"
#include "sfx/application/bulletin_image.hpp"
#include <filesystem>
#include <memory>
#ifdef _WIN32
#include "sfx/platform/win32/trusted_display_asset_reader.hpp"
#else
#include "sfx/platform/linux/trusted_display_asset_reader.hpp"
#endif

namespace sfx::apps::runtime {
inline std::unique_ptr<application::ITrustedDisplayAssetReader> open_native_display_reader(const std::filesystem::path& root) {
#ifdef _WIN32
    return platform::win32::Win32TrustedDisplayAssetReader::open(root.wstring());
#else
    return platform::linux_host::LinuxTrustedDisplayAssetReader::open(root);
#endif
}
inline application::GraphicsHelpDocument read_graphics_help(const std::filesystem::path& display_root) {
    using namespace application;
    const auto reader = open_native_display_reader(display_root);
    if (!reader) return {};
    auto file = reader->read_asset("graphics-help.txt",kMaximumTrustedDisplaySourceBytes);
    if (file.code==TrustedDisplayAssetReadCode::not_found) return {{},true};
    if (file.code!=TrustedDisplayAssetReadCode::available ||
        file.bytes.find_first_not_of(" \r\n")==std::string::npos ||
        !valid_terminal_presentation_request({"graphics.help",file.bytes})) return {};
    return {std::move(file.bytes),false};
}

// The same welcome sequence, acknowledgement and include/output limits are
// used by native Windows and Linux callers. Only the file boundary differs.
class AlphaTrustedDisplays final : public application::ITrustedDisplaySelectionPort {
public:
    explicit AlphaTrustedDisplays(std::filesystem::path root, bool legacy_jxl = true)
        : root_(std::move(root)), legacy_jxl_(legacy_jxl) {}
    application::TrustedDisplaySelectionResult select(
        const application::TrustedDisplaySelectionRequest& request) override {
        return select_impl(request, nullptr);
    }
    application::TrustedDisplaySelectionResult select_for_terminal(
        const application::TrustedDisplaySelectionRequest& request,
        application::ICallerTerminal& terminal) override {
        return select_impl(request, &terminal);
    }
    bool ansi_selected() const noexcept { return ansi_selected_; }
    std::function<bool()> preferred_igs;
    std::function<std::optional<bool>(const application::TrustedDisplaySelectionRequest&,bool)> show_igs_page;
    std::function<std::size_t()> preferred_page_budget;
    std::optional<application::TerminalOutcome> present_preferred_graphics(
        const application::TrustedDisplaySelectionRequest& request, application::ICallerTerminal& terminal) override {
        using namespace application;
        if (!preferred_igs || !preferred_igs() || !show_igs_page || request.graphics!=GraphicsMode::ansi)return {};
        const auto present=[&](const TrustedDisplaySelectionRequest& part,bool acknowledge)->std::optional<TerminalOutcome> {
            const auto shown=show_igs_page(part,acknowledge);
            if(!shown)return {};
            if(!*shown)return TerminalOutcome::output_failure;
            return acknowledge?terminal.pause({"caller.igs.continue"}):TerminalOutcome::completed;
        };
        if (request.identity!=TrustedDisplayIdentity::welcome1) {
            const bool acknowledge=request.identity==TrustedDisplayIdentity::all || request.identity==TrustedDisplayIdentity::newuser ||
                request.identity==TrustedDisplayIdentity::newreg || request.identity==TrustedDisplayIdentity::chatdone;
            return present(request,acknowledge);
        }
        std::size_t bytes=0, sources=0, includes=0;
        const auto artwork_page_bytes=preferred_page_budget?preferred_page_budget():32768U;
        for (unsigned number=1; number<=99; ++number) {
            auto part=request; part.welcome_number=static_cast<std::uint8_t>(number);
            const auto shown=sources<=kMaximumTrustedDisplayAggregateSourceBytes-artwork_page_bytes &&
                bytes<=kTerminalMaximumDisplayOutputBytes-artwork_page_bytes ?
                present(part,true):std::optional<TerminalOutcome>{};
            if (shown) {
                if (*shown!=TerminalOutcome::completed)return shown;
                sources+=artwork_page_bytes;bytes+=artwork_page_bytes;
                continue;
            }
            auto selected=select_impl(part,&terminal,true);
            if (!selected.available() || !valid_rendered_trusted_display_program(*selected.program))continue;
            const auto& program=*selected.program;
            if (program.aggregate_source_bytes>kMaximumTrustedDisplayAggregateSourceBytes-sources ||
                program.resolved_include_count>kMaximumTrustedDisplayIncludeInstances-includes ||
                program.terminal_program.output_byte_count>kTerminalMaximumDisplayOutputBytes-bytes)break;
            sources+=program.aggregate_source_bytes;
            includes+=program.resolved_include_count;
            bytes+=program.terminal_program.output_byte_count;
            const auto outcome=terminal.present_display({"caller.welcomes",&program.terminal_program});
            if (outcome!=TerminalOutcome::completed)return outcome;
        }
        return TerminalOutcome::completed;
    }

private:
    application::TrustedDisplaySelectionResult select_impl(
        const application::TrustedDisplaySelectionRequest& request, application::ICallerTerminal* terminal,
        bool single_welcome=false) {
        if (request.identity == application::TrustedDisplayIdentity::welcome1 &&
            request.graphics == application::GraphicsMode::ansi) {
            ansi_selected_ = true;
        }
        using namespace application;
        try {
#ifdef _WIN32
            auto reader=open_native_display_reader(root_/"Display");
#else
            auto reader=open_native_display_reader(root_/"display");
#endif
            if(!reader) return {TrustedDisplaySelectionCode::unavailable,{}};
            TrustedDisplaySelector selector(*reader);
            const auto choose_jxl = [&](std::string leaf) -> TrustedDisplaySelectionResult {
                if (!legacy_jxl_ || terminal == nullptr || request.graphics != GraphicsMode::ansi) return {};
                auto image = read_jxl_display(*reader, leaf, terminal);
                if (!image) return {};
                const auto source_bytes = image->program.operations.front().bytes.size();
                return {TrustedDisplaySelectionCode::available, RenderedTrustedDisplayProgram{
                    request.identity, request.graphics, std::move(leaf), false,
                    std::move(image->program), source_bytes, 0, image->modified}};
            };
            if(request.identity!=TrustedDisplayIdentity::welcome1) {
                auto selected = request.identity == TrustedDisplayIdentity::all ? choose_jxl("ALL.JXL") :
                    request.identity == TrustedDisplayIdentity::goodbye ? choose_jxl("GOODBYE.JXL") :
                    TrustedDisplaySelectionResult{};
                const bool jxl = selected.available();
                if (jxl && request.identity == TrustedDisplayIdentity::goodbye) {
                    auto& program = selected.program->terminal_program;
                    program.operations.insert(program.operations.begin(), {TerminalDisplayOperationKind::clear_screen,{}});
                    program.output_byte_count += 7U;
                }
                if (!jxl) selected = selector.select(request);
                if(selected.available() && (request.identity==TrustedDisplayIdentity::all ||
                    request.identity==TrustedDisplayIdentity::newuser) &&
                    !prepare_acknowledged_display(selected.program->terminal_program,request.graphics,std::nullopt,jxl))
                    return {TrustedDisplaySelectionCode::invalid,{}};
                return selected;
            }
            // Numeric order, gaps allowed, with one display's aggregate limits
            // across the entire sequence. No authentication/security suffixes.
            std::optional<RenderedTrustedDisplayProgram> combined;
            const unsigned first_welcome=single_welcome?request.welcome_number:1;
            const unsigned last_welcome=single_welcome?request.welcome_number:99;
            for(unsigned number=first_welcome;number<=last_welcome;++number) {
                auto part=request;part.welcome_number=static_cast<std::uint8_t>(number);
                auto selected = choose_jxl("WELCOME" + std::to_string(number) + ".JXL");
                const bool jxl = selected.available();
                if (!jxl) selected = selector.select(part);
                if(!selected.available()) continue;
                auto& next=*selected.program;
                // Every welcome is a separate, acknowledged screen. Plain mode
                // scroll-clears without ANSI; authored ANSI remains untouched.
                auto& program=next.terminal_program;
                if(!prepare_acknowledged_display(program,request.graphics,std::nullopt,jxl)) continue;
                if(!valid_rendered_trusted_display_program(next)) continue;
                if(single_welcome)return selected;
                if(!combined) {combined=std::move(next);combined->selected_logical_asset=request.graphics==GraphicsMode::ansi?"WELCOME1.ANS":"WELCOME1.ASC";continue;}
                if(next.aggregate_source_bytes>kMaximumTrustedDisplayAggregateSourceBytes-combined->aggregate_source_bytes ||
                    next.resolved_include_count>kMaximumTrustedDisplayIncludeInstances-combined->resolved_include_count ||
                    next.terminal_program.output_byte_count>kTerminalMaximumDisplayOutputBytes-combined->terminal_program.output_byte_count ||
                    combined->terminal_program.operations.size()>=kTerminalMaximumDisplayOperations ||
                    next.terminal_program.operations.size()>kTerminalMaximumDisplayOperations-combined->terminal_program.operations.size()-1U) break;
                combined->aggregate_source_bytes+=next.aggregate_source_bytes;
                combined->resolved_include_count+=next.resolved_include_count;
                combined->terminal_program.output_byte_count+=next.terminal_program.output_byte_count;
                // Explicit NOABORT is local
                // to one asset and must not suppress a later welcome's pause.
                combined->terminal_program.operations.push_back({TerminalDisplayOperationKind::abort_enabled,{}});
                combined->terminal_program.operations.insert(combined->terminal_program.operations.end(),
                    next.terminal_program.operations.begin(),next.terminal_program.operations.end());
            }
            return combined ? TrustedDisplaySelectionResult{TrustedDisplaySelectionCode::available,std::move(combined)} :
                TrustedDisplaySelectionResult{TrustedDisplaySelectionCode::not_found,{}};
        } catch(...) {return {TrustedDisplaySelectionCode::unavailable,{}};}
    }

    std::filesystem::path root_;
    bool legacy_jxl_;
    bool ansi_selected_{false};
};


} // namespace sfx::apps::runtime
