#include "sfx/application/telgate.hpp"
#include <algorithm>

namespace sfx::application {
namespace {
constexpr unsigned IAC=255, DO=253, DONT=254, WILL=251, WONT=252, SB=250, SE=240;
void command(std::string& out,unsigned verb,unsigned option){out+=char(IAC);out+=char(verb);out+=char(option);}
void escaped(std::string& out,unsigned char byte){out+=char(byte);if(byte==IAC)out+=char(byte);}
}
TelgateCodec::TelgateCodec(std::string terminal):terminal_(std::move(terminal)){}
std::string TelgateCodec::begin(){
    std::string out;
    // Preserve ordinary interactive NVT until the peer requests BINARY.
    for(unsigned option:{1U,3U}){peer_pending_[option]=true;command(out,DO,option);}
    for(unsigned option:{3U,24U,31U}){us_pending_[option]=true;command(out,WILL,option);}
    return out;
}
std::string TelgateCodec::window() const {
    std::string out;out+=char(IAC);out+=char(SB);out+=char(31);
    for(unsigned char b:{static_cast<unsigned char>(columns_>>8),static_cast<unsigned char>(columns_),static_cast<unsigned char>(rows_>>8),static_cast<unsigned char>(rows_)})escaped(out,b);
    out+=char(IAC);out+=char(SE);return out;
}
std::string TelgateCodec::dimensions(std::uint16_t rows,std::uint16_t columns){
    rows=std::max<std::uint16_t>(1,rows);columns=std::max<std::uint16_t>(1,columns);
    if(rows_==rows&&columns_==columns)return {};
    rows_=rows;columns_=columns;return us_[31]?window():std::string{};
}
void TelgateCodec::negotiate(unsigned verb,unsigned option,std::string& out){
    const bool remote=verb==WILL||verb==WONT;
    auto& enabled=remote?peer_[option]:us_[option];auto& pending=remote?peer_pending_[option]:us_pending_[option];auto& refused=remote?peer_refused_[option]:us_refused_[option];
    const bool yes=verb==WILL||verb==DO;
    const bool supported=remote?(option==0||option==1||option==3):(option==0||option==3||option==24||option==31);
    if(yes&&supported){
        const bool changed=!enabled;
        if(!remote&&option==0&&changed)out+=flush_cr();
        if(remote&&option==0&&changed)incoming_cr_=false;
        if(!enabled&&!pending)command(out,remote?DO:WILL,option);
        enabled=true;pending=false;refused=false;
        if(!remote&&option==31&&changed)out+=window();
    }else if(yes){if(!refused){command(out,remote?DONT:WONT,option);refused=true;}}
    else {if(enabled)command(out,remote?DONT:WONT,option);enabled=false;pending=false;refused=false;}
}
void TelgateCodec::payload(unsigned char b,std::string& out){
    if(!peer_[0]){if(incoming_cr_){incoming_cr_=false;if(!b)return;}if(b=='\r')incoming_cr_=true;}
    else incoming_cr_=false;
    out+=char(b);
}
bool TelgateCodec::receive(std::string_view bytes,std::string& display,std::string& reply){
    for(unsigned char b:bytes)switch(state_){
    case 0:if(b==IAC)state_=1;else payload(b,display);break;
    case 1:
        if(b==IAC){payload(b,display);state_=0;}
        else if(b==DO||b==DONT||b==WILL||b==WONT){command_=b;state_=2;}
        else if(b==SB){sub_.clear();state_=3;}
        else state_=0;
        break;
    case 2:negotiate(command_,b,reply);state_=0;break;
    case 3:if(b==IAC)state_=4;else {if(sub_.size()>=1024)return false;sub_+=char(b);}break;
    case 4:
        if(b==IAC){if(sub_.size()>=1024)return false;sub_+=char(b);state_=3;}
        else if(b==SE){
            if(sub_.size()==2&&static_cast<unsigned char>(sub_[0])==24&&sub_[1]==1&&us_[24]){
                reply+=char(IAC);reply+=char(SB);reply+=char(24);reply+=char(0);
                for(unsigned char c:terminal_)escaped(reply,c);
                reply+=char(IAC);reply+=char(SE);
            }
            sub_.clear();state_=0;
        }else return false;
        break;
    }
    return true;
}
std::string TelgateCodec::flush_cr(){if(!outgoing_cr_)return {};outgoing_cr_=false;return std::string("\r\0",2);}
std::string TelgateCodec::send(std::string_view bytes){
    std::string out;
    for(unsigned char b:bytes){
        if(outgoing_cr_){out+='\r';if(b!='\n')out+='\0';outgoing_cr_=false;}
        if(!us_[0]&&b=='\r'){outgoing_cr_=true;continue;}
        escaped(out,b);
    }
    return out;
}

GatewayMenu::GatewayMenu(const TelgateLocalPorts& local, const RloginBridgePorts& bridge, std::string_view title)
    : local_(local), bridge_(bridge), title_(title) {}

void GatewayMenu::show(std::string& output, std::string_view text, unsigned column) const {
    const unsigned width = bridge_.dimensions ? std::max<unsigned>(2, bridge_.dimensions().second) : 80;
    if (local_.ansi) output += "\x1b[0;37;40m";
    for (const unsigned char byte : text.substr(0, 4096)) {
        if (byte == '\n') {
            output += "\r\n";
            column = 0;
        } else if (byte >= 32 && byte != 127) {
            if (column >= width - 1) {
                output += "\r\n";
                column = 0;
            }
            output += static_cast<char>(byte);
            ++column;
        }
    }
    if (local_.ansi) output += "\x1b[0m";
}

void GatewayMenu::draw(std::string& output) const {
    show(output, "\n" + std::string(title_) + "\n");
    for (const auto& item : {std::pair{'D', "Disconnect remote"}, {'E', "Toggle local echo"},
             {'L', "Local callers"}, {'P', "Private text"}, {'Q', "Return to remote"},
             {'T', "Transfer passthrough until disconnect"}}) {
        output += local_.ansi ? "\x1b[0;37;40m[\x1b[1;37m" : "[";
        output += item.first;
        output += local_.ansi ? "\x1b[0;37;40m:> " : ":> ";
        show(output, item.second, 5);
        output += "\r\n";
    }
    show(output, "Enter/Esc resumes; Ctrl-X sends Ctrl-X.\nCommand: ");
}

void GatewayMenu::dismiss() noexcept {
    open_ = false;
    compose_ = Compose::none;
    draft_.clear();
    skip_lf_ = false;
}

GatewayInput GatewayMenu::compose(std::uint8_t byte, std::string& output) {
    if (byte == 27) {
        compose_ = Compose::none;
        draft_.clear();
        draw(output);
    } else if (byte == 8 || byte == 127) {
        if (!draft_.empty()) {
            draft_.pop_back();
            output += "\b \b";
        }
    } else if (byte == '\r' || byte == '\n') {
        skip_lf_ = byte == '\r';
        if (compose_ == Compose::recipient) {
            unsigned node = 0;
            for (const char digit : draft_) node = node * 10 + unsigned(digit - '0');
            if (node && local_.select_recipient && local_.select_recipient(node)) {
                compose_ = Compose::message;
                show(output, "\nText (Esc cancels): ");
            } else {
                compose_ = Compose::none;
                show(output, "\nCaller unavailable.\n");
                draw(output);
            }
        } else {
            show(output, "\n");
            show(output, local_.private_text ? local_.private_text(draft_) : "Private text unavailable.");
            compose_ = Compose::none;
            draw(output);
        }
        draft_.clear();
    } else if (byte >= 32 && byte != 127 && draft_.size() < (compose_ == Compose::recipient ? 3U : 512U)
               && (compose_ != Compose::recipient || (byte >= '0' && byte <= '9'))) {
        draft_ += static_cast<char>(byte);
        output += static_cast<char>(byte);
    }
    return GatewayInput::consumed;
}

GatewayInput GatewayMenu::input(std::uint8_t byte, std::string& output) {
    if (passthrough_) return GatewayInput::forward;
    if (skip_lf_) {
        skip_lf_ = false;
        if (byte == '\n') return GatewayInput::consumed;
    }
    if (!open_) {
        if (byte != 24) return GatewayInput::forward;
        open_ = true;
        draw(output);
        return GatewayInput::consumed;
    }
    if (compose_ != Compose::none) return compose(byte, output);

    const int key = byte >= 'a' && byte <= 'z' ? byte - 'a' + 'A' : byte;
    switch (key) {
    case 'D':
        return GatewayInput::disconnect;
    case 'E':
        echo_ = !echo_;
        show(output, echo_ ? "\nLocal echo On.\n" : "\nLocal echo Off.\n");
        draw(output);
        break;
    case 'L':
        show(output, "\n");
        show(output, local_.callers ? local_.callers() : "Callers unavailable.");
        draw(output);
        break;
    case 'P':
        compose_ = Compose::recipient;
        draft_.clear();
        show(output, "\nLocal node (Esc cancels): ");
        break;
    case 'T':
        dismiss();
        passthrough_ = true;
        show(output, "\nTransfer passthrough on. Use the remote board's logoff to return.\n");
        break;
    case 24:
    case 'Q':
    case 27:
    case '\r':
    case '\n':
        dismiss();
        skip_lf_ = key == '\r';
        show(output, "\nReturning to remote.\n");
        if (key == 24) return GatewayInput::forward;
        break;
    default:
        break;
    }
    return GatewayInput::consumed;
}

RloginBridgeResult run_telgate_bridge(const RloginBridgePorts& p,const TelnetTarget& target,
    const TelgateLocalPorts& local,std::vector<std::uint8_t> prefix,bool discard_lf){
    using O=InteractiveStreamOutcome;RloginBridgeResult result;TelgateCodec codec(target.terminal_type);
    std::string to_remote=codec.begin(),to_caller,held;std::size_t prefix_at{};
    std::uint64_t remote_blocked{},caller_blocked{},cr_at{};
    GatewayMenu menu(local,p,"Telnet Gate menu");
    bool remote_eof{};
    const auto end=[&](RloginEnd why){result.end=why;return result;};
    for(;;){
        if(p.stop)if(const auto why=p.stop())return end(*why);
        const auto now=p.now();
        if(p.dimensions){const auto d=p.dimensions();to_remote+=codec.dimensions(d.first,d.second);}
        if(cr_at&&now-cr_at>=50){to_remote+=codec.flush_cr();cr_at=0;}
        if(!menu.open()&&!held.empty()&&to_caller.size()+held.size()<=kRloginBridgeBufferBytes){to_caller+=held;held.clear();}
        const auto drain=[&](std::string& buffer,const auto& write,std::uint64_t& blocked)->int{
            if(buffer.empty()){blocked=0;return 0;}const auto w=write(buffer);
            if(!valid_interactive_stream_write_result(buffer.size(),w))return -1;
            buffer.erase(0,w.bytes_written);
            if(w.outcome!=O::completed&&w.outcome!=O::timed_out)return -1;
            if(w.bytes_written)blocked=0;else if(!blocked)blocked=now?now:1;
            return blocked&&now>=blocked&&now-blocked>=5000?-2:0;
        };
        const int remote=remote_eof?0:drain(to_remote,p.remote_write,remote_blocked);if(remote)return end(remote==-2?RloginEnd::backpressure_timeout:RloginEnd::remote_closed);
        const int caller=drain(to_caller,p.caller_write,caller_blocked);if(caller)return end(caller==-2?RloginEnd::backpressure_timeout:RloginEnd::caller_disconnected);
        // Leave space for escaping and negotiation replies. Hold remote payload
        // while local actions run; continue decoding commands and servicing writes.
        if(remote_eof&&held.empty()&&to_caller.empty())return end(RloginEnd::remote_closed);
        if(!remote_eof&&held.size()<kRloginBridgeBufferBytes-4096&&to_remote.size()<kRloginBridgeBufferBytes-4096){
            const auto read=p.remote_read(1024);
            if(!valid_interactive_stream_read_result(1024,read))return end(RloginEnd::transport_failed);
            if(!read.bytes.empty()){
                std::string reply;if(!codec.receive({reinterpret_cast<const char*>(read.bytes.data()),read.bytes.size()},held,reply))return end(RloginEnd::transport_failed);
                to_remote+=reply;result.remote_bytes+=read.bytes.size();
            }else if(read.outcome!=O::completed&&read.outcome!=O::timed_out){remote_eof=true;menu.dismiss();to_remote.clear();}
        }
        if(to_remote.size()<kRloginBridgeBufferBytes-8192&&to_caller.size()<kRloginBridgeBufferBytes-8192){
            InteractiveStreamReadResult read{O::timed_out,{}};
            const bool cached=prefix_at<prefix.size();
            if(cached){const auto n=std::min<std::size_t>(1024,prefix.size()-prefix_at);read={O::completed,{prefix.begin()+prefix_at,prefix.begin()+prefix_at+n}};prefix_at+=n;}
            else read=p.caller_read(1024);
            if(!valid_interactive_stream_read_result(1024,read))return end(RloginEnd::transport_failed);
            if(!cached&&!read.bytes.empty()&&p.keyboard)p.keyboard();
            for(unsigned char b:read.bytes){
                if(to_remote.size()>kRloginBridgeBufferBytes-8192||to_caller.size()>kRloginBridgeBufferBytes-8192)return end(RloginEnd::backpressure_timeout);
                if(discard_lf){discard_lf=false;if(b=='\n')continue;}
                ++result.caller_bytes;
                const bool was_open=menu.open();
                const auto route=menu.input(b,to_caller);
                if(route==GatewayInput::disconnect)return end(RloginEnd::gateway_escape);
                if(route==GatewayInput::consumed)continue;
                to_remote+=codec.send(std::string(1,char(b)));if(b=='\r')cr_at=now?now:1;
                if(!was_open&&menu.echo()&&!codec.remote_echo())to_caller+=char(b);
            }
            if(read.bytes.empty()&&read.outcome!=O::completed&&read.outcome!=O::timed_out)return end(RloginEnd::caller_disconnected);
        }
        if(to_remote.size()>kRloginBridgeBufferBytes||to_caller.size()>kRloginBridgeBufferBytes||held.size()>kRloginBridgeBufferBytes)return end(RloginEnd::backpressure_timeout);
        result.outbound_high_water=std::max(result.outbound_high_water,to_remote.size());result.inbound_high_water=std::max(result.inbound_high_water,to_caller.size()+held.size());
        if(p.wait)p.wait();
    }
}
}
