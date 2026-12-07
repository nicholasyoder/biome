// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/supervisor.h"

#include "core/lock_state.h"

#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

constexpr int kMaxWaylandSlot = 32;
constexpr int64_t kDirectShutdownGraceMs = 5000;
constexpr int64_t kOrphanGraceMs = 2000;
constexpr int64_t kKillReapGraceMs = 500;
constexpr size_t kMaxDescendants = 512;

volatile sig_atomic_t g_ppoll_term_sig = 0;

void noop_signal_handler(int sig) {
    if (sig == SIGTERM || sig == SIGINT || sig == SIGHUP) {
        g_ppoll_term_sig = sig;
    }
}

int64_t monotonic_ms() {
    timespec ts = {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + static_cast<int64_t>(ts.tv_nsec) / 1000000;
}

void log_msg(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    fprintf(stderr, "[biome-supervise] ");
    vfprintf(stderr, fmt, args);
    fputc('\n', stderr);
    fflush(stderr);
    va_end(args);
}

bool write_all(int fd, const char *buf, size_t len) {
    size_t written = 0;
    while (written < len) {
        const ssize_t n = write(fd, buf + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        written += static_cast<size_t>(n);
    }
    return true;
}

bool clear_cloexec(int fd) {
    const int flags = fcntl(fd, F_GETFD);
    return flags >= 0 && fcntl(fd, F_SETFD, flags & ~FD_CLOEXEC) == 0;
}

bool parse_positive_pid(const char *s, pid_t *out) {
    if (s == nullptr || s[0] == '\0') {
        return false;
    }
    unsigned long long val = 0;
    for (const char *p = s; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        val = val * 10 + static_cast<unsigned long long>(*p - '0');
        if (val > static_cast<unsigned long long>(INT_MAX)) {
            return false;
        }
    }
    if (val == 0) {
        return false;
    }
    *out = static_cast<pid_t>(val);
    return true;
}

bool pid_in_list(pid_t pid, const pid_t *list, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (list[i] == pid) {
            return true;
        }
    }
    return false;
}

void reset_child_signals(const sigset_t &orig_mask) {
    struct sigaction sa = {};
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGHUP, &sa, nullptr);
    sigaction(SIGCHLD, &sa, nullptr);
    sigaction(SIGPIPE, &sa, nullptr);
    sigprocmask(SIG_SETMASK, &orig_mask, nullptr);
}

bool resolve_self_exe(const char *argv0, char *out, size_t out_size) {
    if (out_size < 2) {
        return false;
    }
    const ssize_t n = readlink("/proc/self/exe", out, out_size - 1);
    if (n > 0) {
        out[n] = '\0';
        // Avoid executing a stale path if the binary was unlinked on disk.
        constexpr const char kDeleted[] = " (deleted)";
        constexpr size_t kDeletedLen = sizeof(kDeleted) - 1;
        if (static_cast<size_t>(n) <= kDeletedLen ||
            strcmp(out + n - kDeletedLen, kDeleted) != 0) {
            return true;
        }
    }
    if (argv0 == nullptr || argv0[0] == '\0' || strlen(argv0) >= out_size) {
        return false;
    }
    strcpy(out, argv0);
    return true;
}

int status_to_exit_code(int status) {
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return 1;
}

bool parse_uint64_line(std::string_view text, std::string_view key, uint64_t *out) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const std::string_view line = text.substr(pos, end - pos);
        if (line.size() > key.size() && line.substr(0, key.size()) == key &&
            line[key.size()] == '=') {
            const std::string_view val_sv = line.substr(key.size() + 1);
            if (val_sv.empty()) {
                return false;
            }
            uint64_t val = 0;
            for (char c : val_sv) {
                if (c < '0' || c > '9') {
                    return false;
                }
                if (val > (UINT64_MAX - static_cast<uint64_t>(c - '0')) / 10) {
                    return false;
                }
                val = val * 10 + static_cast<uint64_t>(c - '0');
            }
            *out = val;
            return true;
        }
        pos = end + 1;
    }
    return false;
}

