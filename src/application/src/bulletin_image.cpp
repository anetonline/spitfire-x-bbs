#include "sfx/application/bulletin_image.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <mutex>
#include <sodium.h>
#include <lib/jxl/enc_fast_lossless.h>

#define WUFFS_IMPLEMENTATION
#define WUFFS_CONFIG__MODULES
#define WUFFS_CONFIG__MODULE__BASE
#define WUFFS_CONFIG__MODULE__JPEG
#define WUFFS_CONFIG__MODULE__PNG
#define WUFFS_CONFIG__MODULE__GIF
#define WUFFS_CONFIG__MODULE__ADLER32
#define WUFFS_CONFIG__MODULE__CRC32
#define WUFFS_CONFIG__MODULE__DEFLATE
#define WUFFS_CONFIG__MODULE__LZW
#define WUFFS_CONFIG__MODULE__ZLIB
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <wuffs.c>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace sfx::application {
namespace {
constexpr unsigned canvas_limit = 1024;
constexpr std::string_view end_image{"\x1b\\"};
constexpr std::size_t maximum_raster_source_bytes = 2U * 1024U * 1024U;
constexpr std::string_view jxl_store{"\x1b_SyncTERM:C;S;"};
constexpr std::string_view jxl_draw{"\x1b_SyncTERM:C;DrawJXL;"};
constexpr std::string_view jxl_cache_prefix{"sfx-display-"};
constexpr std::string_view jxl_suffix{".jxl"};
// Leave two text rows below the image for the normal acknowledgement.
constexpr std::string_view jxl_prompt_position{"\x1b[999;1H\x1b[2A"};

enum class ImageFormat { sixel, jpeg, png, gif };

struct ImageExtension {
    std::string_view suffix;
    ImageFormat format;
};

constexpr std::array image_extensions{
    ImageExtension{".six", ImageFormat::sixel},
    ImageExtension{".jpg", ImageFormat::jpeg},
    ImageExtension{".jpeg", ImageFormat::jpeg},
    ImageExtension{".png", ImageFormat::png},
    ImageExtension{".gif", ImageFormat::gif},
};

bool digit(char ch) noexcept { return ch >= '0' && ch <= '9'; }

bool number(std::string_view& bytes, unsigned& value) noexcept {
    if (bytes.empty() || !digit(bytes.front())) return false;
    value = 0;
    do {
        value = value * 10 + static_cast<unsigned>(bytes.front() - '0');
        if (value > canvas_limit) return false;
        bytes.remove_prefix(1);
    } while (!bytes.empty() && digit(bytes.front()));
    return true;
}

unsigned parameters(std::string_view& bytes, std::array<unsigned, 5>& values) noexcept {
    unsigned count = 0;
    do {
        if (count == values.size() || !number(bytes, values[count++])) return 0;
        if (bytes.empty() || bytes.front() != ';') return count;
        bytes.remove_prefix(1);
    } while (true);
}

bool same_ascii(std::string_view a, std::string_view b) noexcept {
    const auto lower=[](char c){return c>='A' && c<='Z' ? c-'A'+'a' : c;};
    return a.size()==b.size() && std::equal(a.begin(),a.end(),b.begin(),
        [&](char x,char y){return lower(x)==lower(y);});
}

const ImageExtension* bulletin_image_extension(std::string_view filename) noexcept {
    const auto dot = filename.rfind('.');
    if (dot == filename.npos || dot < 7 || dot > 8 || !same_ascii(filename.substr(0, 6), "bullet"))
        return nullptr;
    const auto number = filename.substr(6, dot - 6);
    if (number.front() == '0' || !std::all_of(number.begin(), number.end(), digit)) return nullptr;
    const auto suffix = filename.substr(dot);
    const auto found = std::find_if(image_extensions.begin(), image_extensions.end(),
        [suffix](const ImageExtension& extension) { return same_ascii(suffix, extension.suffix); });
    return found == image_extensions.end() ? nullptr : &*found;
}

bool matches_format(std::string_view bytes, ImageFormat format) noexcept {
    switch (format) {
        case ImageFormat::sixel: return valid_sixel_image(bytes);
        case ImageFormat::jpeg: return bytes.substr(0, 2) == "\xff\xd8";
        case ImageFormat::png: return bytes.substr(0, 8) == "\x89PNG\r\n\x1a\n";
        case ImageFormat::gif: return bytes.substr(0, 6) == "GIF87a" || bytes.substr(0, 6) == "GIF89a";
    }
    return false;
}

wuffs_base__image_decoder* allocate_decoder(ImageFormat format) {
    switch (format) {
        case ImageFormat::jpeg: return wuffs_jpeg__decoder__alloc_as__wuffs_base__image_decoder();
        case ImageFormat::png: return wuffs_png__decoder__alloc_as__wuffs_base__image_decoder();
        case ImageFormat::gif: return wuffs_gif__decoder__alloc_as__wuffs_base__image_decoder();
        case ImageFormat::sixel: return nullptr;
    }
    return nullptr;
}

void emit_run(std::string& out, char value, unsigned copies) {
    if (copies >= 4) {
        out += '!';
        out += std::to_string(copies);
        out += value;
    } else out.append(copies, value);
}

using Rgb = std::array<std::uint8_t, 3>;

struct ImageSize {
    unsigned width{}, height{};
};

ImageSize fit_canvas(unsigned columns, unsigned rows) {
    return {std::clamp(columns, 40U, 80U) * 7U, (std::clamp(rows, 12U, 25U) - 3U) * 12U};
}

std::mutex raster_decoder_mutex;

constexpr unsigned default_jxl_height_percent = 84;
constexpr unsigned jxl_prompt_rows = 4;

std::string_view trim_ini(std::string_view text) noexcept {
    constexpr std::string_view whitespace = " \t\r";
    const auto first = text.find_first_not_of(whitespace);
    return first == text.npos ? std::string_view{} :
        text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

unsigned jxl_height_percent(const std::filesystem::path& configuration) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(configuration, error)))
        return default_jxl_height_percent;
    std::ifstream file(configuration, std::ios::binary);
    std::array<char, 4097> buffer{};
    file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    if (!file.eof() || file.bad()) return default_jxl_height_percent;
    std::string_view text(buffer.data(), static_cast<std::size_t>(file.gcount()));
    if (text.find('\0') != text.npos) return default_jxl_height_percent;
    if (text.substr(0, 3) == "\xef\xbb\xbf") text.remove_prefix(3);
    bool in_jxl_section = false;
    while (!text.empty()) {
        const auto end = text.find('\n');
        auto line = text.substr(0, end);
        text = end == text.npos ? std::string_view{} : text.substr(end + 1);
        line = trim_ini(line.substr(0, line.find_first_of(";#")));
        if (line.empty()) continue;
        if (line.front() == '[') {
            in_jxl_section = same_ascii(line, "[JXL]");
            continue;
        }
        const auto separator = line.find('=');
        if (!in_jxl_section || separator == line.npos ||
            !same_ascii(trim_ini(line.substr(0, separator)), "MaxHeightPercent")) continue;
        const auto value = trim_ini(line.substr(separator + 1));
        if (value.empty()) return default_jxl_height_percent;
        unsigned percent{};
        const auto end_value = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end_value, percent);
        return parsed.ec == std::errc{} && parsed.ptr == end_value && percent >= 1 && percent <= 100 ?
            percent : default_jxl_height_percent;
    }
    return default_jxl_height_percent;
}

