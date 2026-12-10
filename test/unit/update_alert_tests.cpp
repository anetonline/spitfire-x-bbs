#include "update_alerts.hpp"
#include <iostream>

int main() {
    using namespace sfx::apps::runtime::updates;
    constexpr auto releases=R"([
      {"draft":false,"tag_name":"v1.0.0b9"},
      {"draft":false,"tag_name":"v1.0.0b23","prerelease":true,"html_url":"https://example.invalid/"},
      {"draft":true,"tag_name":"v2.0.0"},
      {"draft":false,"tag_name":"v1.0.0b22"},
      {"draft":false,"tag_name":"v1.0.0b24/other"}
    ])";
    const auto update=compare("1.0.0b23-rc4",releases);
    if(update.status!=Status::available||update.latest!="1.0.0b23"||
        update.release_url!="https://github.com/xbit44/spitfire-x-bbs/releases/tag/v1.0.0b23")return 1;
    if(compare("1.0.0b23",releases).status!=Status::current)return 2;
    if(compare("1.0.0b24-rc1",releases).status!=Status::newer_build)return 3;
    if(compare("1.0.0b23","{}").status!=Status::unavailable||
        compare("1.0.0b23","[]").status!=Status::unavailable||
        compare("1.0.0b23","<html>").status!=Status::unavailable)return 4;
    if(compare("1.0.0b23",R"([{"draft":false,"tag_name":"v1.0.0"}])").status!=Status::available)return 5;
    std::cout<<"PASS release comparison, public betas, fixed release links, and failure handling\n";
}