uint32_t read_coalesced_count(int runtime_fd, pid_t supervisor_pid) {
    const int fd = openat(runtime_fd, kCrashIncidentFilename, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        return 0;
    }
    struct stat st = {};
    char buf[512] = {};
    ssize_t n = -1;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid()) {
        n = read(fd, buf, sizeof(buf) - 1);
    }
    close(fd);
    if (n <= 0) {
        return 0;
    }
    const std::string_view sv(buf, static_cast<size_t>(n));
    uint64_t prev_pid = 0;
    uint64_t prev_count = 0;
    if (!parse_uint64_line(sv, "supervisor_pid", &prev_pid) ||
        prev_pid != static_cast<uint64_t>(supervisor_pid) ||
        !parse_uint64_line(sv, "count", &prev_count)) {
        return 0;
    }
    return prev_count > UINT32_MAX - 1 ? UINT32_MAX - 1 : static_cast<uint32_t>(prev_count);
}

// Reaps any exited children, updating compositor/session state when matched.
struct ReapedState {
    bool compositor_exited = false;
    int compositor_status = 0;
    bool session_exited = false;
    int session_status = 0;
};

void reap_children(pid_t &compositor_pid, pid_t &session_pid, ReapedState *out) {
    int status = 0;
    pid_t pid = -1;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        if (pid == compositor_pid) {
            compositor_pid = -1;
            if (out != nullptr) {
                out->compositor_exited = true;
                out->compositor_status = status;
            }
        } else if (pid == session_pid) {
            session_pid = -1;
            if (out != nullptr) {
                out->session_exited = true;
                out->session_status = status;
            }
        }
    }
}

void wait_for_direct_children(const sigset_t &blocked_mask, pid_t &compositor_pid,
                              pid_t &session_pid, int64_t grace_ms) {
    const int64_t deadline = monotonic_ms() + grace_ms;
    while (compositor_pid > 0 || session_pid > 0) {
        reap_children(compositor_pid, session_pid, nullptr);
        if (compositor_pid <= 0 && session_pid <= 0) {
            return;
        }
        const int64_t rem = deadline - monotonic_ms();
        if (rem <= 0) {
            break;
        }
        timespec ts = {};
        ts.tv_sec = rem / 1000;
        ts.tv_nsec = (rem % 1000) * 1000000;
        siginfo_t si = {};
        (void)sigtimedwait(&blocked_mask, &si, &ts);
    }

    if (compositor_pid > 0) {
        log_msg("Compositor did not exit in time; sending SIGKILL");
        kill(compositor_pid, SIGKILL);
    }
    if (session_pid > 0) {
        log_msg("Session command did not exit in time; sending SIGKILL");
        kill(session_pid, SIGKILL);
    }

    const int64_t kill_deadline = monotonic_ms() + kKillReapGraceMs;
    while (compositor_pid > 0 || session_pid > 0) {
        reap_children(compositor_pid, session_pid, nullptr);
        if (compositor_pid <= 0 && session_pid <= 0) {
            return;
        }
        const int64_t rem = kill_deadline - monotonic_ms();
        if (rem <= 0) {
            break;
        }
        timespec ts = {};
        ts.tv_sec = rem / 1000;
        ts.tv_nsec = (rem % 1000) * 1000000;
        siginfo_t si = {};
        (void)sigtimedwait(&blocked_mask, &si, &ts);
    }
}