ImageSize jxl_fit_canvas(unsigned columns, unsigned rows, unsigned height_percent) {
    // Match the supported terminal range and leave room for the continue prompt.
    // SyncTERM's standard 80-column font is 16 pixels tall per text row.
    const auto terminal_rows = std::clamp(rows, 12U, 25U);
    const auto requested_rows = std::max(1U, terminal_rows * height_percent / 100U);
    return {fit_canvas(columns, rows).width,
        std::min(requested_rows, terminal_rows - jxl_prompt_rows) * 16U};
}

struct ResizedRaster {
    ImageSize size;
    std::vector<Rgb> pixels;
};

std::vector<Rgb> resize_rgb(const std::vector<std::uint8_t>& pixels,
    unsigned width, unsigned height, unsigned w, unsigned h) {
    std::vector<Rgb> resized(w * h);
    if (width == w && height == h) {
        for (std::size_t i = 0; i < resized.size(); ++i)
            std::copy_n(pixels.data() + 3 * i, 3, resized[i].begin());
        return resized;
    }

    // Integrate the source pixels covered by each destination pixel. Work in
    // integer coordinates scaled by the destination width and height.
    const unsigned area = width * height;
    for (unsigned y = 0; y < h; ++y) {
        const unsigned top = y * height;
        const unsigned bottom = top + height;
        for (unsigned x = 0; x < w; ++x) {
            const unsigned left = x * width;
            const unsigned right = left + width;
            std::array<std::uint64_t, 3> sum{};
            for (unsigned sy = top / h; sy * h < bottom; ++sy) {
                const unsigned overlap_y = std::min(bottom, (sy + 1) * h) - std::max(top, sy * h);
                for (unsigned sx = left / w; sx * w < right; ++sx) {
                    const unsigned overlap_x = std::min(right, (sx + 1) * w) - std::max(left, sx * w);
                    const unsigned weight = overlap_x * overlap_y;
                    const auto* pixel = pixels.data() + (sy * width + sx) * 3U;
                    for (unsigned channel = 0; channel < sum.size(); ++channel)
                        sum[channel] += pixel[channel] * weight;
                }
            }
            auto& pixel = resized[y * w + x];
            for (unsigned channel = 0; channel < pixel.size(); ++channel)
                pixel[channel] = static_cast<std::uint8_t>((sum[channel] + area / 2U) / area);
        }
    }
    return resized;
}

