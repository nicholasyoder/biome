// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/peer_sandbox.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

struct TempDir {
    fs::path path;
    TempDir() {
        std::string tmpl = "/tmp/biome-peer-test.XXXXXX";
        char *made = mkdtemp(tmpl.data());
        if (!made) {
            std::perror("mkdtemp");
            std::exit(EXIT_FAILURE);
        }
        path = made;
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_file(const fs::path &p, const char *content) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p);
    out << content;
}

bool check_fake_proc(const fs::path &proc_dir, const struct stat &host_root) {
    int fd = open(proc_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    expect(fd >= 0, "open fake proc_dir");
    if (fd < 0) {
        return false;
    }
    bool res = peer_proc_is_trusted(fd, host_root);
    close(fd);
    return res;
}

// Runs a child that connects to an AF_UNIX listener, optionally drops dumpable
// or exits before the parent calls peer_socket_is_trusted().
bool run_child_socket_case(bool drop_dumpable, bool exit_before_check) {
    TempDir tmp;
    fs::path sock_path = tmp.path / "s.sock";

    int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    expect(lfd >= 0, "socket");
    sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, sock_path.c_str(), sizeof(addr.sun_path) - 1);
    expect(bind(lfd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0, "bind");
    expect(listen(lfd, 1) == 0, "listen");

    int ready_pipe[2] = {-1, -1};
    int done_pipe[2] = {-1, -1};
    expect(pipe2(ready_pipe, O_CLOEXEC) == 0, "ready_pipe");
    expect(pipe2(done_pipe, O_CLOEXEC) == 0, "done_pipe");

    pid_t pid = fork();
    expect(pid >= 0, "fork");
    if (pid == 0) {
        close(lfd);
        close(ready_pipe[0]);
        close(done_pipe[1]);
        if (drop_dumpable && prctl(PR_SET_DUMPABLE, 0) != 0) {
            _exit(2);
        }
        int cfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (cfd < 0 || connect(cfd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
            _exit(3);
        }
        char b = '1';
        (void)!write(ready_pipe[1], &b, 1);
        close(ready_pipe[1]);
        if (!exit_before_check) {
            (void)!read(done_pipe[0], &b, 1);
        }
        close(cfd);
        close(done_pipe[0]);
        _exit(0);
    }

    close(ready_pipe[1]);
    close(done_pipe[0]);
    char b = 0;
    (void)!read(ready_pipe[0], &b, 1);
    close(ready_pipe[0]);

    int afd = accept4(lfd, nullptr, nullptr, SOCK_CLOEXEC);
    expect(afd >= 0, "accept4");
    close(lfd);

    ucred cred = {};
    socklen_t cred_len = sizeof(cred);
    expect(getsockopt(afd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) == 0, "SO_PEERCRED");

    if (exit_before_check) {
        close(done_pipe[1]);
        done_pipe[1] = -1;
        waitpid(pid, nullptr, 0);
        pid = -1;
    }

    bool trusted = peer_socket_is_trusted(afd, cred.pid);
    close(afd);
    if (done_pipe[1] >= 0) {
        (void)!write(done_pipe[1], "x", 1);
        close(done_pipe[1]);
    }
    if (pid > 0) {
        waitpid(pid, nullptr, 0);
    }
    return trusted;
}

} // namespace

int main() {
    struct stat real_host_root = {};
    expect(stat("/", &real_host_root) == 0, "stat /");

    // 1. Clean alternate root (no flatpak-info, no snap.yaml, no snap.* AppArmor) -> trusted.
    {
        TempDir tmp;
        fs::create_directories(tmp.path / "alt_root");
        fs::create_directories(tmp.path / "proc");
        fs::create_directory_symlink(tmp.path / "alt_root", tmp.path / "proc/root");
        expect(check_fake_proc(tmp.path / "proc", real_host_root),
               "clean root with no sandbox markers -> trusted");
    }

    // 2. /.flatpak-info regular file -> sandboxed.
    {
        TempDir tmp;
        fs::create_directories(tmp.path / "alt_root");
        write_file(tmp.path / "alt_root/.flatpak-info", "[Application]\nname=org.example.App\n");
        fs::create_directories(tmp.path / "proc");
        fs::create_directory_symlink(tmp.path / "alt_root", tmp.path / "proc/root");
        expect(!check_fake_proc(tmp.path / "proc", real_host_root),
               "/.flatpak-info regular file -> sandboxed");
    }

    // 3. /.flatpak-info symlink -> fail closed (O_NOFOLLOW).
    {
        TempDir tmp;
        fs::create_directories(tmp.path / "alt_root");
        fs::create_symlink("/nonexistent", tmp.path / "alt_root/.flatpak-info");
        fs::create_directories(tmp.path / "proc");
        fs::create_directory_symlink(tmp.path / "alt_root", tmp.path / "proc/root");
        expect(!check_fake_proc(tmp.path / "proc", real_host_root),
               "/.flatpak-info symlink -> fail closed");
    }

    // 4. /.flatpak-info FIFO -> sandboxed without blocking (O_NONBLOCK).
    {
        TempDir tmp;
        fs::create_directories(tmp.path / "alt_root");
        expect(mkfifo((tmp.path / "alt_root/.flatpak-info").c_str(), 0600) == 0, "mkfifo");
        fs::create_directories(tmp.path / "proc");
        fs::create_directory_symlink(tmp.path / "alt_root", tmp.path / "proc/root");
        expect(!check_fake_proc(tmp.path / "proc", real_host_root),
               "/.flatpak-info FIFO -> sandboxed without blocking");
    }

    // 5. AppArmor snap.* label in attr/apparmor/current vs unconfined.
    {
        TempDir tmp;
        fs::create_directories(tmp.path / "alt_root");
        fs::create_directories(tmp.path / "proc");
        fs::create_directory_symlink(tmp.path / "alt_root", tmp.path / "proc/root");
        write_file(tmp.path / "proc/attr/apparmor/current", "snap.firefox.firefox (enforce)\n");
        expect(!check_fake_proc(tmp.path / "proc", real_host_root),
               "AppArmor snap.* in attr/apparmor/current -> sandboxed");

        write_file(tmp.path / "proc/attr/apparmor/current", "unconfined\n");
        expect(check_fake_proc(tmp.path / "proc", real_host_root),
               "AppArmor unconfined -> trusted");
    }

    // 6. Legacy attr/current fallback: snap.* vs SELinux label.
    {
        TempDir tmp;
        fs::create_directories(tmp.path / "alt_root");
        fs::create_directories(tmp.path / "proc");
        fs::create_directory_symlink(tmp.path / "alt_root", tmp.path / "proc/root");
        write_file(tmp.path / "proc/attr/current", "snap.code.code (complain)\n");
        expect(!check_fake_proc(tmp.path / "proc", real_host_root),
               "AppArmor snap.* in attr/current fallback -> sandboxed");

        write_file(tmp.path / "proc/attr/current",
                   "unconfined_u:unconfined_r:unconfined_t:s0-s0:c0.c1023");
        expect(check_fake_proc(tmp.path / "proc", real_host_root),
               "SELinux label in attr/current -> trusted");
    }

    // 7. /meta/snap.yaml in alternate root -> sandboxed; same as host root -> trusted.
    {
        TempDir tmp;
        fs::create_directories(tmp.path / "alt_root");
        write_file(tmp.path / "alt_root/meta/snap.yaml", "name: test\n");
        fs::create_directories(tmp.path / "proc");
        fs::create_directory_symlink(tmp.path / "alt_root", tmp.path / "proc/root");
        expect(!check_fake_proc(tmp.path / "proc", real_host_root),
               "/meta/snap.yaml in alternate root -> sandboxed");

        struct stat alt_st = {};
        expect(stat((tmp.path / "alt_root").c_str(), &alt_st) == 0, "stat alt_root");
        expect(check_fake_proc(tmp.path / "proc", alt_st),
               "/meta/snap.yaml when root equals host / -> ignored (trusted)");
    }

    // 8. Symlinked /meta in alternate root -> fail closed.
    {
        TempDir tmp;
        fs::create_directories(tmp.path / "alt_root/real_meta");
        fs::create_directory_symlink(tmp.path / "alt_root/real_meta", tmp.path / "alt_root/meta");
        fs::create_directories(tmp.path / "proc");
        fs::create_directory_symlink(tmp.path / "alt_root", tmp.path / "proc/root");
        expect(!check_fake_proc(tmp.path / "proc", real_host_root),
               "symlinked /meta in alternate root -> fail closed");
    }

    // 9. Missing /proc/<pid>/root or invalid proc_fd -> fail closed.
    {
        TempDir tmp;
        fs::create_directories(tmp.path / "proc");
        expect(!check_fake_proc(tmp.path / "proc", real_host_root),
               "missing /proc/<pid>/root -> fail closed");
        expect(!peer_proc_is_trusted(-1, real_host_root), "invalid proc_fd -> fail closed");
    }

    // 10. Real socket peer checks: live self, bad fd, mismatched pid, non-dumpable, exited child.
    {
        int sv[2] = {-1, -1};
        expect(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0, "socketpair");
        expect(peer_socket_is_trusted(sv[0], getpid()), "live self socketpair -> trusted");
        expect(!peer_socket_is_trusted(sv[0], 0), "cred_pid == 0 -> fail closed");
        expect(!peer_socket_is_trusted(sv[0], -1), "cred_pid < 0 -> fail closed");
        expect(!peer_socket_is_trusted(sv[0], 1), "mismatched cred_pid -> fail closed");
        expect(!peer_socket_is_trusted(-1, getpid()), "invalid socket fd -> fail closed");
        close(sv[0]);
        close(sv[1]);

        int p[2] = {-1, -1};
        expect(pipe2(p, O_CLOEXEC) == 0, "pipe2");
        expect(!peer_socket_is_trusted(p[0], getpid()), "non-socket fd -> fail closed");
        close(p[0]);
        close(p[1]);

        expect(run_child_socket_case(false, false), "live dumpable child -> trusted");
        expect(!run_child_socket_case(true, false), "non-dumpable child -> fail closed");
        expect(!run_child_socket_case(false, true), "exited child -> fail closed");
    }

    if (failures != 0) {
        return EXIT_FAILURE;
    }
    std::puts("peer_sandbox: all passed");
    return EXIT_SUCCESS;
}