// Reaps remaining subreaper descendants: SIGTERM -> 2 s grace -> SIGKILL.
void reap_orphan_descendants(const sigset_t &blocked_mask) {
    while (waitpid(-1, nullptr, WNOHANG) > 0) {
    }

    pid_t pids[kMaxDescendants];
    const pid_t self = getpid();
    size_t count = collect_proc_descendants(self, pids, kMaxDescendants);
    if (count == 0) {
        return;
    }

    log_msg("Sending SIGTERM to %zu remaining descendant(s)", count);
    for (size_t i = 0; i < count; ++i) {
        kill(pids[i], SIGTERM);
    }

    const int64_t deadline = monotonic_ms() + kOrphanGraceMs;
    while (true) {
        while (waitpid(-1, nullptr, WNOHANG) > 0) {
        }
        count = collect_proc_descendants(self, pids, kMaxDescendants);
        if (count == 0) {
            return;
        }
        const int64_t rem = deadline - monotonic_ms();
        if (rem <= 0) {
            break;
        }
        const int64_t slice = rem < 100 ? rem : 100;
        timespec ts = {};
        ts.tv_sec = slice / 1000;
        ts.tv_nsec = (slice % 1000) * 1000000;
        siginfo_t si = {};
        (void)sigtimedwait(&blocked_mask, &si, &ts);
    }

    // Re-scan before SIGKILL so we never signal a reused PID.
    count = collect_proc_descendants(self, pids, kMaxDescendants);
    if (count == 0) {
        return;
    }
    log_msg("Sending SIGKILL to %zu stubborn descendant(s)", count);
    for (size_t i = 0; i < count; ++i) {
        kill(pids[i], SIGKILL);
    }

    const int64_t kill_deadline = monotonic_ms() + kKillReapGraceMs;
    while (true) {
        while (waitpid(-1, nullptr, WNOHANG) > 0) {
        }
        if (collect_proc_descendants(self, pids, kMaxDescendants) == 0) {
            return;
        }
        const int64_t rem = kill_deadline - monotonic_ms();
        if (rem <= 0) {
            break;
        }
        const int64_t slice = rem < 50 ? rem : 50;
        timespec ts = {};
        ts.tv_sec = slice / 1000;
        ts.tv_nsec = (slice % 1000) * 1000000;
        siginfo_t si = {};
        (void)sigtimedwait(&blocked_mask, &si, &ts);
    }
}

pid_t spawn_compositor(const char *exe_path, const char *argv0, const RuntimeSocket &sock,
                       int lock_state_fd, const sigset_t &orig_mask, int *ready_read_fd) {
    int pipe_fds[2] = {-1, -1};
    if (pipe2(pipe_fds, O_CLOEXEC | O_NONBLOCK) != 0) {
        log_msg("pipe2 failed: %s", strerror(errno));
        return -1;
    }

    fflush(stderr);
    fflush(stdout);
    const pid_t pid = fork();
    if (pid < 0) {
        log_msg("fork compositor failed: %s", strerror(errno));
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return -1;
    }
    if (pid == 0) {
        reset_child_signals(orig_mask);
        close(pipe_fds[0]);

        // Clear O_NONBLOCK on write end and FD_CLOEXEC only on explicit handoff fds.
        const int fl = fcntl(pipe_fds[1], F_GETFL);
        if (fl >= 0) {
            (void)fcntl(pipe_fds[1], F_SETFL, fl & ~O_NONBLOCK);
        }
        if (!clear_cloexec(sock.socket_fd) || !clear_cloexec(lock_state_fd) ||
            !clear_cloexec(pipe_fds[1])) {
            _exit(kBiomeExitFatal);
        }

        setenv("QT_WAYLAND_RECONNECT", "1", 1);

        char arg_sock[64];
        char arg_disp[64];
        char arg_lock[64];
        char arg_ready[64];
        snprintf(arg_sock, sizeof(arg_sock), "--socket-fd=%d", sock.socket_fd);
        snprintf(arg_disp, sizeof(arg_disp), "--display-name=%s", sock.display_name);
        snprintf(arg_lock, sizeof(arg_lock), "--lock-state-fd=%d", lock_state_fd);
        snprintf(arg_ready, sizeof(arg_ready), "--ready-fd=%d", pipe_fds[1]);

        char *const child_argv[] = {
            const_cast<char *>(argv0 != nullptr && argv0[0] != '\0' ? argv0 : "biome"),
            arg_sock,
            arg_disp,
            arg_lock,
            arg_ready,
            nullptr,
        };
        execv(exe_path, child_argv);
        _exit(kBiomeExitFatal);
    }

    close(pipe_fds[1]);
    *ready_read_fd = pipe_fds[0];
    return pid;
}