struct ColorBucket {
    unsigned key, count;
    std::uint8_t index{};
};

unsigned bucket_key(const Rgb& pixel) {
    return pixel[0] * 65536U + pixel[1] * 256U + pixel[2];
}

unsigned bucket_channel(unsigned key, unsigned channel) {
    return (key >> ((2U - channel) * 8U)) & 255U;
}

struct PaletteBox {
    std::size_t begin, end;
    unsigned count, channel;
    std::uint64_t score;
};

PaletteBox measure_box(const std::vector<ColorBucket>& buckets, std::size_t begin, std::size_t end) {
    std::array<unsigned, 3> low{255, 255, 255}, high{};
    unsigned count = 0;
    for (auto i = begin; i < end; ++i) {
        const auto& bucket = buckets[i];
        count += bucket.count;
        for (unsigned channel = 0; channel < low.size(); ++channel) {
            const auto value = bucket_channel(bucket.key, channel);
            low[channel] = std::min(low[channel], value);
            high[channel] = std::max(high[channel], value);
        }
    }
    unsigned axis = 0, span = 0;
    for (unsigned channel = 0; channel < low.size(); ++channel) {
        const unsigned range = high[channel] - low[channel];
        if (range > span) {
            axis = channel;
            span = range;
        }
    }
    return {begin, end, count, axis, static_cast<std::uint64_t>(count) * span * span};
}

struct IndexedImage {
    std::vector<Rgb> palette;
    std::vector<std::uint8_t> pixels;
};

IndexedImage choose_palette(const std::vector<Rgb>& pixels) {
    IndexedImage result;
    if (pixels.empty()) return result;

    std::vector<unsigned> keys;
    keys.reserve(pixels.size());
    for (const auto& pixel : pixels) keys.push_back(bucket_key(pixel));
    std::sort(keys.begin(), keys.end());

    std::vector<ColorBucket> buckets;
    for (const unsigned key : keys) {
        if (buckets.empty() || buckets.back().key != key) buckets.push_back({key, 1});
        else ++buckets.back().count;
    }

    // Weighted median cut. Split the boxes with the widest range and greatest
    // population first, then average the original colors in each final box.
    std::vector<PaletteBox> boxes{measure_box(buckets, 0, buckets.size())};
    boxes.reserve(256);
    while (boxes.size() < 256) {
        const auto candidate = std::max_element(boxes.begin(), boxes.end(),
            [](const PaletteBox& a, const PaletteBox& b) { return a.score < b.score; });
        const auto box = *candidate;
        if (box.score == 0) break;
        std::sort(buckets.begin() + box.begin, buckets.begin() + box.end,
            [axis = box.channel](const ColorBucket& a, const ColorBucket& b) {
                const unsigned left = bucket_channel(a.key, axis), right = bucket_channel(b.key, axis);
                return left == right ? a.key < b.key : left < right;
            });
        auto split = box.begin;
        unsigned count = 0;
        do {
            count += buckets[split++].count;
        } while (split < box.end - 1 && count < (box.count + 1U) / 2U);
        *candidate = measure_box(buckets, box.begin, split);
        boxes.push_back(measure_box(buckets, split, box.end));
    }

    std::vector<Rgb> rounded_rgb;
    for (const auto& box : boxes) {
        std::array<std::uint64_t, 3> sum{};
        for (auto i = box.begin; i < box.end; ++i)
            for (unsigned channel = 0; channel < sum.size(); ++channel)
                sum[channel] += bucket_channel(buckets[i].key, channel) * buckets[i].count;
        Rgb percent{}, rgb{};
        const unsigned scale = box.count * 255U;
        for (unsigned channel = 0; channel < sum.size(); ++channel) {
            percent[channel] = static_cast<std::uint8_t>((sum[channel] * 100U + scale / 2U) / scale);
            rgb[channel] = static_cast<std::uint8_t>((percent[channel] * 255U + 50U) / 100U);
        }
        result.palette.push_back(percent);
        rounded_rgb.push_back(rgb);
    }
    for (auto& bucket : buckets) {
        const std::array<int, 3> color{static_cast<int>(bucket_channel(bucket.key, 0)),
            static_cast<int>(bucket_channel(bucket.key, 1)), static_cast<int>(bucket_channel(bucket.key, 2))};
        unsigned best = 3U * 256U * 256U;
        for (std::size_t index = 0; index < rounded_rgb.size(); ++index) {
            unsigned error = 0;
            for (unsigned channel = 0; channel < color.size(); ++channel) {
                const int difference = color[channel] - rounded_rgb[index][channel];
                error += static_cast<unsigned>(difference * difference);
            }
            if (error < best) {
                best = error;
                bucket.index = static_cast<std::uint8_t>(index);
            }
        }
    }
    std::sort(buckets.begin(), buckets.end(), [](const ColorBucket& a, const ColorBucket& b) { return a.key < b.key; });
    result.pixels.reserve(pixels.size());
    for (const auto& pixel : pixels) {
        const auto bucket = std::lower_bound(buckets.begin(), buckets.end(), bucket_key(pixel),
            [](const ColorBucket& color, unsigned key) { return color.key < key; });
        result.pixels.push_back(bucket->index);
    }
    return result;
}

