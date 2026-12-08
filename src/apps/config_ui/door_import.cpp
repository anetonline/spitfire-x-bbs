#include "door_import.hpp"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include "sfx/platform/linux/private_files.hpp"
#include <dirent.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <nlohmann/json.hpp>

#include <array>
#include <cerrno>
#include <fstream>
#include <map>
#include <stdexcept>

namespace sfx::config_ui {
namespace {
namespace fs = std::filesystem;
namespace app = sfx::application;
using Json = nlohmann::json;

constexpr std::size_t maximum_executable_bytes = 64U * 1024U * 1024U;

std::string hex_md5(const std::array<unsigned char, 16>& digest) {
    std::string result;
    for (auto byte : digest) {
        result += "0123456789abcdef"[byte >> 4];
        result += "0123456789abcdef"[byte & 15];
    }
    return result;
}

#ifdef _WIN32
struct FileHash {
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    ~FileHash() {
        if (hash) BCryptDestroyHash(hash);
        if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    }
};

std::string executable_md5(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    FileHash state;
    if (!input || BCryptOpenAlgorithmProvider(&state.algorithm, BCRYPT_MD5_ALGORITHM, nullptr, 0) != 0 ||
        BCryptCreateHash(state.algorithm, &state.hash, nullptr, 0, nullptr, 0, 0) != 0) return {};
    std::array<UCHAR, 16384> buffer{};
    std::size_t total{};
    while (input) {
        input.read(reinterpret_cast<char*>(buffer.data()), buffer.size());
        const auto length = static_cast<ULONG>(input.gcount());
        total += length;
        if (total > maximum_executable_bytes ||
            (length && BCryptHashData(state.hash, buffer.data(), length, 0) != 0)) return {};
    }
    std::array<UCHAR, 16> digest{};
    if (!input.eof() || BCryptFinishHash(state.hash, digest.data(), digest.size(), 0) != 0) return {};
    return hex_md5(digest);
}
class ImportFolder {
public:
    explicit ImportFolder(const fs::path& folder) : folder_(folder) {}
    fs::path candidate(const fs::path& filename) const {
        std::error_code ec;
        const auto file = folder_ / filename;
        return fs::is_regular_file(file, ec) ? file : fs::path{};
    }
    std::string fingerprint(const fs::path& path) const { return executable_md5(path); }
private:
    fs::path folder_;
};
#else
namespace host = sfx::platform::linux_host;

std::string dos_name(std::string value) {
    for (auto& c : value)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return value;
}

class ImportFolder {
public:
    explicit ImportFolder(const fs::path& folder) : directory_(host::open_owned_directory(folder, false)) {
        const int descriptor = openat(directory_.get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (descriptor < 0) throw std::runtime_error("Cannot open DOS game folder");
        auto* entries = fdopendir(descriptor);
        if (!entries) {
            close(descriptor);
            throw std::runtime_error("Cannot list DOS game folder");
        }
        struct Close { DIR* dir; ~Close() { closedir(dir); } } close_entries{entries};
        std::size_t count = 0;
        for (;;) {
            errno = 0;
            const auto* entry = readdir(entries);
            if (!entry) {
                if (errno) throw std::runtime_error("Cannot list DOS game folder");
                break;
            }
            if (++count > 4096) throw std::runtime_error("DOS game folder has too many entries");
            const auto normalized = dos_name(entry->d_name);
            const auto extension = fs::path(normalized).extension();
            if (extension != ".exe" && extension != ".com" && extension != ".bat") continue;
            struct stat info{};
            if (fstatat(directory_.get(), entry->d_name, &info, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(info.st_mode)) continue;
            auto result = files_.emplace(normalized, fs::path(entry->d_name));
            if (!result.second) result.first->second.clear();
        }
    }

    fs::path candidate(const fs::path& filename) const {
        const auto item = files_.find(dos_name(filename.u8string()));
        return item == files_.end() ? fs::path{} : item->second;
    }

    std::string fingerprint(const fs::path& filename) const {
        const host::FileDescriptor file(openat(directory_.get(), filename.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
        struct stat before{}, after{};
        if (!file || fstat(file.get(), &before) || !S_ISREG(before.st_mode) || before.st_size < 0 ||
            static_cast<std::uint64_t>(before.st_size) > maximum_executable_bytes) return {};
        struct Hash {
            EVP_MD_CTX* context = EVP_MD_CTX_new();
            ~Hash() { EVP_MD_CTX_free(context); }
        } hash;
        if (!hash.context || EVP_DigestInit_ex(hash.context, EVP_md5(), nullptr) != 1) return {};
        std::array<unsigned char, 16384> buffer{};
        std::size_t total = 0;
        for (;;) {
            const auto received = read(file.get(), buffer.data(), buffer.size());
            if (!received) break;
            if (received < 0 && errno == EINTR) continue;
            if (received < 0) return {};
            total += static_cast<std::size_t>(received);
            if (total > maximum_executable_bytes ||
                EVP_DigestUpdate(hash.context, buffer.data(), static_cast<std::size_t>(received)) != 1) return {};
        }
        std::array<unsigned char, 16> digest{};
        unsigned size{};
        if (fstat(file.get(), &after) || before.st_size != after.st_size ||
            before.st_mtim.tv_sec != after.st_mtim.tv_sec || before.st_mtim.tv_nsec != after.st_mtim.tv_nsec ||
            before.st_ctim.tv_sec != after.st_ctim.tv_sec || before.st_ctim.tv_nsec != after.st_ctim.tv_nsec ||
            total != static_cast<std::size_t>(before.st_size) ||
            EVP_DigestFinal_ex(hash.context, digest.data(), &size) != 1 || size != digest.size()) return {};
        return hex_md5(digest);
    }
private:
    host::FileDescriptor directory_;
    std::map<std::string, fs::path> files_;
};
#endif

app::DoorDefinition recipe(const Json& game, const fs::path& folder) {
    app::DoorDefinition door;
    door.name = game.at("name").get<std::string>();
    door.enabled = true;
    door.kind = app::DoorExecutionKind::local;
    door.allow_multiple = game.at("multiple").get<bool>();
    auto& program = door.program;
    program.startup_directory = folder.u8string();
    program.command_line = game.at("command").get<std::string>();
    program.cleanup_command = game.at("cleanup").get<std::string>();
    program.command_shell = game.at("shell").get<bool>();
    const auto io = game.at("io").get<int>();
    const auto drop = game.at("drop_file").get<int>();
    const auto location = game.at("drop_location").get<int>();
    if (io < 0 || io > 3 || drop < 0 || drop > 12 || location < 0 || location > 2 ||
        !app::valid_door_text(door.name, 64) || !app::valid_door_text(program.command_line, 4096) ||
        !app::valid_door_text(program.cleanup_command, 4096, true)) {
        throw std::invalid_argument("Invalid DOS Door recipe");
    }
    program.io = static_cast<app::DoorIo>(io);
    program.drop_file = static_cast<app::DoorDropFile>(drop);
    program.drop_location = static_cast<app::DoorDropLocation>(location);
    return door;
}

} // namespace

DoorImport match_dos_door(const fs::path& catalog, const fs::path& folder) {
    try {
        std::error_code error;
        if (fs::file_size(catalog, error) > 2U * 1024U * 1024U || error) {
            return {{}, "The Door catalog is missing or unreadable."};
        }
        std::ifstream input(catalog, std::ios::binary);
        const auto parsed = Json::parse(input);
        const auto& games = parsed.at("games");
        if (parsed.at("schema") != 1 || !games.is_array()) {
            return {{}, "This Door catalog format is unsupported."};
        }
        const ImportFolder files(folder);
        DoorImport matched;
        std::map<fs::path, std::string> checksums;
        std::vector<const Json*> filename_matches;
        bool found_executable = false;
        for (const auto& game : games) {
            const auto executable = fs::u8path(game.at("executable").get<std::string>());
            if (executable.empty() || executable.has_parent_path() || executable.has_root_path() ||
                executable == "." || executable == "..") continue;
            const auto candidate = files.candidate(executable);
            if (candidate.empty()) continue;
            found_executable = true;
            auto insert = checksums.try_emplace(candidate);
            if (insert.second) insert.first->second = files.fingerprint(candidate);
            if (insert.first->second.empty()) continue;
            bool recipe_matches = false;
            std::string labels;
            for (const auto& version : game.at("versions")) {
                if (version.at("md5") != insert.first->second) continue;
                recipe_matches = true;
                const auto label = version.at("version").get<std::string>();
                if (!label.empty()) {
                    if (!labels.empty()) labels += " / ";
                    labels += label;
                }
            }
            if (!recipe_matches) {
                filename_matches.push_back(&game);
                continue;
            }
            if (matched.settings) return {{}, "More than one recipe matches this folder. Choose manual setup."};
            matched.settings = recipe(game, folder);
            matched.message = matched.settings->name;
            if (!labels.empty() && matched.message.find(labels) == std::string::npos)
                matched.message += " (" + labels + ")";
            const auto notes = game.at("notes").get<std::string>();
            if (!notes.empty()) matched.message += "\r\n\r\n" + notes;
        }
        if (matched.settings) return matched;
        matched.message = found_executable ? "This executable version wasn't recognized." :
            "The catalog didn't recognize an executable in this folder.";
        for (const auto* game : filename_matches) {
            try {
                auto settings = recipe(*game, folder);
                auto label = settings.name + "  (" + game->at("executable").get<std::string>() + ")";
                const auto& versions = game->at("versions");
                if (versions.empty()) label += "  -  Version not listed";
                else if (versions.size() == 1) {
                    const auto version = versions.front().at("version").get<std::string>();
                    if (!version.empty()) label += "  -  " + version;
                }
                const auto notes = game->at("notes").get<std::string>();
                matched.recipes.push_back({std::move(settings), std::move(label), notes});
            } catch (const std::exception&) {
                // An invalid fallback recipe must not hide the other filename matches.
            }
        }
        return matched;
    } catch (const std::exception&) {
        return {{}, "The Door catalog could not be read. Check the catalog file or continue with manual setup."};
    }
}

} // namespace sfx::config_ui
