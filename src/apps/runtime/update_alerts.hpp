#pragma once

#include <atomic>
#include <string>
#include <string_view>

namespace sfx::apps::runtime::updates {
enum class Status { unavailable, current, available, newer_build };

struct Result {
    Status status{Status::unavailable};
    std::string latest;
    std::string release_url;
};

// Compare the installed version with published, versioned releases in the feed.
Result compare(std::string_view installed,std::string_view json);
Result check(const std::atomic<bool>& stopping);
}