ResizedRaster decode_and_fit(std::string_view bytes, ImageFormat format, ImageSize canvas) {
    std::unique_ptr<wuffs_base__image_decoder, decltype(&std::free)> decoder(allocate_decoder(format), std::free);
    if (!decoder) return {};
    auto input = wuffs_base__ptr_u8__reader(
        reinterpret_cast<std::uint8_t*>(const_cast<char*>(bytes.data())), bytes.size(), true);
    wuffs_base__image_config image{};
    if (wuffs_base__image_decoder__decode_image_config(decoder.get(), &image, &input).repr) return {};
    const unsigned width = image.pixcfg.width();
    const unsigned height = image.pixcfg.height();
    const bool jpeg = format == ImageFormat::jpeg;
    const unsigned max_dimension = jpeg ? 8192U : 4096U;
    const unsigned max_pixels = (jpeg ? 32U : 8U) * 1024U * 1024U;
    if (!width || !height || width > max_dimension || height > max_dimension ||
        width * height > max_pixels) return {};
    const auto work_size = wuffs_base__image_decoder__workbuf_len(decoder.get()).max_incl;
    if (work_size > (jpeg ? 192U : 96U) * 1024U * 1024U) return {};
    wuffs_base__pixel_config config{};
    config.set(WUFFS_BASE__PIXEL_FORMAT__RGB, WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, width, height);
    std::vector<std::uint8_t> pixels(width * height * 3U), work(static_cast<std::size_t>(work_size));
    wuffs_base__pixel_buffer buffer{};
    // Decode just the first frame, with transparency composited onto the
    // zero-initialized black canvas before resizing and quantization.
    const auto blend = format == ImageFormat::jpeg ? WUFFS_BASE__PIXEL_BLEND__SRC : WUFFS_BASE__PIXEL_BLEND__SRC_OVER;
    if (buffer.set_from_slice(&config, wuffs_base__make_slice_u8(pixels.data(), pixels.size())).repr ||
        wuffs_base__image_decoder__decode_frame(decoder.get(), &buffer, &input,
            blend, wuffs_base__make_slice_u8(work.data(), work.size()), nullptr).repr)
        return {};

    unsigned w = std::min(width, canvas.width);
    unsigned h = std::max(1U, height * w / width);
    if (h > canvas.height) {
        h = canvas.height;
        w = std::max(1U, width * h / height);
    }
    return {{w, h}, resize_rgb(pixels, width, height, w, h)};
}

