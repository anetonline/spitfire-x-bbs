#pragma once

#include "ftn_external_files.hpp"

#include <memory>
#include <stdexcept>

namespace sfx::platform::external_ftn::native {

inline void require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

application::FtnExternalPathStyle path_style();
void directory(const std::filesystem::path& path, bool create);
void require_installation_layout(const std::filesystem::path& root);
void private_profile_root(const std::filesystem::path& root);
void require_preparing_account();
std::string recorder_command(std::string command);

class File {
public:
    explicit File(const std::filesystem::path& path, bool create = false,
                  bool writable = false, bool secret = false);
    ~File();
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    std::uint64_t size() const;
    std::uint64_t timestamp() const;
    std::size_t read(char* data, std::size_t capacity);
    void write(std::string_view bytes);
    void flush();
    void verify() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

void flush_parent(const std::filesystem::path& path);
void reconcile_metadata_pair(const std::filesystem::path& path);
void publish_metadata(const std::filesystem::path& stage, const std::filesystem::path& path,
                      const std::function<void(std::string_view)>& boundary);
void rename_owned(const std::filesystem::path& from, const std::filesystem::path& to, bool replace);
void remove_busy(const std::filesystem::path& path);

}
