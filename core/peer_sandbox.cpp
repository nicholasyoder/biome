// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/peer_sandbox.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
extern "C" {
#include <sys/pidfd.h> // glibc's sys/pidfd.h lacks __BEGIN_DECLS
}
#include <sys/socket.h>
#include <unistd.h>

#ifndef SO_PEERPIDFD
#define SO_PEERPIDFD 77
#endif

namespace {

struct UniqueFd {
    int fd = -1;
    explicit UniqueFd(int f = -1) : fd(f) {}
    ~UniqueFd() {
        if (fd >= 0) {
            close(fd);
        }
    }
    UniqueFd(const UniqueFd &) = delete;
    UniqueFd &operator=(const UniqueFd &) = delete;
    int get() const { return fd; }
    explicit operator bool() const { return fd >= 0; }
};

// Returns true if the AppArmor/LSM label is clean (no "snap.*" prefix); fails closed on I/O errors.
bool apparmor_label_is_trusted(int proc_fd) {
    UniqueFd attr_fd(openat(proc_fd, "attr/apparmor/current",
                            O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!attr_fd && errno == ENOENT) {
        attr_fd.fd = openat(proc_fd, "attr/current",
                            O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    }
    if (!attr_fd) {
        return errno == ENOENT;
    }

    char buf[256];
    ssize_t n = 0;
    do {
        n = read(attr_fd.get(), buf, sizeof(buf) - 1);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        // Kernels with no LSM implementing attr/current return EINVAL on read.
        return errno == EINVAL;
    }
    if (n >= 5 && std::memcmp(buf, "snap.", 5) == 0) {
        return false;
    }
    return true;
}

// Checks for /meta/snap.yaml inside a non-host root without following symlinks on either component.
bool alternate_root_has_no_snap_yaml(int root_fd) {
    // Don't combine O_DIRECTORY with O_NOFOLLOW: Linux returns ENOTDIR for symlinks before ELOOP.
    UniqueFd meta_fd(openat(root_fd, "meta", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!meta_fd) {
        return errno == ENOENT;
    }
    struct stat meta_st = {};
    if (fstat(meta_fd.get(), &meta_st) != 0) {
        return false;
    }
    if (!S_ISDIR(meta_st.st_mode)) {
        return true;
    }
    UniqueFd snap_fd(openat(meta_fd.get(), "snap.yaml",
                            O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (snap_fd) {
        return false;
    }
    return errno == ENOENT;
}

} // namespace

bool peer_proc_is_trusted(int proc_fd, const struct stat &host_root) {
    if (proc_fd < 0) {
        return false;
    }

    // /proc/<pid>/root is a kernel magic symlink, so O_NOFOLLOW cannot be used here.
    // Non-dumpable or cross-UID peers fail with EACCES and therefore fail closed.
    UniqueFd root_fd(openat(proc_fd, "root", O_RDONLY | O_DIRECTORY | O_NONBLOCK | O_CLOEXEC));
    if (!root_fd) {
        return false;
    }

    UniqueFd flatpak_fd(openat(root_fd.get(), ".flatpak-info",
                               O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (flatpak_fd || errno != ENOENT) {
        return false;
    }

    if (!apparmor_label_is_trusted(proc_fd)) {
        return false;
    }

    struct stat peer_root = {};
    if (fstat(root_fd.get(), &peer_root) != 0) {
        return false;
    }
    if (peer_root.st_dev != host_root.st_dev || peer_root.st_ino != host_root.st_ino) {
        if (!alternate_root_has_no_snap_yaml(root_fd.get())) {
            return false;
        }
    }

    return true;
}

bool peer_socket_is_trusted(int client_fd, pid_t cred_pid) {
    if (client_fd < 0 || cred_pid <= 0) {
        return false;
    }

    int pidfd_raw = -1;
    socklen_t len = sizeof(pidfd_raw);
    if (getsockopt(client_fd, SOL_SOCKET, SO_PEERPIDFD, &pidfd_raw, &len) != 0 || pidfd_raw < 0) {
        return false;
    }
    UniqueFd pidfd(pidfd_raw);

    pid_t pidfd_pid = pidfd_getpid(pidfd.get());
    if (pidfd_pid <= 0 || pidfd_pid != cred_pid) {
        return false;
    }

    struct stat host_root = {};
    if (stat("/", &host_root) != 0) {
        return false;
    }

    char proc_path[64];
    std::snprintf(proc_path, sizeof(proc_path), "/proc/%d", static_cast<int>(pidfd_pid));
    UniqueFd proc_fd(open(proc_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!proc_fd) {
        return false;
    }

    if (!peer_proc_is_trusted(proc_fd.get(), host_root)) {
        return false;
    }

    // Re-check liveness after reading /proc/<pid> to rule out PID reuse mid-check.
    pollfd pfd = {};
    pfd.fd = pidfd.get();
    pfd.events = POLLIN;
    int pr = 0;
    do {
        pr = poll(&pfd, 1, 0);
    } while (pr < 0 && errno == EINTR);
    return pr == 0;
}