std::string encode_raster(std::string_view bytes, ImageFormat format, ImageSize canvas) {
    // Limit simultaneous large JPEG decodes across both image transports.
    const std::lock_guard<std::mutex> lock(raster_decoder_mutex);
    const auto raster = decode_and_fit(bytes, format, canvas);
    if (raster.pixels.empty()) return {};
    const auto [w, h] = raster.size;
    const auto [palette, indexed] = choose_palette(raster.pixels);

    std::string out = "\x1bP7;0q\"1;1;" + std::to_string(w) + ";" + std::to_string(h);
    for (std::size_t index = 0; index < palette.size(); ++index) {
        const auto& color = palette[index];
        out += "#" + std::to_string(index) + ";2;" + std::to_string(color[0]) +
            ";" + std::to_string(color[1]) + ";" + std::to_string(color[2]);
    }
    std::vector<std::uint8_t> plane(w);
    for (unsigned y=0; y<h; y+=6) {
        if (y) out += '-';
        std::array<bool, 256> used{};
        const unsigned lines = std::min(6U, h-y);
        for (unsigned j=0; j<lines*w; ++j) used[indexed[y*w+j]]=true;
        bool first=true;
        for (unsigned c=0; c<used.size(); ++c) if (used[c]) {
            if (!first) out += '$';
            first=false;
            out += '#' + std::to_string(c);
            for (unsigned x=0; x<w; ++x) {
                unsigned mask=0;
                for (unsigned dy=0; dy<lines; ++dy)
                    if (indexed[(y+dy)*w+x]==c) mask |= 1U << dy;
                plane[x]=static_cast<std::uint8_t>(mask);
            }
            unsigned end=w;
            while (end && plane[end-1]==0) --end;
            for (unsigned at=0; at<end;) {
                unsigned next=at+1;
                while (next<end && plane[next]==plane[at]) ++next;
                emit_run(out, static_cast<char>('?' + plane[at]), next-at);
                at=next;
            }
        }
        if (out.size() > kTerminalMaximumDisplayOutputBytes - 512U) return {};
    }
    out += end_image;
    return out;
}

std::string cached_raster(std::string_view source, ImageFormat format, ImageSize canvas) {
    struct Cache {
        std::mutex mutex;
        std::string source, image;
        unsigned width{}, height{};
    };
    static Cache cache;
    const std::lock_guard<std::mutex> lock(cache.mutex);
    if (cache.width==canvas.width && cache.height==canvas.height && cache.source==source) return cache.image;
    auto image=encode_raster(source,format,canvas);
    cache.source=source;
    cache.image=image;
    cache.width=canvas.width;
    cache.height=canvas.height;
    return image;
}
using Digest = std::array<unsigned char, crypto_hash_sha256_BYTES>;

Digest digest_of(std::string_view bytes) {
    Digest result{};
    crypto_hash_sha256(result.data(), reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
    return result;
}

void update_digest(crypto_hash_sha256_state& state, std::string_view bytes) {
    crypto_hash_sha256_update(&state, reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
}

Digest raster_cache_key(std::string_view source, ImageSize canvas, ImageFormat format) {
    crypto_hash_sha256_state state{};
    crypto_hash_sha256_init(&state);
    if (format == ImageFormat::png) update_digest(state, "APC PNG:");
    update_digest(state, std::to_string(canvas.width) + "x" + std::to_string(canvas.height) + ":");
    update_digest(state, source);
    Digest result{};
    crypto_hash_sha256_final(&state, result.data());
    return result;
}

std::string encode_raster_as_jxl(std::string_view source, ImageSize canvas, ImageFormat format) {
    ResizedRaster raster;
    {
        const std::lock_guard<std::mutex> lock(raster_decoder_mutex);
        raster = decode_and_fit(source, format, canvas);
    }
    if (raster.pixels.empty()) return {};
    if (format == ImageFormat::png) {
        const auto [width, height] = raster.size;
        std::vector<Rgb> pixels(canvas.width * canvas.height);
        const auto left = (canvas.width - width) / 2U;
        const auto top = (canvas.height - height) / 2U;
        for (unsigned y=0; y<height; ++y)
            std::copy_n(raster.pixels.begin()+y*width,width,pixels.begin()+(y+top)*canvas.width+left);
        raster={canvas,std::move(pixels)};
    }
    static_assert(sizeof(Rgb) == 3);
    unsigned char* output = nullptr;
    const auto [width, height] = raster.size;
    const auto bytes = JxlFastLosslessEncode(raster.pixels.front().data(), width, width * sizeof(Rgb),
        height, 3, 8, false, 2, &output, nullptr, nullptr);
    const std::unique_ptr<unsigned char, decltype(&std::free)> encoded(output, std::free);
    if (!encoded || bytes > maximum_jxl_source_bytes) return {};
    const std::string_view image(reinterpret_cast<const char*>(encoded.get()), bytes);
    return valid_jxl_display(image) ? std::string(image) : std::string{};
}

std::filesystem::path jpeg_cache_slot(const std::filesystem::path& directory, const Digest& key) {
    std::error_code ec;
    if (!directory.is_absolute() || !std::filesystem::is_directory(std::filesystem::symlink_status(directory, ec)))
        return {};
    const auto parent = std::filesystem::canonical(directory.parent_path(), ec);
    if (ec) return {};
    const auto actual = std::filesystem::canonical(directory, ec);
    if (ec || actual != parent / directory.filename()) return {};
    // A one-byte slot index keeps the work cache bounded to 256 files per board.
    return actual / ("sfx-jxl-v1-" + std::to_string(key.front()) + ".cache");
}

std::string read_jpeg_cache(const std::filesystem::path& path, const Digest& expected_key) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(path, ec))) return {};
    const auto size = std::filesystem::file_size(path, ec);
    constexpr auto header_size = 2 * crypto_hash_sha256_BYTES;
    if (ec || size <= header_size || size > header_size + maximum_jxl_source_bytes) return {};
    std::ifstream in(path, std::ios::binary);
    Digest key{}, digest{};
    std::string image(static_cast<std::size_t>(size - header_size), '\0');
    if (!in.read(reinterpret_cast<char*>(key.data()), key.size()) || key != expected_key ||
        !in.read(reinterpret_cast<char*>(digest.data()), digest.size()) ||
        !in.read(image.data(), static_cast<std::streamsize>(image.size())) ||
        in.peek() != std::char_traits<char>::eof() || !valid_jxl_display(image) ||
        digest_of(image) != digest) return {};
    return image;
}

