#pragma once

#include "sfx/application/display.hpp"

#include <filesystem>

namespace sfx::application {

struct BulletinImage {
    std::optional<std::int64_t> modified;
    TerminalDisplayProgram program;
};

bool is_bulletin_image_name(std::string_view filename) noexcept;
bool is_jxl_display_name(std::string_view filename) noexcept;
inline constexpr std::size_t maximum_jpeg_source_bytes = 16U * 1024U * 1024U;
std::optional<TerminalDisplayProgram> fit_jpeg_for_jxl(std::string_view source,
    unsigned columns, unsigned rows, const std::filesystem::path& cache_directory,
    const std::filesystem::path& configuration);
inline constexpr std::size_t maximum_jxl_source_bytes = 512U * 1024U;
TerminalDisplayProgram jxl_still_program(std::string bytes);
bool valid_jxl_display(std::string_view bytes) noexcept;
std::size_t jxl_display_output_size(std::size_t source_bytes) noexcept;
std::string jxl_display_transfer(std::string_view bytes, bool position_prompt = true);

inline constexpr unsigned apc_footer_rows = 4;
inline constexpr unsigned apc_art_width = 640;
inline constexpr unsigned apc_art_height = (29 - apc_footer_rows) * 16;
inline constexpr std::size_t maximum_apc_png_bytes = 2U * 1024U * 1024U;
std::string fit_png_for_apc(std::string_view source, const std::filesystem::path& cache_directory);
std::optional<BulletinImage> read_jxl_display(ITrustedDisplayAssetReader& reader,
    std::string_view leaf, ICallerTerminal* terminal);
// APC has already negotiated JPEG XL. Listing can inspect a JPEG without encoding it.
std::optional<BulletinImage> read_apc_bulletin_jpeg(ITrustedDisplayAssetReader& reader,
    unsigned number, const std::filesystem::path& cache_directory,
    const std::filesystem::path& configuration, bool prepare);
std::optional<BulletinImage> read_bulletin_jxl(ITrustedDisplayAssetReader& reader,
    unsigned number, ICallerTerminal& terminal, unsigned columns, unsigned rows,
    const std::filesystem::path& cache_directory,
    const std::filesystem::path& configuration = {});
std::size_t bulletin_image_source_limit(std::string_view filename) noexcept;
bool valid_sixel_image(std::string_view bytes) noexcept;
std::optional<BulletinImage> read_bulletin_image(ITrustedDisplayAssetReader& reader,
    unsigned number, unsigned columns, unsigned rows, bool prepare);

} // namespace sfx::application
