#include "sfx/platform/linux/bbs_time_zone_provider.hpp"
#include <cctz/time_zone.h>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <algorithm>
#include <mutex>

namespace sfx::platform::linux_host {
namespace {
std::mutex database_mutex;
bool database_ready{};
std::vector<std::string> zone_catalog;
constexpr std::pair<std::string_view,std::string_view> windows_zones[]={
#include "windows_zones.inc"
};
bool valid_name(std::string_view value) {
    return !value.empty()&&value.size()<=128&&value.front()!='/'&&value.find("..") == value.npos&&
        std::all_of(value.begin(),value.end(),[](unsigned char c){return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||
            (c>='0'&&c<='9')||c=='/'||c=='_'||c=='-'||c=='+';});
}
class Clock final:public application::IClock {
public:
    explicit Clock(std::int64_t value):value_(value){}
    std::int64_t unix_seconds() const noexcept override{return value_;}
    std::uint64_t monotonic_millis() const noexcept override{return 0;}
private:std::int64_t value_;
};
}
bool LinuxBbsTimeZoneRuleProvider::initialize(const std::filesystem::path&) noexcept {
    // Older service definitions pass a private database path. CCTZ now gets
    // timezone rules from the host's installed zoneinfo files.
    try {
        std::lock_guard<std::mutex> lock(database_mutex);
        if (database_ready) return true;
        const char* tzdir = std::getenv("TZDIR");
        const std::filesystem::path directory = tzdir && *tzdir ? tzdir : "/usr/share/zoneinfo";
        std::ifstream regions(directory / "zone.tab");
        if (!regions) return false;
        std::vector<std::string> names{"Etc/UTC"};
        std::string line;
        while (std::getline(regions, line)) {
            if (line.empty() || line.front() == '#') continue;
            const auto coordinates = line.find('\t');
            if (coordinates == line.npos) continue;
            const auto zone = line.find('\t', coordinates + 1);
            if (zone == line.npos) continue;
            const auto end = line.find('\t', zone + 1);
            const auto name = line.substr(zone + 1, end == line.npos ? end : end - zone - 1);
            if (valid_name(name)) names.push_back(name);
        }
        if (regions.bad() || names.size() < 2) return false;
        std::sort(names.begin(), names.end());
        names.erase(std::unique(names.begin(), names.end()), names.end());
        zone_catalog = std::move(names);
        database_ready = true;
        return true;
    } catch (...) {
        return false;
    }
}
std::unique_ptr<LinuxBbsTimeZoneRuleProvider> LinuxBbsTimeZoneRuleProvider::create(std::string_view zone) {
    try{
        if(zone.empty()||zone.size()>128)return {};
        std::string resolved(zone);
        for(const auto& mapping:windows_zones)if(mapping.first==zone){resolved=mapping.second;break;}
        if(!valid_name(resolved))return {};
        std::lock_guard<std::mutex> lock(database_mutex);if(!database_ready)return {};
        cctz::time_zone found;
        if (!cctz::load_time_zone(resolved, &found)) return {};
        return std::unique_ptr<LinuxBbsTimeZoneRuleProvider>(
            new LinuxBbsTimeZoneRuleProvider(std::string(zone), std::move(resolved)));
    }catch(...){return {};}
}
std::vector<std::string> LinuxBbsTimeZoneRuleProvider::available_zones() {
    std::lock_guard<std::mutex> lock(database_mutex);if(!database_ready)return {};
    return zone_catalog;
}
std::optional<std::string> LinuxBbsTimeZoneRuleProvider::windows_key_for_zone(std::string_view value) {
    const auto provider=create(value);if(!provider)return {};
    std::optional<std::string> result;
    for(const auto& mapping:windows_zones) {
        if(mapping.first==value)return std::string(mapping.first);
        if(mapping.second==provider->iana_zone()) {
            if(result&&*result!=mapping.first)return {};
            result=std::string(mapping.first);
        }
    }
    return result;
}
std::optional<std::int32_t> LinuxBbsTimeZoneRuleProvider::utc_offset_seconds(std::string_view key,std::int64_t utc) const {
    try{
        if(key!=configuration_.canonical_windows_registry_key||!application::valid_utc_seconds(utc))return {};
        cctz::time_zone zone;
        if (!cctz::load_time_zone(iana_zone_, &zone)) return {};
        const auto offset = zone.lookup(cctz::time_point<cctz::seconds>{cctz::seconds{utc}}).offset;
        if(offset < -86400 || offset > 86400)return {};
        return static_cast<std::int32_t>(offset);
    }catch(...){return {};}
}
std::optional<std::int64_t> next_bbs_maintenance_run(std::string_view zone,std::int64_t after,
    std::uint8_t hour,std::uint8_t minute,std::optional<std::uint8_t> weekday,std::int64_t consumed) noexcept {
    try{
        if(!application::valid_utc_seconds(after)||after<=0||consumed<0||hour>=24||minute>=60||(weekday&&*weekday>6))return {};
        auto provider=LinuxBbsTimeZoneRuleProvider::create(zone);if(!provider)return {};
        Clock clock(after);application::BbsLocalTimeAdapters local(provider->configuration(),*provider,clock);
        return application::next_bbs_calendar_run(local, after, hour, minute, weekday, consumed);
    }catch(...){}
    return {};
}
std::optional<std::int64_t> next_bbs_daily_run(std::string_view zone,std::int64_t after,std::uint8_t hour,std::uint8_t minute) noexcept {
    try {
        if (after <= 0 || hour >= 24 || minute >= 60 || !application::valid_utc_seconds(after)) return {};
        auto provider = LinuxBbsTimeZoneRuleProvider::create(zone);
        if (!provider) return {};
        Clock clock(after);
        application::BbsLocalTimeAdapters local(provider->configuration(), *provider, clock);
        auto next = after - after % 60 + 60;
        for (unsigned i = 0; i < 3U * 24U * 60U; ++i, next += 60) {
            const auto value = local.project_utc_seconds(next);
            if (!value) return {};
            if (value->hour == hour && value->minute == minute && value->second == 0) return next;
        }
    } catch (...) {
    }
    return {};
}
} // namespace sfx::platform::linux_host