void write_jpeg_cache(const std::filesystem::path& path, const Digest& key, std::string_view image) {
    auto pending = path;
    pending += "." + std::to_string(randombytes_random()) + ".tmp";
    if (image.empty()) return;
    const auto digest = digest_of(image);
    std::ofstream out(pending, std::ios::binary);
    out.write(reinterpret_cast<const char*>(key.data()), key.size());
    out.write(reinterpret_cast<const char*>(digest.data()), digest.size());
    out.write(image.data(), static_cast<std::streamsize>(image.size()));
    out.close();
    std::error_code ec;
    if (out) std::filesystem::rename(pending, path, ec);
    if (!out || ec) std::filesystem::remove(pending, ec);
}

std::string cached_raster_as_jxl(std::string_view source, ImageSize canvas, ImageFormat format,
    const std::filesystem::path& directory) {
    // Concurrent callers share a completed encode. An unavailable cache never
    // prevents an otherwise valid image from being sent.
    static std::mutex mutex;
    const auto key = raster_cache_key(source, canvas, format);
    const std::lock_guard<std::mutex> lock(mutex);
    const auto slot = jpeg_cache_slot(directory, key);
    if (!slot.empty()) {
        if (auto image = read_jpeg_cache(slot, key); !image.empty()) return image;
    }
    auto image = encode_raster_as_jxl(source, canvas, format);
    if (!slot.empty()) write_jpeg_cache(slot, key, image);
    return image;
}

BulletinImage make_jxl_program(TrustedDisplayAssetReadResult asset) {
    return {asset.modified_utc_100ns, jxl_still_program(std::move(asset.bytes))};
}
} // namespace

TerminalDisplayProgram jxl_still_program(std::string bytes) {
    TerminalDisplayProgram program;
    program.output_byte_count = jxl_display_output_size(bytes.size());
    program.operations.push_back({TerminalDisplayOperationKind::jxl_image, std::move(bytes)});
    return program;
}

bool is_bulletin_image_name(std::string_view filename) noexcept {
    return bulletin_image_extension(filename) != nullptr;
}

bool is_jxl_display_name(std::string_view filename) noexcept {
    if (filename.size() <= jxl_suffix.size() ||
        !same_ascii(filename.substr(filename.size() - jxl_suffix.size()), jxl_suffix)) return false;
    const auto base = filename.substr(0, filename.size() - jxl_suffix.size());
    if (same_ascii(base, "goodbye") || same_ascii(base, "all")) return true;
    for (const auto prefix : {std::string_view("bullet"), std::string_view("welcome")}) {
        if (base.size() <= prefix.size() || !same_ascii(base.substr(0, prefix.size()), prefix)) continue;
        const auto digits = base.substr(prefix.size());
        return digits.size() <= 2 && digits.front() != '0' &&
            std::all_of(digits.begin(), digits.end(), digit);
    }
    return false;
}

bool valid_jxl_display(std::string_view bytes) noexcept {
    constexpr std::string_view container{"\0\0\0\x0cJXL \r\n\x87\n", 12};
    return bytes.size() <= maximum_jxl_source_bytes &&
        ((bytes.size() > 2 && bytes.substr(0, 2) == "\xff\x0a") ||
         (bytes.size() > container.size() && bytes.substr(0, container.size()) == container));
}

std::size_t jxl_display_output_size(std::size_t source_bytes) noexcept {
    const auto name_bytes = jxl_cache_prefix.size() + 2 * crypto_hash_sha256_BYTES + jxl_suffix.size();
    return jxl_store.size() + 2 * name_bytes + 1 + 4 * ((source_bytes + 2) / 3) +
        2 * end_image.size() + jxl_draw.size() + jxl_prompt_position.size();
}

