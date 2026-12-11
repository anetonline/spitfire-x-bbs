#pragma once

#include "sfx/application/terminal.hpp"

namespace sfx::application {
inline constexpr auto graphics_options_prompt =
    "Do you want [1] ANSI, [2] ASCII, [3] BIG, [4] APC Graphics?\n\n"
    "Your choice [1/2/3/4 or ? for help]\n(Enter = ANSI) > ";


inline constexpr auto builtin_graphics_help = R"HELP(>>>> SFX Graphics Options Help <<<<

ANSI
    The default on most BBSes, including SFX.
    Size   80x24 or 80x25 text (typical)
    Color  16 for menus, up to 256 for artwork on compatible terminals

ASCII
    Size   80x24 or 80x25 text (typical)
    Color  Plain text without color

IGS (Instant Graphics and Sound)
    Size   320x200 or 640x200 pixels
    Color  16 or 4 colors. Use an IGS-capable terminal such as SyncTERM 2.0.

BIG (Blue Instant Graphics)
    Size   640x200, 640x350, or 640x480 pixels
    Color  16 colors. Use a BIG-capable terminal such as SyncTERM 2.0.

APC Graphics (Application Program Command)
    Size   640x480 pixels (80x30 text) for SFX menus
    Color  24-bit RGB, up to 16.7 million colors
    Use a SyncTERM 2.0 build with JPEG XL support. Use your keyboard.
Press <ENTER> to return to Graphics Options.)HELP";

enum class CallerGraphicsChoice { ansi, ascii, igs, big, apc };

struct GraphicsPicker {
    TerminalKeyRequest request;
    std::vector<CallerGraphicsChoice> choices;

    CallerGraphicsChoice selected(char key) const {
        if (choices.size()==2 && request.identity=="prelogin.graphics")
            return key=='N' || key=='n' ? CallerGraphicsChoice::ascii : CallerGraphicsChoice::ansi;
        return choices.at(static_cast<std::size_t>(key-'1'));
    }
};

inline GraphicsPicker make_graphics_picker(GraphicsPickerOptions options,
    std::string_view current = {}) {
    using Mode = CallerGraphicsChoice;
    GraphicsPicker picker;
    picker.choices = {Mode::ansi, Mode::ascii};
    if (options.igs) picker.choices.push_back(Mode::igs);
    if (options.big) picker.choices.push_back(Mode::big);
    if (options.apc) picker.choices.push_back(Mode::apc);
    const bool login = current.empty();
    if (login && picker.choices.size()==2) {
        picker.request = {"prelogin.graphics","Do you want ANSI COLOR GRAPHICS? [Y/n] ",
                          {'Y','y','N','n'},'Y'};
        return picker;
    }
    picker.request.identity = login ? "prelogin.graphics" : "menu.graphics";
    picker.request.default_key = login ? '1' : 'Q';
    picker.request.prompt = login ? "Do you want " :
        "\r\nSelected for this call: "+std::string(current)+"\r\n";
    constexpr std::string_view names[] = {"ANSI","ASCII","IGS","BIG","APC"};
    std::string keys;
    for (std::size_t i=0; i<picker.choices.size(); ++i) {
        const char key = static_cast<char>('1'+i);
        picker.request.allowed_keys.push_back(key);
        if (i) {
            picker.request.prompt += login ? ", " : "  ";
            keys += '/';
        }
        picker.request.prompt += '[';
        picker.request.prompt += key;
        picker.request.prompt += "] ";
        picker.request.prompt += names[static_cast<std::size_t>(picker.choices[i])];
        keys += key;
    }
    picker.request.allowed_keys.push_back('?');
    if (login) {
        picker.request.prompt += " Graphics?\n\nYour choice ["+keys+
            " or ? for help]\n(Enter = ANSI) > ";
    } else {
        picker.request.allowed_keys.insert(picker.request.allowed_keys.end(),{'Q','q'});
        picker.request.prompt += "  [?] Help  [Q] Back\r\nGraphics: ";
    }
    return picker;
}

inline TerminalOutcome apply_graphics_choice(ICallerTerminal& terminal, CallerGraphicsChoice choice) {
    const auto styled = terminal.set_text_style(choice==CallerGraphicsChoice::ascii
        ? TerminalTextStyle::plain : TerminalTextStyle::ogsf_ansi);
    if (styled!=TerminalOutcome::completed) return styled;
    switch (choice) {
    case CallerGraphicsChoice::igs: terminal.choose_igs(true); break;
    case CallerGraphicsChoice::big: terminal.choose_big(); break;
    case CallerGraphicsChoice::apc: terminal.choose_apc(); break;
    default: terminal.choose_igs(false); break;
    }
    return styled;
}

inline TerminalKeyResult read_graphics_options(ICallerTerminal& terminal, const TerminalKeyRequest& request,
    const std::function<TerminalOutcome()>& redraw = {}) {
    for (;;) {
        const auto choice = terminal.read_key(request);
        if (!valid_terminal_key_result(request,choice) || choice.key != '?') return choice;
        auto outcome = terminal.clear_screen();
        if (outcome == TerminalOutcome::completed) {
            auto document = terminal.graphics_help_document();
            if (document.text.empty()) document.text = builtin_graphics_help;
            if (document.missing) document.text.insert(document.text.find('\n')+1,
                "Graphics help file is missing. Please let your Sysop know.");
            outcome = terminal.present({"graphics.help",std::move(document.text)});
        }
        if (outcome == TerminalOutcome::completed) outcome = terminal.pause({"graphics.help.return"});
        if (outcome == TerminalOutcome::completed)
            outcome = redraw ? redraw() : terminal.clear_screen();
        if (outcome != TerminalOutcome::completed) return {outcome,{}};
    }
}
} // namespace sfx::application
