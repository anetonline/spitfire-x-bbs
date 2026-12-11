#pragma once
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#if defined(__FreeBSD__)
#include <sys/procctl.h>
#else
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace sfx::platform::linux_host {
inline int rename_without_replacement(int source_directory, const char* source,
    int target_directory, const char* target) noexcept {
#if defined(__FreeBSD__)
    return ::renameat2(source_directory, source, target_directory, target, AT_RENAME_NOREPLACE);
#else
    return static_cast<int>(::syscall(SYS_renameat2, source_directory, source, target_directory, target, 1U));
#endif
}

inline int exchange_names(int source_directory, const char* source,
    int target_directory, const char* target) noexcept {
#if defined(__FreeBSD__)
#if defined(AT_RENAME_EXCHANGE)
    return ::renameat2(source_directory, source, target_directory, target, AT_RENAME_EXCHANGE);
#else
    (void)source_directory;
    (void)source;
    (void)target_directory;
    (void)target;
    errno = ENOTSUP;
    return -1;
#endif
#else
    return static_cast<int>(::syscall(SYS_renameat2, source_directory, source, target_directory, target, 2U));
#endif
}

inline int arm_parent_death_signal() noexcept {
#if defined(__FreeBSD__)
    int signal = SIGKILL;
    return ::procctl(P_PID, 0, PROC_PDEATHSIG_CTL, &signal);
#else
    return ::prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
}

inline bool same_object(const struct stat& a, const struct stat& b) noexcept {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
}