std::string jxl_display_transfer(std::string_view bytes, bool position_prompt) {
    if (!valid_jxl_display(bytes)) return {};
    const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
    std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
    crypto_hash_sha256(digest.data(), data, bytes.size());
    std::array<char, 2 * crypto_hash_sha256_BYTES + 1> hex{};
    sodium_bin2hex(hex.data(), hex.size(), digest.data(), digest.size());
    const auto name = std::string(jxl_cache_prefix) + hex.data() + std::string(jxl_suffix);
    std::string output(jxl_store);
    output += name;
    output += ';';
    const auto offset = output.size();
    const auto encoded = sodium_base64_ENCODED_LEN(bytes.size(), sodium_base64_VARIANT_ORIGINAL);
    output.reserve(jxl_display_output_size(bytes.size()));
    output.resize(offset + encoded);
    sodium_bin2base64(output.data() + offset, encoded, data, bytes.size(), sodium_base64_VARIANT_ORIGINAL);
    output.pop_back();
    output += end_image;
    output += jxl_draw;
    output += name;
    output += end_image;
    if (position_prompt) output += jxl_prompt_position;
    return output;
}

std::optional<BulletinImage> read_jxl_display(ITrustedDisplayAssetReader& reader,
    std::string_view leaf, ICallerTerminal* terminal) {
    if (!is_jxl_display_name(leaf)) return {};
    auto asset = terminal ? reader.read_asset(leaf, maximum_jxl_source_bytes) :
        reader.read_asset_prefix(leaf, maximum_jxl_source_bytes, 13);
    if (asset.code != TrustedDisplayAssetReadCode::available || !valid_jxl_display(asset.bytes)) return {};
    if (terminal == nullptr) return BulletinImage{asset.modified_utc_100ns, {}};
    if (!terminal->supports_jxl()) return {};
    return make_jxl_program(std::move(asset));
}

std::optional<TerminalDisplayProgram> fit_jpeg_for_jxl(std::string_view source,
    unsigned columns, unsigned rows, const std::filesystem::path& cache_directory,
    const std::filesystem::path& configuration) {
    if (source.size() > maximum_jpeg_source_bytes || !matches_format(source, ImageFormat::jpeg)) return {};
    try {
        const auto canvas = jxl_fit_canvas(columns, rows, jxl_height_percent(configuration));
        auto image = cached_raster_as_jxl(source, canvas, ImageFormat::jpeg, cache_directory);
        if (!image.empty()) return jxl_still_program(std::move(image));
    } catch (const std::bad_alloc&) {
        return {};
    }
    return {};
}

std::string fit_png_for_apc(std::string_view source, const std::filesystem::path& cache_directory) {
    if (source.size() > maximum_apc_png_bytes || !matches_format(source, ImageFormat::png)) return {};
    try {
        return cached_raster_as_jxl(source, {apc_art_width, apc_art_height}, ImageFormat::png, cache_directory);
    } catch (const std::bad_alloc&) {
        return {};
    }
}

static std::optional<BulletinImage> read_bulletin_jpeg(ITrustedDisplayAssetReader& reader,
    unsigned number, ICallerTerminal* terminal, unsigned columns, unsigned rows,
    const std::filesystem::path& cache_directory, const std::filesystem::path& configuration,
    bool prepare) {
    if (number < 1 || number > 99) return {};
    const auto base = "bullet" + std::to_string(number);
    for (const auto extension : {".jpg", ".jpeg"}) {
        const auto leaf = base + extension;
        const auto header = reader.read_asset_prefix(leaf, maximum_jpeg_source_bytes, 2);
        if (header.code != TrustedDisplayAssetReadCode::available || !matches_format(header.bytes, ImageFormat::jpeg))
            continue;
        if (!prepare) return BulletinImage{header.modified_utc_100ns, {}};
        if (terminal && !terminal->supports_jxl()) return {};
        auto asset = reader.read_asset(leaf, maximum_jpeg_source_bytes);
        if (asset.code != TrustedDisplayAssetReadCode::available || !matches_format(asset.bytes, ImageFormat::jpeg))
            continue;
        if (auto program = fit_jpeg_for_jxl(asset.bytes, columns, rows, cache_directory, configuration))
            return BulletinImage{asset.modified_utc_100ns, std::move(*program)};
    }
    return {};
}

std::optional<BulletinImage> read_apc_bulletin_jpeg(ITrustedDisplayAssetReader& reader,
    unsigned number, const std::filesystem::path& cache_directory,
    const std::filesystem::path& configuration, bool prepare) {
    // Reuse the configured bulletin fit within the APC artwork area.
    return read_bulletin_jpeg(reader, number, nullptr, 80, 25, cache_directory, configuration, prepare);
}

