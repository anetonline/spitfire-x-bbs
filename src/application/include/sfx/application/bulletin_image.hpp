#pragma once

#include "sfx/application/display.hpp"

namespace sfx::application {

struct BulletinImage {
    std::optional<std::int64_t> modified;
    TerminalDisplayProgram program;
};

bool is_bulletin_image_name(std::string_view filename) noexcept;
std::size_t bulletin_image_source_limit(std::string_view filename) noexcept;
bool valid_sixel_image(std::string_view bytes) noexcept;
std::optional<BulletinImage> read_bulletin_image(ITrustedDisplayAssetReader& reader,
    unsigned number, unsigned columns, unsigned rows, bool prepare);

} // namespace sfx::application
