#pragma once

#include "sfx/application/local_control_protocol.hpp"
#include "sfx/platform/linux/private_files.hpp"
#include <atomic>
#include <functional>
#if defined(__FreeBSD__)
#include <sys/stat.h>
#endif

namespace sfx::platform::linux_host {

// Owner-only typed frames. Linux uses an abstract socket. FreeBSD locates its
// socket relative to the pinned private Management directory.
class LinuxLocalControlServer final {
public:
    using Handler=std::function<std::optional<application::LocalControlFrame>(application::LocalControlFrame&)>;
    explicit LinuxLocalControlServer(std::filesystem::path management_directory);
    ~LinuxLocalControlServer();
    LinuxLocalControlServer(const LinuxLocalControlServer&)=delete;
    LinuxLocalControlServer& operator=(const LinuxLocalControlServer&)=delete;
    bool open();
    // Called by the owning control thread. Slow/incomplete peers have one total
    // five-second frame deadline; stop interrupts transport waits. A dispatched
    // typed transaction finishes normally before ownership can be released.
    bool serve_one(const std::atomic<bool>& stop, const Handler&);
    void close() noexcept;
private:
    std::filesystem::path directory_;
    InstallationLock ownership_;
    FileDescriptor listener_, directory_pin_;
#if defined(__FreeBSD__)
    std::string socket_leaf_;
    struct stat socket_stamp_{};
#endif
};

std::optional<application::LocalControlFrame> exchange_local_control(
    const std::filesystem::path& management_directory,
    const application::LocalControlFrame& request,
    application::LocalControlMessageType expected_response,
    const std::atomic<bool>& stop, std::uint32_t timeout_millis=5000);

} // namespace sfx::platform::linux_host