pid_t spawn_session_cmd(const char *startup_cmd, const char *wayland_display,
                        const char *x11_display, const sigset_t &orig_mask) {
    fflush(stderr);
    fflush(stdout);
    const pid_t pid = fork();
    if (pid < 0) {
        log_msg("fork startup command failed: %s", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        reset_child_signals(orig_mask);
        setenv("WAYLAND_DISPLAY", wayland_display, 1);
        setenv("QT_WAYLAND_RECONNECT", "1", 1);
        if (x11_display != nullptr && x11_display[0] != '\0') {
            setenv("DISPLAY", x11_display, 1);
        } else {
            unsetenv("DISPLAY");
        }
        execl("/bin/sh", "/bin/sh", "-c", startup_cmd, static_cast<char *>(nullptr));
        _exit(127);
    }
    return pid;
}

bool parse_ready_line(std::string_view line, char *out_x11, size_t out_x11_size) {
    if (out_x11 != nullptr && out_x11_size > 0) {
        out_x11[0] = '\0';
    }
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
        line.remove_suffix(1);
    }
    if (line == "READY") {
        return true;
    }
    constexpr std::string_view kPrefix = "READY ";
    if (line.size() > kPrefix.size() && line.substr(0, kPrefix.size()) == kPrefix) {
        const std::string_view disp = line.substr(kPrefix.size());
        if (out_x11 != nullptr && disp.size() < out_x11_size) {
            memcpy(out_x11, disp.data(), disp.size());
            out_x11[disp.size()] = '\0';
        }
        return true;
    }
    return false;
}

} // namespace

bool CrashLoopTracker::record_crash(int64_t now_ms) {
    size_t kept = 0;
    for (size_t i = 0; i < count; ++i) {
        if (now_ms >= times_ms[i] && (now_ms - times_ms[i]) < kCrashLoopWindowMs) {
            times_ms[kept++] = times_ms[i];
        }
    }
    count = kept;
    if (count < kCap) {
        times_ms[count++] = now_ms;
    }
    return count >= kCrashLoopLimit;
}

