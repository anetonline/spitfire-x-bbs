#include "sfx/application/message_selection.hpp"
#include "sfx/application/message_presentation.hpp"
#include "sfx/application/menu.hpp"
#include "sfx/application/message_editor.hpp"
#include <algorithm>
#include <charconv>
#include <utility>

namespace sfx::application {
namespace {
bool ok(TerminalOutcome o){return o==TerminalOutcome::completed || o==TerminalOutcome::empty;}
bool message(const MessageSelectionPorts& p,std::string text){
    if(p.columns)text=wrap_message_prompt(text,p.columns(),0);
    return present_message_text(p.terminal,"message.selection.feedback",text);
}
std::optional<std::size_t> index(std::string_view s){std::size_t n{};const auto r=std::from_chars(s.data(),s.data()+s.size(),n);if(r.ec!=std::errc{} || r.ptr!=s.data()+s.size() || !n)return {};return n;}
bool quit(const TerminalInputResult& input){return input.outcome==TerminalOutcome::cancelled || input.outcome==TerminalOutcome::empty || input.value=="Q" || input.value=="q";}

using CatalogRows=std::vector<std::pair<std::string,std::string>>;

std::optional<TerminalInputResult> choose_catalog_lightbar(const MessageSelectionPorts& p,
    std::string_view title,const CatalogRows& entries,bool more) {
    if(!p.lightbar || !p.write || !p.byte || !p.columns || !p.rows || !p.lightbar() ||
       p.columns()<80 || p.rows()<24 || entries.empty())return {};
    const auto tidy=[](std::string text,std::size_t width){
        for(auto& c:text)if(static_cast<unsigned char>(c)<32 || c==127)c=' ';
        if(text.size()>width)text.resize(width);
        return text;
    };
    if(p.terminal.clear_screen()!=TerminalOutcome::completed)
        return TerminalInputResult{TerminalOutcome::output_failure,{}};
    const auto at=[](std::size_t line){return "\x1b["+std::to_string(line)+";1H";};
    const auto prompt=more?"Up/Down, Enter select, [N] Next page, [L] Numbers, [Q] Cancel":
        "Up/Down, Enter select, [L] Numbers, [Q] Cancel";
    const auto width=std::min<std::size_t>(79,p.columns()-1);
    const auto footer=entries.size()+3;
    if(!p.write(at(1)+system_menu_text(tidy(std::string(title),width),true)+at(footer)+prompt))
        return TerminalInputResult{TerminalOutcome::output_failure,{}};
    std::size_t selected{};
    const auto row=[&](std::size_t i,bool active){
        auto text=tidy(entries[i].first+". "+entries[i].second,width);
        if(active)text.resize(width,' ');
        return at(i+2)+(active?"\x1b[0;30;47m":"\x1b[0;37;40m")+text+"\x1b[0m\x1b[K";
    };
    std::string output;
    for(std::size_t i=0;i<entries.size();++i)output+=row(i,i==selected);
    const auto leave=[&](TerminalInputResult result)->std::optional<TerminalInputResult>{
        if(!p.write("\x1b[0m\r\n"))return TerminalInputResult{TerminalOutcome::output_failure,{}};
        return result;
    };
    MessageEditorKeyDecoder decoder;
    for(;;){
        if(!output.empty() &&
           !p.write(std::exchange(output,{})+at(footer)+"\x1b["+std::to_string(std::char_traits<char>::length(prompt)+1)+"G"))
            return TerminalInputResult{TerminalOutcome::output_failure,{}};
        const auto byte=p.byte();
        if(!byte.byte && byte.outcome!=TerminalOutcome::timed_out)
            return TerminalInputResult{byte.outcome,{}};
        const auto input=byte.byte?decoder.feed(*byte.byte):decoder.idle();
        if(input && input->command==MessageEditorCommand::actions)
            return leave({TerminalOutcome::cancelled,{}});
        if(!p.lightbar() || p.columns()<80 || p.rows()<=footer){
            if(!p.write("\x1b[0m\r\n"))return TerminalInputResult{TerminalOutcome::output_failure,{}};
            return {};
        }
        if(!input || !input->event)continue;
        const auto key=*input->event;
        if(key.key==MessageEditorKey::enter){
            if(p.accepted_key)p.accepted_key(key.byte=='\r');
            return leave({TerminalOutcome::completed,entries[selected].first});
        }
        if(key.key==MessageEditorKey::text){
            if(key.byte=='L' || key.byte=='l')return {};
            if(key.byte=='N' || key.byte=='n'){
                if(more)return leave({TerminalOutcome::completed,"N"});
            }
            if(key.byte=='Q' || key.byte=='q')return leave({TerminalOutcome::cancelled,{}});
        }
        const auto previous=selected;
        if(key.key==MessageEditorKey::up && selected)--selected;
        if(key.key==MessageEditorKey::down && selected+1<entries.size())++selected;
        if(previous!=selected)output=row(previous,false)+row(selected,true);
    }
}
}
StorageResult<std::optional<MessageAreaSelection>> first_local_message_echo(IMessageStorage& store,const MessageActor& actor){
    MessageCatalogCursor group_cursor;
    for(;;){
        const auto groups=store.message_group_page(actor,group_cursor);if(!groups || !groups.value)return {groups.status,{}};
        for(const auto& group:groups.value->entries){
            MessageCatalogCursor echo_cursor;echo_cursor.configuration_revision=groups.value->configuration_revision;echo_cursor.page_size=1;
            const auto echoes=store.local_echo_page(actor,group.id,echo_cursor);if(!echoes || !echoes.value)return {echoes.status,{}};
            if(!echoes.value->entries.empty())return {StorageStatus::success(),std::optional<MessageAreaSelection>{MessageAreaSelection{group,echoes.value->entries.front(),groups.value->configuration_revision}}};
        }
        if(!groups.value->next)return {StorageStatus::success(),std::optional<MessageAreaSelection>{}};
        group_cursor=*groups.value->next;
    }
}
MessageAreaSelectionResult select_local_message_echo(const MessageSelectionPorts& p){
    if(!p.actor || !p.page_size || p.page_size>kMessagePageMaximum)return {MessageSelectionOutcome::failed,{}};
    const auto page_size=[&](unsigned reserved){
        const auto rows=p.rows?p.rows():24U;
        return std::min(p.page_size,static_cast<std::size_t>(rows>reserved?rows-reserved:1));
    };
    MessageCatalogCursor group_cursor;group_cursor.page_size=page_size(5);
    std::string group_feedback;
    for(;;){
        auto actor=p.actor();if(!actor)return {MessageSelectionOutcome::failed,{}};
        const auto groups=p.storage.message_group_page(*actor,group_cursor);
        if(!groups || !groups.value){message(p,"Group selection changed or is unavailable. Please choose again.");return {};}
        if(groups.value->entries.empty() && !groups.value->next){message(p,"No accessible message groups.");return {};}
        CatalogRows group_rows;
        for(std::size_t i=0;i<groups.value->entries.size();++i)
            group_rows.emplace_back(std::to_string(i+1),groups.value->entries[i].name);
        auto group_pick=choose_catalog_lightbar(p,">>>>> MESSAGE GROUPS <<<<<",
            group_rows,groups.value->next.has_value());
        if(!group_pick){
            if(p.terminal.clear_screen()!=TerminalOutcome::completed ||
               p.terminal.present({"message.selection.heading",">>>>> MESSAGE GROUPS <<<<<\r\n"})!=TerminalOutcome::completed)
                return {MessageSelectionOutcome::failed,{}};
            for(const auto& [number,name]:group_rows)
                if(!message(p,number+". "+name))return {MessageSelectionOutcome::failed,{}};
            if(!group_feedback.empty() && !message(p,std::exchange(group_feedback,{})))return {MessageSelectionOutcome::failed,{}};
            group_pick=p.terminal.read_visible({"message.group.choose",
                groups.value->next?"Group number, [N] Next, [Q]/Escape cancel: ":"Group number, [Q]/Escape cancel: ",
                8,EmptyInputPolicy::use_default,{}});
        }
        const auto& input=*group_pick;
        if(quit(input))return {};
        if(!ok(input.outcome))return {MessageSelectionOutcome::failed,{}};
        if(input.value=="N" || input.value=="n"){if(groups.value->next)group_cursor=*groups.value->next;else group_feedback="No further group page.";continue;}
        const auto chosen=index(input.value);if(!chosen || *chosen>groups.value->entries.size()){group_feedback="Choose a listed group number.";continue;}
        const auto group=groups.value->entries[*chosen-1];MessageCatalogCursor echo_cursor;echo_cursor.configuration_revision=groups.value->configuration_revision;echo_cursor.page_size=page_size(6);
        std::string echo_feedback;
        for(;;){
            actor=p.actor();if(!actor)return {MessageSelectionOutcome::failed,{}};
            const auto echoes=p.storage.local_echo_page(*actor,group.id,echo_cursor);
            if(!echoes || !echoes.value){message(p,"Conference selection changed or is unavailable. Original selection retained.");return {};}
            CatalogRows echo_rows;
            for(const auto& echo:echoes.value->entries)
                echo_rows.emplace_back(std::to_string(echo.conference_number),echo.name);
            auto echo_pick=choose_catalog_lightbar(p,"Message Conferences / "+group.name,
                echo_rows,echoes.value->next.has_value());
            if(!echo_pick){
                if(p.terminal.clear_screen()!=TerminalOutcome::completed ||
                   p.terminal.present({"message.selection.heading",">>>>> MESSAGE CONFERENCES <<<<<\r\n"})!=TerminalOutcome::completed ||
                   !message(p,"GROUP: "+group.name))return {MessageSelectionOutcome::failed,{}};
                for(const auto& [number,name]:echo_rows)
                    if(!message(p,number+". "+name))return {MessageSelectionOutcome::failed,{}};
                if(echo_rows.empty() && !message(p,"No accessible conferences in this group."))return {MessageSelectionOutcome::failed,{}};
                if(!echo_feedback.empty() && !message(p,std::exchange(echo_feedback,{})))return {MessageSelectionOutcome::failed,{}};
                echo_pick=p.terminal.read_visible({"message.echo.choose",
                    echoes.value->next?"Conference number, [N] Next, [Q]/Escape cancel: ":"Conference number, [Q]/Escape cancel: ",
                    8,EmptyInputPolicy::use_default,{}});
            }
            const auto& response=*echo_pick;
            if(quit(response))return {};
            if(!ok(response.outcome))return {MessageSelectionOutcome::failed,{}};
            if(response.value=="N" || response.value=="n"){if(echoes.value->next)echo_cursor=*echoes.value->next;else echo_feedback="No further conference page.";continue;}
            const auto number=index(response.value);const auto selected=std::find_if(echoes.value->entries.begin(),echoes.value->entries.end(),[&](const LocalEcho& echo){return number && echo.conference_number==*number;});
            if(selected==echoes.value->entries.end()){echo_feedback="Choose a listed conference number.";continue;}
            actor=p.actor();if(!actor)return {MessageSelectionOutcome::failed,{}};
            echo_cursor.configuration_revision=echoes.value->configuration_revision;
            const auto current=p.storage.local_echo_page(*actor,group.id,echo_cursor);
            if(!current || !current.value || std::none_of(current.value->entries.begin(),current.value->entries.end(),[&](const LocalEcho& echo){return echo.id==selected->id && echo.revision==selected->revision;})){
                message(p,"Selection changed; original group/conference retained. Choose again.");return {};
            }
            return {MessageSelectionOutcome::selected,MessageAreaSelection{group,*selected,echoes.value->configuration_revision}};
        }
    }
}
MessageRecipientSelectionResult select_local_message_recipient(const MessageSelectionPorts& p,bool complete_name){
    const auto input=p.terminal.read_visible({"message.recipient.name",complete_name?"Enter complete name to search for: ":"Caller name ([Q]/Escape cancels): ",kAccountNameMaximum,EmptyInputPolicy::use_default,{}});
    if(quit(input))return {};
    if(!ok(input.outcome))return {MessageSelectionOutcome::failed,{}};
    std::optional<MessageRecipient> after;
    for(;;){
        const auto actor=p.actor();if(!actor)return {MessageSelectionOutcome::failed,{}};
        const auto page=p.storage.resolve_message_recipient(*actor,input.value,after,true);
        if(!page || !page.value){message(p,"Recipient selection is unavailable.");return {};}
        for(const auto& recipient:page.value->entries){
            if(complete_name){auto name=recipient.name,query=input.value;const auto fold=[](std::string& s){for(auto& c:s)if(c>='A' && c<='Z')c=static_cast<char>(c+32);};fold(name);fold(query);if(name!=query)continue;}
            if(!message(p,"Caller: "+recipient.name))return {MessageSelectionOutcome::failed,{}};
            const auto confirm=p.terminal.read_key({"message.recipient.confirm","Correct caller? [Y]es [N]o [Q]uit: ",{'Y','N','Q'},'N'});
            if(confirm.outcome==TerminalOutcome::cancelled || confirm.key=='Q')return {};
            if(!confirm.has_key())return {MessageSelectionOutcome::failed,{}};
            if(confirm.key=='Y'){
                const auto current_actor=p.actor();if(!current_actor)return {MessageSelectionOutcome::failed,{}};
                const auto current=p.storage.resolve_message_recipient(*current_actor,std::to_string(recipient.account),{});
                if(!current || !current.value || current.value->entries.size()!=1 || current.value->entries.front().revision!=recipient.revision || current.value->entries.front().name!=recipient.name){message(p,"Caller changed or became unavailable; choose again.");return {};}
                return {MessageSelectionOutcome::selected,recipient};
            }
        }
        if(!page.value->next_after){
            if(!message(p,"No such user in the caller database"))return {MessageSelectionOutcome::failed,{}};
            // This response must remain visible until Enter, not disappear into
            // the outer Message Menu redraw. Other keys and Escape do not ack it.
            for(;;){
                const auto acknowledgment=p.terminal.read_visible({"message.recipient.absent.enter","<enter>",1,EmptyInputPolicy::use_default,{},true});
                if(acknowledgment.outcome==TerminalOutcome::empty ||
                    (acknowledgment.outcome==TerminalOutcome::completed && acknowledgment.value.empty()))return {};
                if(acknowledgment.outcome!=TerminalOutcome::completed && acknowledgment.outcome!=TerminalOutcome::cancelled)
                    return {MessageSelectionOutcome::failed,{}};
            }
        }
        after=page.value->next_after;
    }
}
} // namespace sfx::application
