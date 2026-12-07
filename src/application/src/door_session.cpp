#include "sfx/application/door_session.hpp"
#include "sfx/application/file_presentation.hpp"
#include "sfx/application/qwk.hpp"
#include <algorithm>
#include <charconv>
#include <utility>

namespace sfx::application {
namespace {
std::string key_row(std::string_view key,std::string_view label,bool ansi){
    const auto gray=ansi?menu_text_sgr(7):std::string{};const auto white=ansi?menu_text_sgr(15):std::string{};
    const auto prefix=key.front()==' '||key.front()=='/'?1U:0U;
    return gray+"["+std::string(key.substr(0,prefix))+white+std::string(key.substr(prefix))+gray+"] "+std::string(label);
}
TrustedDisplaySelectionRequest door_art(const MenuSessionSnapshot& s,TrustedDisplayIdentity identity,std::uint16_t id){
    TrustedDisplaySelectionRequest r;r.identity=identity;r.graphics=s.graphics;r.authenticated_security_level=s.access.security_level;r.context=s.context;r.door_asset_number=id;return r;
}
std::string door_minutes(const std::optional<std::string>& seconds) {
    if(!seconds)return "unavailable";
    if(*seconds=="Unlimited")return "unlimited time";
    std::uint64_t value{};
    const auto parsed=std::from_chars(seconds->data(),seconds->data()+seconds->size(),value);
    return parsed.ec==std::errc{} && parsed.ptr==seconds->data()+seconds->size()
        ?std::to_string(value/60):"unavailable";
}
std::string door_choices(const DoorCallerMenu& shown, const MenuDoorCommands& commands,
                         std::size_t begin, std::size_t end) {
    std::vector<unsigned> numbers;
    for (auto i=begin; i<std::min(end,shown.entries.size()); ++i) numbers.push_back(shown.entries[i].number);
    std::sort(numbers.begin(),numbers.end());std::string result;
    for(std::size_t i=0;i<numbers.size();++i){
        auto last=i;while(last+1<numbers.size() && numbers[last+1]==numbers[last]+1)++last;
        if(!result.empty())result+=' ';
        result+=std::to_string(numbers[i]);
        if(last>=i+2){result+='-';result+=std::to_string(numbers[last]);i=last;}
    }
    for (auto i=std::max(begin,shown.entries.size()); i<end; ++i) {
        if (!result.empty()) result+=' ';
        result+=commands.commands[i-shown.entries.size()].key;
    }
    if (!result.empty()) result+=' ';
    return result+"X Q G /G";
}

std::string door_title(std::string_view title,std::size_t width) {
    auto text=file_terminal_text(title,width);
    std::replace(text.begin(),text.end(),'\n',' ');
    return text;
}

std::string door_heading(std::string_view category,bool ansi,std::size_t width) {
    if (!category.empty()) {
        constexpr std::string_view prefix=">>>> Door Menu:  ", suffix=" <<<<";
        auto label=qwk_cp437_to_utf8(door_title(category,width-prefix.size()-suffix.size()));
        return system_menu_text(std::string(prefix)+label+std::string(suffix),ansi);
    }
    if (!ansi || width<29) return system_menu_text(qwk_cp437_to_utf8(door_title(">>>> Spitfire-X Door Menu <<<<",width)),ansi);
    return system_menu_text(">>>> Spitfire-",true)+menu_text_sgr(9)+"X"+system_menu_text(" Door Menu <<<<",true);
}
}
std::optional<DoorMenuExit> run_door_session(const DoorSessionPorts& p){
    const auto& ports=p.menu;if(!ports.snapshot||!ports.write||!ports.read||!ports.artwork||!ports.display||!p.actor||!p.launch)return {};
    if(ports.menu_entered)ports.menu_entered(MenuId::doors);
    std::vector<DoorMenuDefinition> path{{0,"Door Menu"}};std::string feedback;
    MenuInputDecoder input;std::size_t page{},scroll_row{},highlight{};bool highlighted{},confirming_logoff{};
    std::vector<std::string> last_list;
    std::string last_heading,last_footer;
    bool update_list{};
    for(;;){
        const auto actor=p.actor();auto state=ports.snapshot();if(!actor||!state)return {};
        auto queried=p.storage.door_menu(*actor,path.back().id);
        DoorCallerMenu shown;
        if(queried&&queried.value){shown=*queried.value;path.back()=shown.menu;}
        else if(queried.status.code==StorageErrorCode::not_found){shown.menu=path.back();feedback="This menu has changed. Press Q to return.";}
        else if(queried.status.code==StorageErrorCode::permission_denied){
            if(path.size()==1){if(!ports.write("You do not have security clearance to enter this category.\r\n"))return {};return DoorMenuExit::main_menu;}
            path.pop_back();feedback="You do not have security clearance to enter this category.";page=scroll_row=highlight=0;highlighted=false;continue;
        }else return {};
        const bool ansi=state->graphics==GraphicsMode::ansi;
        const auto commands=ports.door_commands?ports.door_commands(MenuId::doors):std::optional<MenuDoorCommands>(MenuDoorCommands{});
        if(!commands)return {};
        const bool lightbar=ansi&&state->lightbars_enabled&&state->preferences.preferences.lightbar;
        if(highlight>=shown.entries.size()){highlight=0;highlighted=false;}
        const bool root=path.size()==1;
        std::string category;
        for(std::size_t i=1;i<path.size();++i){if(i>1)category+=" > ";category+=path[i].name;}
        const auto breadcrumb=root?path.front().name:path.front().name+" > "+category;
        auto request=door_art(*state,root?TrustedDisplayIdentity::menu_doors:TrustedDisplayIdentity::door_submenu,root?0:path.back().id);request.context.door_menu=breadcrumb;
        auto artwork=shown.has_hidden_entries?TrustedDisplaySelectionResult{}:ports.artwork(request);
        const std::size_t width=std::clamp(state->columns,32U,160U)-1;
        const bool two_columns=!root&&width>=79;
        const std::size_t column_start=width/2;
        // Heading, separators, controls and prompt leave 17 list rows at 80x24.
        const auto frame_rows=(root?8U:7U)-(state->compact_footer?1U:0U);
        const std::size_t list_height=std::min(17U,std::clamp(state->rows,14U,50U)-frame_rows);
        const auto item_count=shown.entries.size()+commands->commands.size();
        const auto per_page=artwork.available()?std::max<std::size_t>(1,item_count):list_height*(two_columns?2:1);
        const bool scrolling=ansi&&!root&&!artwork.available()&&state->rows>=14&&item_count>per_page;
        const bool native_lightbar=lightbar&&!artwork.available()&&!scrolling;
        const auto pages=std::max<std::size_t>(1,(item_count+per_page-1)/per_page);
        page=std::min(page,pages-1);
        const auto begin=page*per_page,end=std::min(item_count,begin+per_page);
        // Keep each entry in its existing column as the list moves between pages.
        const auto row_count=(item_count/per_page)*list_height+std::min(item_count%per_page,list_height);
        const auto last_scroll_row=scrolling?row_count-list_height:0;
        scroll_row=std::min(scroll_row,last_scroll_row);
        const auto first_row=scrolling?scroll_row:page*list_height;
        const auto shift_scroll=[&](bool forward,std::size_t distance){
            scroll_row=forward?std::min(scroll_row+distance,last_scroll_row):scroll_row-std::min(scroll_row,distance);
        };
        const auto list_cell=[&](std::size_t index,std::size_t limit){
            const bool numbered=index<shown.entries.size();
            auto key=numbered?std::to_string(shown.entries[index].number):std::string(1,commands->commands[index-shown.entries.size()].key);
            if (!root&&numbered&&key.size()==1) key.insert(0,1,' ');
            const auto title=numbered?shown.entries[index].title:commands->commands[index-shown.entries.size()].name;
            auto clipped=door_title(title,limit-key.size()-3);
            const auto label=qwk_cp437_to_utf8(clipped);
            auto row=key_row(key,label,ansi);
            if (native_lightbar&&highlighted&&numbered&&index==highlight) {
                row=menu_text_sgr(state->selected_foreground,state->selected_background)+"["+key+"] "+label+"\x1b[0m";
            }
            return std::pair{std::move(row),key.size()+3+clipped.size()};
        };
        bool igs_visible=false;
        const auto draw=[&](bool list_only){
            igs_visible=false;
            if(confirming_logoff){
                auto rows=ports.notifications?ports.notifications():std::vector<MenuTextRow>{};
                rows.push_back({MenuTextRole::feedback,"Logoff the BBS? [Y/n]"});
                return ports.write("\r\n"+render_menu_rows(rows,ansi,state->preferences.preferences,state->default_color));
            }
            if(!shown.has_hidden_entries && ports.show_igs_menu) {
                auto footer=ports.notifications?ports.notifications():std::vector<MenuTextRow>{};
                if(!feedback.empty())footer.push_back({MenuTextRole::feedback,feedback});
                footer.push_back({MenuTextRole::status,"Time left: "+door_minutes(state->context.time_left)});
                if(pages>1)footer.push_back({MenuTextRole::status,"Page "+std::to_string(page+1)+
                    "/"+std::to_string(pages)+"   Enter for more  P previous"});
                footer.push_back({MenuTextRole::prompt,"Command [Door # X Q G /G]? ",true});
                if(const auto shown_igs=ports.show_igs_menu(request,footer)) {
                    igs_visible=*shown_igs;
                    return *shown_igs;
                }
            }
            std::vector<std::string> lines;
            std::string heading;
            if(artwork.available()){
                if(!ports.write(ansi?"\x1b[0m\x1b[2J\x1b[H":"\r\n"))return false;
                auto program=artwork.program->terminal_program;
                for(auto& op:program.operations)if(op.kind==TerminalDisplayOperationKind::paging_newline)op.kind=TerminalDisplayOperationKind::logical_newline;
                if(!ports.display(program)||!ports.write("\r\n"))return false;
            }else{
                heading=door_heading(category,ansi,width);
                for(auto row_index=first_row;row_index<std::min(first_row+list_height,row_count);++row_index){
                    const auto block=(row_index/list_height)*per_page;
                    const auto i=block+row_index%list_height;
                    auto [row,used]=list_cell(i,two_columns?column_start-2:width);
                    if(two_columns&&i+list_height<std::min(block+per_page,item_count)) {
                        row+=std::string(column_start-used,' ')+list_cell(i+list_height,width-column_start).first;
                    }
                    lines.push_back(std::move(row));
                }
                if(lines.empty()) lines.push_back("No Doors are available.");
            }
            std::string footer_text;
            // Use the list's blank separator for Door feedback in a full-height frame.
            if(!scrolling||feedback.empty())footer_text="\r\n";
            if(!feedback.empty()) footer_text+=system_menu_text(scrolling?qwk_cp437_to_utf8(door_title(feedback,width)):feedback,ansi)+"\r\n";
            if(ports.notifications) footer_text+=render_menu_rows(ports.notifications(),ansi,state->preferences.preferences,state->default_color);
            if(root) footer_text+=key_row("X","Door Bulletins",ansi)+"\r\n";
            const auto quit_label=path.size()>2?"Back to "+path[path.size()-2].name:root?std::string("Main Menu"):"Door Menu";
            if(width>=62) {
                const std::string_view goodbye=root?"Goodbye":"Goodbye and Logoff";
                const auto label=qwk_cp437_to_utf8(door_title(quit_label,width-goodbye.size()-29));
                footer_text+=key_row("Q",label,ansi)+"  "+key_row("G",goodbye,ansi)+"  "+key_row("/G","Quick Goodbye",ansi);
            }else{
                footer_text+=key_row("Q","Back",ansi)+" "+key_row("G","Goodbye",ansi)+" "+key_row("/G","Quick",ansi);
            }
            footer_text+="\r\n\r\n";
            const auto minutes=door_minutes(state->context.time_on);
            const auto time="You have been on "+minutes+(minutes=="1"?" minute with ":" minutes with ")+door_minutes(state->context.time_left)+" remaining.";
            const std::string navigation=scrolling?" Arrows PgUp/PgDn":
                std::string(page+1<pages?"  Enter for more":"")+(page>0?"  P previous":"");
            const auto command_keys=door_choices(shown,*commands,scrolling?0:begin,scrolling?item_count:end);
            auto prompt=state->compact_footer?std::string("Command: "):"ENTER COMMAND - ["+command_keys+"]? ";
            if(prompt.size()+navigation.size()>width) prompt="Command [Door # X Q G /G]? ";
            if(prompt.size()+navigation.size()>width) prompt="Command? ";
            prompt+=navigation;
            if(!navigation.empty())prompt+=' ';
            if(prompt.size()>width)prompt.resize(width);
            std::vector<MenuTextRow> footer;
            if(!state->compact_footer)footer.push_back({MenuTextRole::status,time.substr(0,width),true});
            footer.push_back({MenuTextRole::prompt,std::move(prompt),true});
            const auto input_color=ansi?menu_text_sgr(state->input_color):std::string{};
            // A time change can wait for the next full draw during ANSI scrolling.
            auto footer_signature=scrolling?footer_text+footer.back().text:std::string{};
            footer_text+=render_menu_rows(footer,ansi,state->preferences.preferences,state->default_color)+input_color;
            if(artwork.available())return ports.write(footer_text);
            if(!scrolling)footer_signature=footer_text;
            const auto frame_height=lines.size()+3+static_cast<std::size_t>(std::count(footer_text.begin(),footer_text.end(),'\n'));
            if(ansi&&list_only&&frame_height<=state->rows&&heading==last_heading&&footer_signature==last_footer&&lines.size()==last_list.size()){
                std::string changes;
                for(std::size_t i=0;i<lines.size();++i)if(lines[i]!=last_list[i]){
                    changes+="\x1b["+std::to_string(i+3)+";1H"+lines[i]+"\x1b[0m\x1b[K";
                }
                last_list=std::move(lines);
                return changes.empty()||ports.write("\x1b[s"+changes+"\x1b[u"+input_color);
            }
            auto output=(ansi?"\x1b[0m\x1b[2J\x1b[H":"\r\n")+heading+"\r\n\r\n";
            for(const auto& line:lines)output+=line+"\r\n";
            last_list=std::move(lines);last_heading=std::move(heading);
            last_footer=frame_height<=state->rows?std::move(footer_signature):std::string{};
            return ports.write(output+footer_text);
        };
        input.reset(confirming_logoff||state->preferences.preferences.hotkey,!confirming_logoff,
            !confirming_logoff,native_lightbar&&!confirming_logoff);
        if(!draw(std::exchange(update_list,false)))return {};
        if(igs_visible && native_lightbar)input.reset(state->preferences.preferences.hotkey,true,true,false);
        if(scrolling&&!confirming_logoff)input.enable_page_keys();
        std::vector<unsigned> numbers;for(const auto& e:shown.entries)numbers.push_back(e.number);
        input.numeric_choices(std::move(numbers));
        const auto choice=ports.read(input,[&]{return draw(false);});if(!choice)return {};
        if(confirming_logoff){
            const auto latest=ports.snapshot();if(!latest||!p.actor())return {};
            if(latest->access.security_level!=state->access.security_level||
               latest->access.sysop_authorized!=state->access.sysop_authorized||
               latest->access.revision!=state->access.revision||
               latest->configuration_revision!=state->configuration_revision||
               latest->preferences.revision!=state->preferences.revision){
                confirming_logoff=false;feedback="Settings or access changed. Please choose again.";continue;
            }
            if(choice->kind==MenuInputKind::back||(choice->kind==MenuInputKind::command&&choice->value=='N')){
                // Keep N's trailing-Enter suppression when resuming this exact
                // Door path/page/highlight; Enter must not become Back.
                confirming_logoff=false;feedback.clear();continue;
            }
            if(choice->kind==MenuInputKind::redraw||(choice->kind==MenuInputKind::command&&choice->value=='Y'))
                return DoorMenuExit::confirmed_goodbye;
            continue;
        }
        if(choice->kind==MenuInputKind::quick_goodbye)return DoorMenuExit::quick_goodbye;
        if(choice->kind==MenuInputKind::back){if(root)return DoorMenuExit::main_menu;path.pop_back();page=scroll_row=highlight=0;highlighted=false;continue;}
        if(choice->kind==MenuInputKind::redraw){
            if(scrolling)shift_scroll(true,list_height);
            else if(page+1<pages){++page;highlighted=false;}
            feedback.clear();
            continue;
        }
        if(scrolling){
            const auto key=choice->kind;
            const bool single_row=key==MenuInputKind::up||key==MenuInputKind::down;
            if(single_row||key==MenuInputKind::page_up||key==MenuInputKind::page_down){
                shift_scroll(key==MenuInputKind::down||key==MenuInputKind::page_down,single_row?1:list_height);
                update_list=true;
                continue;
            }
        }
        if(native_lightbar&&(choice->kind==MenuInputKind::up||choice->kind==MenuInputKind::down)){
            if(begin<shown.entries.size()){
                if(!highlighted){highlight=begin;highlighted=true;}
                else if(choice->kind==MenuInputKind::up)highlight=highlight?highlight-1:shown.entries.size()-1;
                else highlight=(highlight+1)%shown.entries.size();
                const auto next_page=highlight/per_page;
                update_list=next_page==page;
                page=next_page;
            }
            continue;
        }
        if(choice->kind==MenuInputKind::command){
            // Reserved at every level, including custom art and an empty root.
            // Returning leaves the invoker's path, page and highlight intact.
            if(choice->value=='X'){
                if(!run_door_bulletin_session(p.storage,ports,p.actor,p.bulletin_refresh,&input))return {};
                if(ports.menu_entered)ports.menu_entered(MenuId::doors);
                continue;
            }
            const auto custom=std::find_if(commands->commands.begin(),commands->commands.end(),[&](const auto& command){return static_cast<unsigned char>(command.key)==choice->value;});
            if(custom!=commands->commands.end()&&ports.door_command){
                const auto result=ports.door_command({MenuId::doors,custom->key,commands->revision,commands->door_revision});if(!result)return {};
                feedback=*result;input.discard_pending();if(ports.menu_entered)ports.menu_entered(MenuId::doors);continue;
            }
            switch(choice->value){
            case 'Q':if(root)return DoorMenuExit::main_menu;path.pop_back();page=scroll_row=highlight=0;highlighted=false;feedback.clear();continue;
            case 'G':confirming_logoff=true;input.completed_action();continue;
            case 'N':if(scrolling)shift_scroll(true,list_height);else if(page+1<pages)++page;highlighted=false;continue;
            case 'P':if(scrolling)shift_scroll(false,list_height);else if(page)--page;highlighted=false;continue;
            case 'R':feedback.clear();continue;
            default:feedback="Choose a listed number or command.";continue;
        }}
        unsigned number{};
        if(choice->kind==MenuInputKind::number)number=choice->value;
        else if(native_lightbar&&choice->kind==MenuInputKind::activate&&highlighted&&highlight<shown.entries.size())number=shown.entries[highlight].number;
        if(!number||number>99){feedback="Choose a listed number or command.";continue;}
        const auto current_actor=p.actor();if(!current_actor)return {};
        const auto current=p.storage.door_menu(*current_actor,path.back().id);
        if(!current||!current.value||current.value->revision!=shown.revision){feedback="Door settings changed. Review the refreshed menu and choose again.";continue;}
        const auto found=std::find_if(current.value->entries.begin(),current.value->entries.end(),[number](const auto& e){return e.number==number;});
        if(found==current.value->entries.end()){feedback="That entry is unavailable.";continue;}
        if(found->kind==DoorEntryKind::submenu){
            if(path.size()>=3){feedback="That entry is unavailable.";continue;}
            const auto child=p.storage.door_menu(*current_actor,found->target);if(!child||!child.value){feedback=child.status.code==StorageErrorCode::permission_denied?"You do not have security clearance to enter this category.":"That menu is unavailable.";continue;}
            path.push_back(child.value->menu);page=scroll_row=highlight=0;highlighted=false;feedback.clear();continue;
        }
        const auto launch=p.storage.door_launch(*current_actor,{path.back().id,static_cast<std::uint8_t>(number),shown.revision});
        if(!launch||!launch.value){feedback=launch.status.code==StorageErrorCode::permission_denied?"You do not have security clearance to run this Door.":"Door settings changed or access is no longer available. Choose again.";continue;}
        state=ports.snapshot();if(!state)return {};
        auto pre=door_art(*state,TrustedDisplayIdentity::door_prelaunch,launch.value->door.id);pre.context.door_name=launch.value->door.name;pre.context.door_number=std::to_string(launch.value->door.id);pre.context.door_menu=breadcrumb;
        const auto igs=ports.show_igs_page?ports.show_igs_page(pre,true):std::nullopt;
        if(igs && !*igs)return {};
        const auto display=igs?TrustedDisplaySelectionResult{}:ports.artwork(pre);if(display.available()){
            auto program=display.program->terminal_program;
            for(auto& op:program.operations)if(op.kind==TerminalDisplayOperationKind::paging_newline)op.kind=TerminalDisplayOperationKind::logical_newline;
            if(!ports.display(program))return {};
        }
        const auto outcome=p.launch(*launch.value);if(!outcome)return {};
        switch(*outcome){case DoorEnd::caller_disconnected:case DoorEnd::game_disconnect:case DoorEnd::shutdown:case DoorEnd::authority_lost:case DoorEnd::calling_time:case DoorEnd::inactivity:return {};default:break;}
        feedback=*outcome==DoorEnd::busy?"This Door is busy. Try again after the current caller finishes.":
#if defined(__FreeBSD__)
            *outcome==DoorEnd::unavailable&&launch.value->door.program.type==DoorProgramType::dos?"The FreeBSD DOS door component is missing.":
#endif
            *outcome==DoorEnd::unavailable&&launch.value->door.program.binary_io?"This Door requires Telnet BINARY in both directions.":
            *outcome==DoorEnd::unavailable?"This Door's program support is unavailable on this host.":
            *outcome==DoorEnd::launch_failed?"The Door could not be started. You are back in "+path.back().name+".":
            *outcome==DoorEnd::returned||*outcome==DoorEnd::escaped||*outcome==DoorEnd::operator_terminated?"Returned from "+launch.value->door.name+".":"The Door session ended. You are back in "+path.back().name+".";
        // Deliberately retain the exact path/page and launching Menu ID.
    }
}
bool run_door_events(const DoorSessionPorts& ports,DoorAutomaticEvent event){
    if(event==DoorAutomaticEvent::none||!ports.actor||!ports.launch)return false;
    const auto actor=ports.actor();if(!actor)return false;const auto candidates=ports.storage.door_events(*actor,event);
    if(!candidates||!candidates.value){if(ports.event_outcome)ports.event_outcome(0,event,DoorEnd::launch_failed);return true;}
    for(const auto id:candidates.value->doors){
        const auto current=ports.actor();if(!current)return false;
        const auto launch=ports.storage.door_event_launch(*current,{id,event,candidates.value->revision});
        if(!launch||!launch.value){if(ports.event_outcome)ports.event_outcome(id,event,DoorEnd::launch_failed);continue;}
        const auto result=ports.launch(*launch.value);if(!result)return false;if(ports.event_outcome)ports.event_outcome(id,event,*result);
        switch(*result){case DoorEnd::caller_disconnected:case DoorEnd::game_disconnect:case DoorEnd::shutdown:case DoorEnd::authority_lost:case DoorEnd::calling_time:case DoorEnd::inactivity:return false;default:break;}
    }return true;
}
} // namespace sfx::application
