#include "update_alerts.hpp"
#include "botgate_https.hpp"
#include "../product_version.h"

#include <array>
#include <charconv>
#include <mutex>
#include <optional>
#include <nlohmann/json.hpp>

namespace sfx::apps::runtime::updates {
namespace {
using Version=std::array<unsigned,7>;
constexpr char releases[]="https://api.github.com/repos/xbit44/spitfire-x-bbs/releases?per_page=100";
constexpr char release_page[]="https://github.com/xbit44/spitfire-x-bbs/releases/tag/";

bool number(std::string_view& text,unsigned& value) {
    if(text.empty())return false;
    const auto end=text.data()+text.size();
    const auto parsed=std::from_chars(text.data(),end,value);
    if(parsed.ec!=std::errc{})return false;
    text.remove_prefix(static_cast<std::size_t>(parsed.ptr-text.data()));
    return true;
}

std::optional<Version> version(std::string_view tag) {
    if(tag.empty()||tag.size()>64)return {};
    if(tag.front()=='v')tag.remove_prefix(1);
    Version result{};
    for(unsigned index=0;index<3;++index) {
        if(!number(tag,result[index]))return {};
        if(index<2) {
            if(tag.empty()||tag.front()!='.')return {};
            tag.remove_prefix(1);
        }
    }
    result[3]=3;
    result[5]=1;
    if(tag.empty())return result;
    if(tag.front()=='-')tag.remove_prefix(1);
    if(tag.substr(0,6)=="alpha."){result[3]=0;tag.remove_prefix(6);}
    else if(tag.substr(0,5)=="beta."){result[3]=1;tag.remove_prefix(5);}
    else if(tag.substr(0,2)=="rc"){result[3]=2;tag.remove_prefix(2);}
    else if(!tag.empty()&&tag.front()=='a'){result[3]=0;tag.remove_prefix(1);}
    else if(!tag.empty()&&tag.front()=='b'){result[3]=1;tag.remove_prefix(1);}
    else return {};
    if(!number(tag,result[4]))return {};
    if(tag.empty())return result;
    if(result[3]>1||tag.substr(0,3)!="-rc")return {};
    tag.remove_prefix(3);
    result[5]=0;
    if(!number(tag,result[6])||!tag.empty())return {};
    return result;
}
}

Result compare(std::string_view installed,std::string_view json) {
    try {
        const auto current=version(installed);
        if(!current)return {};
        const auto feed=nlohmann::json::parse(json,nullptr,false);
        if(!feed.is_array())return {};
        Result result;
        std::optional<Version> latest;
        for(const auto& row:feed) {
            if(!row.is_object())continue;
            const auto draft=row.find("draft");
            const auto tag=row.find("tag_name");
            if(draft==row.end()||!draft->is_boolean()||draft->get<bool>()||
                tag==row.end()||!tag->is_string())continue;
            const auto& name=tag->get_ref<const std::string&>();
            const auto available=version(name);
            if(!available||(latest&&*available<=*latest))continue;
            latest=available;
            result.latest=name.front()=='v'?name.substr(1):name;
            result.release_url=std::string(release_page)+name;
        }
        if(!latest)return {};
        result.status=*latest==*current?Status::current:
            *latest>*current?Status::available:Status::newer_build;
        return result;
    } catch(...) {return {};}
}

Result check(const std::atomic<bool>& stopping) {
    static std::mutex request_mutex;
    std::unique_lock lock(request_mutex,std::try_to_lock);
    if(!lock.owns_lock())return {};
    try {
        const auto response=https::get(releases,stopping,{},nullptr,{4u*1024u*1024u,8000,"Spitfire-X Update Check"});
        return response.bytes?compare(SFX_PRODUCT_VERSION_SHORT_STRING,*response.bytes):Result{};
    } catch(...) {return {};}
}
}