bool supervisor_acquire_runtime_socket(const char *runtime_dir, RuntimeSocket *out) {
    if (out == nullptr) {
        return false;
    }
    *out = RuntimeSocket{};

    if (runtime_dir == nullptr || runtime_dir[0] != '/') {
        log_msg("XDG_RUNTIME_DIR is unset or not an absolute path");
        return false;
    }

    const int runtime_fd = open(runtime_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (runtime_fd < 0) {
        log_msg("Failed to open XDG_RUNTIME_DIR (%s): %s", runtime_dir, strerror(errno));
        return false;
    }

    struct stat dir_st = {};
    if (fstat(runtime_fd, &dir_st) != 0 || !S_ISDIR(dir_st.st_mode) ||
        dir_st.st_uid != geteuid() || (dir_st.st_mode & 0077) != 0) {
        log_msg("XDG_RUNTIME_DIR (%s) is not a private directory owned by UID %u",
                runtime_dir, static_cast<unsigned>(geteuid()));
        close(runtime_fd);
        return false;
    }

    for (int slot = 0; slot < kMaxWaylandSlot; ++slot) {
        char sock_name[32];
        char lock_name[40];
        snprintf(sock_name, sizeof(sock_name), "wayland-%d", slot);
        snprintf(lock_name, sizeof(lock_name), "wayland-%d.lock", slot);

        const int lock_fd = openat(runtime_fd, lock_name,
                                   O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (lock_fd < 0) {
            continue;
        }
        struct stat lock_st = {};
        if (fstat(lock_fd, &lock_st) != 0 || !S_ISREG(lock_st.st_mode) ||
            lock_st.st_uid != geteuid() || flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
            close(lock_fd);
            continue;
        }

        // Only remove a stale socket owned by our UID; refuse symlinks/non-sockets.
        struct stat sock_st = {};
        if (fstatat(runtime_fd, sock_name, &sock_st, AT_SYMLINK_NOFOLLOW) == 0) {
            if (!S_ISSOCK(sock_st.st_mode) || sock_st.st_uid != geteuid() ||
                (unlinkat(runtime_fd, sock_name, 0) != 0 && errno != ENOENT)) {
                close(lock_fd);
                continue;
            }
        } else if (errno != ENOENT) {
            close(lock_fd);
            continue;
        }

        const int sock_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (sock_fd < 0) {
            close(lock_fd);
            close(runtime_fd);
            return false;
        }

        sockaddr_un addr = {};
        addr.sun_family = AF_UNIX;
        const int path_len = snprintf(addr.sun_path, sizeof(addr.sun_path),
                                      "/proc/self/fd/%d/%s", runtime_fd, sock_name);
        if (path_len < 0 || static_cast<size_t>(path_len) >= sizeof(addr.sun_path)) {
            close(sock_fd);
            close(lock_fd);
            continue;
        }

        const socklen_t addr_len =
            static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + static_cast<size_t>(path_len) + 1);
        if (bind(sock_fd, reinterpret_cast<const sockaddr *>(&addr), addr_len) != 0 ||
            listen(sock_fd, 128) != 0) {
            close(sock_fd);
            close(lock_fd);
            continue;
        }

        out->runtime_fd = runtime_fd;
        out->lock_fd = lock_fd;
        out->socket_fd = sock_fd;
        strcpy(out->display_name, sock_name);
        return true;
    }

    log_msg("No free wayland-0..%d socket slot in %s", kMaxWaylandSlot - 1, runtime_dir);
    close(runtime_fd);
    return false;
}

void supervisor_release_runtime_socket(RuntimeSocket *sock) {
    if (sock == nullptr) {
        return;
    }
    // Unlink socket and lock while still holding lock_fd so another compositor can't race.
    if (sock->runtime_fd >= 0 && sock->display_name[0] != '\0') {
        unlinkat(sock->runtime_fd, sock->display_name, 0);
        char lock_name[40];
        snprintf(lock_name, sizeof(lock_name), "%s.lock", sock->display_name);
        unlinkat(sock->runtime_fd, lock_name, 0);
    }
    if (sock->socket_fd >= 0) {
        close(sock->socket_fd);
    }
    if (sock->lock_fd >= 0) {
        close(sock->lock_fd);
    }
    if (sock->runtime_fd >= 0) {
        close(sock->runtime_fd);
    }
    *sock = RuntimeSocket{};
}

bool supervisor_write_incident_marker(int runtime_fd, const char *display_name,
                                      pid_t supervisor_pid, int exit_status,
                                      int term_signal, int64_t epoch_sec) {
    if (runtime_fd < 0 || display_name == nullptr) {
        return false;
    }

    const uint32_t count = read_coalesced_count(runtime_fd, supervisor_pid) + 1;

    time_t t = static_cast<time_t>(epoch_sec);
    struct tm utc = {};
    char iso[32] = "1970-01-01T00:00:00Z";
    if (gmtime_r(&t, &utc) != nullptr) {
        strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%SZ", &utc);
    }

    char payload[512];
    const int n = snprintf(payload, sizeof(payload),
                           "timestamp=%s\n"
                           "epoch=%lld\n"
                           "display=%s\n"
                           "supervisor_pid=%ld\n"
                           "signal=%d\n"
                           "exit_status=%d\n"
                           "count=%u\n",
                           iso,
                           static_cast<long long>(epoch_sec),
                           display_name,
                           static_cast<long>(supervisor_pid),
                           term_signal,
                           exit_status,
                           count);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(payload)) {
        return false;
    }

    static uint32_t seq = 0;
    char tmp_name[80];
    snprintf(tmp_name, sizeof(tmp_name), ".%s.tmp.%ld.%u",
             kCrashIncidentFilename, static_cast<long>(supervisor_pid), ++seq);

    const int tmp_fd = openat(runtime_fd, tmp_name,
                              O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (tmp_fd < 0) {
        return false;
    }
    const bool ok = write_all(tmp_fd, payload, static_cast<size_t>(n));
    close(tmp_fd);
    if (!ok) {
        unlinkat(runtime_fd, tmp_name, 0);
        return false;
    }
    if (renameat(runtime_fd, tmp_name, runtime_fd, kCrashIncidentFilename) != 0) {
        unlinkat(runtime_fd, tmp_name, 0);
        return false;
    }
    return true;
}

bool parse_proc_stat_ppid(std::string_view stat_content, pid_t *out_ppid, char *out_state) {
    if (out_ppid == nullptr) {
        return false;
    }
    // comm in /proc/<pid>/stat can contain spaces and ')'; locate the final ')'.
    const size_t rparen = stat_content.rfind(')');
    if (rparen == std::string_view::npos || rparen + 4 >= stat_content.size()) {
        return false;
    }
    if (stat_content[rparen + 1] != ' ' || stat_content[rparen + 3] != ' ') {
        return false;
    }
    const char state = stat_content[rparen + 2];
    size_t i = rparen + 4;
    if (i >= stat_content.size() || stat_content[i] < '0' || stat_content[i] > '9') {
        return false;
    }
    unsigned long long ppid = 0;
    while (i < stat_content.size() && stat_content[i] >= '0' && stat_content[i] <= '9') {
        ppid = ppid * 10 + static_cast<unsigned long long>(stat_content[i] - '0');
        if (ppid > static_cast<unsigned long long>(INT_MAX)) {
            return false;
        }
        ++i;
    }
    if (i < stat_content.size() && stat_content[i] != ' ' && stat_content[i] != '\n') {
        return false;
    }
    *out_ppid = static_cast<pid_t>(ppid);
    if (out_state != nullptr) {
        *out_state = state;
    }
    return true;
}

size_t collect_proc_descendants(pid_t root_pid, pid_t *out_pids, size_t max_pids,
                                const char *proc_root) {
    if (root_pid <= 0 || out_pids == nullptr || max_pids == 0 || proc_root == nullptr) {
        return 0;
    }

    size_t count = 0;
    char dent_buf[8192];
    char stat_buf[512];

    // Bounded multi-pass walk catches multi-level descendant trees with zero heap allocation.
    for (int pass = 0; pass < 8 && count < max_pids; ++pass) {
        bool added = false;
        const int proc_fd = open(proc_root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (proc_fd < 0) {
            break;
        }

        while (count < max_pids) {
            const long nread = syscall(SYS_getdents64, proc_fd, dent_buf, sizeof(dent_buf));
            if (nread <= 0) {
                break;
            }
            long bpos = 0;
            while (bpos < nread && count < max_pids) {
                // linux_dirent64 layout: u64 d_ino, s64 d_off, u16 d_reclen, u8 d_type, char d_name[].
                constexpr size_t kReclenOff = 16;
                constexpr size_t kNameOff = 19;
                if (bpos + static_cast<long>(kNameOff) > nread) {
                    break;
                }
                unsigned short reclen = 0;
                memcpy(&reclen, dent_buf + bpos + kReclenOff, sizeof(reclen));
                if (reclen < kNameOff || bpos + static_cast<long>(reclen) > nread) {
                    break;
                }
                const char *d_name = dent_buf + bpos + kNameOff;
                const size_t max_name = reclen - kNameOff;
                const size_t name_len = strnlen(d_name, max_name);
                bpos += static_cast<long>(reclen);

                if (name_len == 0 || name_len == max_name) {
                    continue;
                }
                pid_t pid = 0;
                if (!parse_positive_pid(d_name, &pid) || pid == root_pid ||
                    pid_in_list(pid, out_pids, count)) {
                    continue;
                }

                // "<pid>/stat" without stdio/heap.
                char rel[32];
                if (name_len + 6 > sizeof(rel)) {
                    continue;
                }
                memcpy(rel, d_name, name_len);
                memcpy(rel + name_len, "/stat", 6);

                const int stat_fd = openat(proc_fd, rel, O_RDONLY | O_CLOEXEC);
                if (stat_fd < 0) {
                    continue;
                }
                const ssize_t sn = read(stat_fd, stat_buf, sizeof(stat_buf) - 1);
                close(stat_fd);
                if (sn <= 0) {
                    continue;
                }

                pid_t ppid = 0;
                char state = 0;
                if (!parse_proc_stat_ppid(std::string_view(stat_buf, static_cast<size_t>(sn)),
                                          &ppid, &state) || state == 'Z') {
                    continue;
                }
                if (ppid == root_pid || pid_in_list(ppid, out_pids, count)) {
                    out_pids[count++] = pid;
                    added = true;
                }
            }
        }
        close(proc_fd);
        if (!added) {
            break;
        }
    }
    return count;
}

int supervisor_run(const char *argv0, const char *startup_cmd) {
    // Rename /proc/<pid>/comm so `pkill -x biome` only targets the compositor child.
    (void)prctl(PR_SET_NAME, "biome-supervise", 0, 0, 0);
    if (prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0) {
        log_msg("prctl(PR_SET_CHILD_SUBREAPER) failed: %s", strerror(errno));
    }

    char exe_path[PATH_MAX];
    if (!resolve_self_exe(argv0, exe_path, sizeof(exe_path))) {
        log_msg("Failed to resolve biome executable path");
        return 1;
    }

    // Install no-op handlers (never SIG_IGN) and block before forking anything.
    g_ppoll_term_sig = 0;
    struct sigaction sa = {};
    sa.sa_handler = noop_signal_handler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGHUP, &sa, nullptr);
    sigaction(SIGCHLD, &sa, nullptr);

    struct sigaction ign = {};
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    sigaction(SIGPIPE, &ign, nullptr);

    sigset_t blocked_mask;
    sigemptyset(&blocked_mask);
    sigaddset(&blocked_mask, SIGTERM);
    sigaddset(&blocked_mask, SIGINT);
    sigaddset(&blocked_mask, SIGHUP);
    sigaddset(&blocked_mask, SIGCHLD);

    sigset_t orig_mask;
    if (sigprocmask(SIG_BLOCK, &blocked_mask, &orig_mask) != 0) {
        log_msg("sigprocmask failed: %s", strerror(errno));
        return 1;
    }
    // Unblocked mask for ppoll() while waiting on compositor readiness.
    sigset_t ppoll_mask = orig_mask;
    sigdelset(&ppoll_mask, SIGTERM);
    sigdelset(&ppoll_mask, SIGINT);
    sigdelset(&ppoll_mask, SIGHUP);
    sigdelset(&ppoll_mask, SIGCHLD);

    RuntimeSocket sock;
    if (!supervisor_acquire_runtime_socket(getenv("XDG_RUNTIME_DIR"), &sock)) {
        return 1;
    }

    const int lock_state_fd = lock_state_create_memfd();
    if (lock_state_fd < 0) {
        log_msg("Failed to create sealed lock-state memfd: %s", strerror(errno));
        supervisor_release_runtime_socket(&sock);
        return 1;
    }

    log_msg("Supervising Biome on WAYLAND_DISPLAY=%s", sock.display_name);

    CrashLoopTracker crash_tracker;
    pid_t compositor_pid = -1;
    pid_t session_pid = -1;
    bool session_started = false;
    int ready_fd = -1;
    char ready_buf[128] = {};
    size_t ready_len = 0;

    int exit_code = 0;
    bool shutting_down = false;

    auto start_compositor = [&]() -> bool {
        ready_len = 0;
        compositor_pid = spawn_compositor(exe_path, argv0, sock, lock_state_fd, orig_mask, &ready_fd);
        return compositor_pid > 0;
    };

    if (!start_compositor()) {
        close(lock_state_fd);
        supervisor_release_runtime_socket(&sock);
        return 1;
    }

    while (!shutting_down) {
        int term_sig = 0;
        if (g_ppoll_term_sig != 0) {
            term_sig = g_ppoll_term_sig;
            g_ppoll_term_sig = 0;
        }

        // Drain any already-pending signals non-blockingly before waiting.
        timespec zero_ts = {0, 0};
        siginfo_t si = {};
        while (true) {
            const int sig = sigtimedwait(&blocked_mask, &si, &zero_ts);
            if (sig < 0) {
                break;
            }
            if (sig == SIGTERM || sig == SIGINT || sig == SIGHUP) {
                term_sig = sig;
            }
        }

        ReapedState reaped;
        reap_children(compositor_pid, session_pid, &reaped);

        if (term_sig != 0) {
            log_msg("Received signal %d; shutting down session", term_sig);
            shutting_down = true;
            exit_code = 0;
            break;
        }

        if (reaped.session_exited) {
            log_msg("Session command exited (status %d); terminating Biome",
                    status_to_exit_code(reaped.session_status));
            shutting_down = true;
            exit_code = status_to_exit_code(reaped.session_status);
            break;
        }

        if (reaped.compositor_exited) {
            if (ready_fd >= 0) {
                close(ready_fd);
                ready_fd = -1;
            }
            const int st = reaped.compositor_status;
            if (WIFEXITED(st) && WEXITSTATUS(st) == 0) {
                log_msg("Biome exited cleanly; ending session");
                shutting_down = true;
                exit_code = 0;
                break;
            }
            if (WIFEXITED(st) && WEXITSTATUS(st) == kBiomeExitFatal) {
                log_msg("Biome exited with non-restartable fatal status %d; ending session",
                        kBiomeExitFatal);
                shutting_down = true;
                exit_code = kBiomeExitFatal;
                break;
            }

            const int sig = WIFSIGNALED(st) ? WTERMSIG(st) : 0;
            const int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
            const bool loop_hit = crash_tracker.record_crash(monotonic_ms());
            if (sig != 0) {
                log_msg("Biome crashed with signal %d (%zu/%zu in %llds)",
                        sig, crash_tracker.count, kCrashLoopLimit,
                        static_cast<long long>(kCrashLoopWindowMs / 1000));
            } else {
                log_msg("Biome exited abnormally with status %d (%zu/%zu in %llds)",
                        code, crash_tracker.count, kCrashLoopLimit,
                        static_cast<long long>(kCrashLoopWindowMs / 1000));
            }

            if (loop_hit) {
                log_msg("Crash-loop limit reached (%zu crashes in %llds); ending session",
                        kCrashLoopLimit, static_cast<long long>(kCrashLoopWindowMs / 1000));
                shutting_down = true;
                exit_code = 1;
                break;
            }

            if (!supervisor_write_incident_marker(sock.runtime_fd, sock.display_name, getpid(),
                                                  code, sig, static_cast<int64_t>(time(nullptr)))) {
                log_msg("Warning: failed to write crash incident marker");
            }
            if (!start_compositor()) {
                shutting_down = true;
                exit_code = 1;
                break;
            }
            continue;
        }

        if (ready_fd >= 0) {
            pollfd pfd = {};
            pfd.fd = ready_fd;
            pfd.events = POLLIN;
            const int pr = ppoll(&pfd, 1, nullptr, &ppoll_mask);
            if (pr > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR))) {
                bool got_ready = false;
                bool closed = false;
                while (ready_len < sizeof(ready_buf) - 1) {
                    const ssize_t n = read(ready_fd, ready_buf + ready_len,
                                           sizeof(ready_buf) - 1 - ready_len);
                    if (n > 0) {
                        ready_len += static_cast<size_t>(n);
                        if (memchr(ready_buf, '\n', ready_len) != nullptr) {
                            got_ready = true;
                            break;
                        }
                    } else if (n == 0) {
                        closed = true;
                        break;
                    } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        break;
                    } else if (errno != EINTR) {
                        closed = true;
                        break;
                    }
                }
                if (got_ready || closed || ready_len >= sizeof(ready_buf) - 1) {
                    close(ready_fd);
                    ready_fd = -1;
                    char x11_display[64] = {};
                    if (parse_ready_line(std::string_view(ready_buf, ready_len),
                                         x11_display, sizeof(x11_display))) {
                        if (startup_cmd != nullptr && !session_started) {
                            session_started = true;
                            session_pid = spawn_session_cmd(startup_cmd, sock.display_name,
                                                            x11_display, orig_mask);
                            if (session_pid < 0) {
                                shutting_down = true;
                                exit_code = 1;
                                break;
                            }
                        }
                    }
                }
            }
        } else {
            const int sig = sigtimedwait(&blocked_mask, &si, nullptr);
            if (sig == SIGTERM || sig == SIGINT || sig == SIGHUP) {
                log_msg("Received signal %d; shutting down session", sig);
                shutting_down = true;
                exit_code = 0;
                break;
            }
        }
    }

    if (ready_fd >= 0) {
        close(ready_fd);
        ready_fd = -1;
    }

    if (session_pid > 0) {
        kill(session_pid, SIGTERM);
    }
    if (compositor_pid > 0) {
        kill(compositor_pid, SIGTERM);
    }
    wait_for_direct_children(blocked_mask, compositor_pid, session_pid, kDirectShutdownGraceMs);
    reap_orphan_descendants(blocked_mask);

    close(lock_state_fd);
    supervisor_release_runtime_socket(&sock);
    return exit_code;
}