std::optional<BulletinImage> read_bulletin_jxl(ITrustedDisplayAssetReader& reader,
    unsigned number, ICallerTerminal& terminal, unsigned columns, unsigned rows,
    const std::filesystem::path& cache_directory, const std::filesystem::path& configuration) {
    if (number < 1 || number > 99) return {};
    const auto leaf = "bullet" + std::to_string(number) + ".jxl";
    if (auto supplied = read_jxl_display(reader, leaf, &terminal)) return supplied;
    return read_bulletin_jpeg(reader, number, &terminal, columns, rows, cache_directory, configuration, true);
}

std::size_t bulletin_image_source_limit(std::string_view filename) noexcept {
    if (is_jxl_display_name(filename)) return maximum_jxl_source_bytes;
    const auto* extension = bulletin_image_extension(filename);
    if (extension && extension->format == ImageFormat::jpeg) return maximum_jpeg_source_bytes;
    return extension && extension->format != ImageFormat::sixel
        ? maximum_raster_source_bytes : kMaximumTrustedDisplaySourceBytes;
}

bool valid_sixel_image(std::string_view bytes) noexcept {
    if (bytes.size()<6 || bytes.size()>kTerminalMaximumDisplayOutputBytes ||
        bytes.substr(0,2)!="\x1bP" || bytes.substr(bytes.size()-2)!=end_image) return false;
    bytes.remove_prefix(2);
    bytes.remove_suffix(2);
    unsigned fields=1;
    unsigned value=0;
    while (!bytes.empty() && bytes.front()!='q') {
        const char ch=bytes.front();
        bytes.remove_prefix(1);
        if (ch==';') { if (++fields>3) return false; value=0; }
        else if (!digit(ch) || (value=value*10+static_cast<unsigned>(ch-'0'))>9) return false;
    }
    if (bytes.empty()) return false;
    bytes.remove_prefix(1);
    unsigned x=0, y=0;
    bool painted=false;
    while (!bytes.empty()) {
        const char ch=bytes.front();
        bytes.remove_prefix(1);
        if (ch=='$') { x=0; continue; }
        if (ch=='-') { x=0; y+=6; if (y>=canvas_limit) return false; continue; }
        if (ch=='\r' || ch=='\n') continue;
        if (ch=='#' || ch=='"') {
            std::array<unsigned,5> values{};
            const auto n=parameters(bytes,values);
            if (ch=='#') {
                if (values[0]>255 || (n!=1 && (n!=5 || values[1]!=2 ||
                    values[2]>100 || values[3]>100 || values[4]>100))) return false;
            } else if ((n!=2 && n!=4) || values[0]>2 || values[1]>2) return false;
            continue;
        }
        unsigned count=1;
        char pixels=ch;
        if (ch=='!') {
            if (!number(bytes,count) || count==0 || bytes.empty()) return false;
            pixels=bytes.front();
            bytes.remove_prefix(1);
        }
        if (pixels<'?' || pixels>'~' || x+count>canvas_limit) return false;
        x+=count;
        painted |= pixels!='?';
    }
    return painted;
}

std::optional<BulletinImage> read_bulletin_image(ITrustedDisplayAssetReader& reader,
    unsigned number, unsigned columns, unsigned rows, bool prepare) {
    if (number<1 || number>99) return {};
    const auto base="bullet"+std::to_string(number);
    if (!prepare) {
        if (auto jxl = read_jxl_display(reader, base + ".jxl", nullptr)) return jxl;
    }
    for (const auto& extension : image_extensions) {
        const auto leaf = base + std::string(extension.suffix);
        const auto limit = bulletin_image_source_limit(leaf);
        auto asset = prepare || extension.format == ImageFormat::sixel ? reader.read_asset(leaf, limit) :
            reader.read_asset_prefix(leaf, limit, 8);
        if (asset.code!=TrustedDisplayAssetReadCode::available || !matches_format(asset.bytes, extension.format)) continue;
        BulletinImage result{asset.modified_utc_100ns,{}};
        if (!prepare) return result;
        auto image = extension.format == ImageFormat::sixel ? std::move(asset.bytes) :
            cached_raster(asset.bytes, extension.format, fit_canvas(columns, rows));
        if (!valid_sixel_image(image)) continue;
        result.program.output_byte_count=image.size();
        result.program.operations.push_back({TerminalDisplayOperationKind::sixel_image,
            std::move(image),asset.playback_bps});
        return result;
    }
    return {};
}

} // namespace sfx::application
