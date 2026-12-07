// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/lock_state.h"
#include "core/supervisor.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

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
    explicit TempDir(mode_t mode = 0700) {
        std::string tmpl = "/tmp/biome-sup-test.XXXXXX";
        char *made = mkdtemp(tmpl.data());
        if (!made) {
            std::perror("mkdtemp");
            std::exit(EXIT_FAILURE);
        }
        path = made;
        chmod(path.c_str(), mode);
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

std::string read_file(const fs::path &p) {
    std::ifstream in(p);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void test_lock_state() {
    // 1. Valid sealed 1-page memfd round-trip across two mappings (supervisor -> child restart).
    int fd = lock_state_create_memfd();
    expect(fd >= 0, "lock_state_create_memfd succeeds");

    int dup1 = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    expect(dup1 >= 0, "dup1 memfd");
    LockStatePage page1;
    expect(lock_state_open_and_close(dup1, &page1), "open valid lock-state memfd");
    // dup1 must have been closed by lock_state_open_and_close.
    expect(fcntl(dup1, F_GETFD) < 0 && errno == EBADF, "lock_state_open_and_close closes fd");
    expect(!lock_state_read(&page1), "initial lock-state reads unlocked");

    lock_state_write(&page1, true);
    expect(lock_state_read(&page1), "lock-state reads locked after write(true)");
    lock_state_unmap(&page1);

    // Second child mapping sees persisted locked bit.
    int dup2 = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    LockStatePage page2;
    expect(lock_state_open_and_close(dup2, &page2), "reopen lock-state memfd");
    expect(lock_state_read(&page2), "reopened lock-state stays locked");
    lock_state_write(&page2, false);
    expect(!lock_state_read(&page2), "lock-state reads unlocked after write(false)");
    lock_state_unmap(&page2);
    close(fd);

    // 2. Reject unsealed memfd.
    {
        const long ps = sysconf(_SC_PAGESIZE);
        int bad = memfd_create("unsealed", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        expect(bad >= 0 && ftruncate(bad, ps) == 0, "prepare unsealed memfd");
        LockStatePage p;
        expect(!lock_state_open_and_close(bad, &p), "reject unsealed memfd");
        expect(fcntl(bad, F_GETFD) < 0 && errno == EBADF, "rejected fd is closed");
    }

    // 3. Reject wrong-size sealed memfd.
    {
        const long ps = sysconf(_SC_PAGESIZE);
        int bad = memfd_create("twopage", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        expect(bad >= 0 && ftruncate(bad, ps * 2) == 0, "prepare 2-page memfd");
        expect(fcntl(bad, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) == 0, "seal 2-page");
        LockStatePage p;
        expect(!lock_state_open_and_close(bad, &p), "reject 2-page memfd");
    }

    // 4. Reject write-sealed memfd (child must be able to write unlock/lock).
    {
        const long ps = sysconf(_SC_PAGESIZE);
        int bad = memfd_create("wsealed", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        expect(bad >= 0 && ftruncate(bad, ps) == 0, "prepare write-sealed memfd");
        expect(fcntl(bad, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) == 0,
               "seal write");
        LockStatePage p;
        expect(!lock_state_open_and_close(bad, &p), "reject write-sealed memfd");
    }

    // 5. Reject regular file (non-memfd) even if exact page size.
    {
        TempDir tmp;
        const long ps = sysconf(_SC_PAGESIZE);
        int bad = open((tmp.path / "reg").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        expect(bad >= 0 && ftruncate(bad, ps) == 0, "prepare regular file");
        LockStatePage p;
        expect(!lock_state_open_and_close(bad, &p), "reject non-memfd regular file");
    }
}

void test_crash_loop_tracker() {
    CrashLoopTracker t;
    expect(!t.record_crash(1000), "crash 1/3 allowed");
    expect(!t.record_crash(20000), "crash 2/3 allowed");
    expect(t.record_crash(59999), "crash 3/3 within 60s hits limit");

    CrashLoopTracker t2;
    expect(!t2.record_crash(1000), "window2 crash 1");
    expect(!t2.record_crash(30000), "window2 crash 2");
    // 61000 - 1000 == 60000 -> first crash aged out, only 2 in window.
    expect(!t2.record_crash(61000), "crash after 60s expires oldest");
    expect(t2.count == 2, "window retains 2 recent crashes");
    expect(t2.record_crash(80000), "3rd crash in new window hits limit");
}

void test_proc_stat_parser_and_scanner() {
    pid_t ppid = -1;
    char state = 0;

    expect(parse_proc_stat_ppid("1234 (biome) S 567 1234 1234 0 -1\n", &ppid, &state) &&
               ppid == 567 && state == 'S',
           "parse standard /proc/pid/stat");
    expect(parse_proc_stat_ppid("42 (weird (app) name) R 99 1 2\n", &ppid, &state) &&
               ppid == 99 && state == 'R',
           "parse comm with spaces and nested parens");
    expect(parse_proc_stat_ppid("77 (defunct) Z 10 1 2\n", &ppid, &state) &&
               ppid == 10 && state == 'Z',
           "parse zombie state");
    expect(!parse_proc_stat_ppid("1234 (no-close-paren S 10", &ppid, &state),
           "reject missing rparen");
    expect(!parse_proc_stat_ppid("1234 (x) S abc", &ppid, &state),
           "reject non-numeric ppid");

    // Multi-level tree in a fake /proc directory scanned via SYS_getdents64.
    TempDir fake_proc;
    write_file(fake_proc.path / "100/stat", "100 (biome-supervise) S 1 100 100\n");
    write_file(fake_proc.path / "101/stat", "101 (forest-session) S 100 101 100\n");
    write_file(fake_proc.path / "102/stat", "102 (forest (shell)) S 101 102 100\n");
    write_file(fake_proc.path / "103/stat", "103 (grandchild) S 102 103 100\n");
    write_file(fake_proc.path / "104/stat", "104 (zombie) Z 100 104 100\n");
    write_file(fake_proc.path / "200/stat", "200 (unrelated) S 1 200 200\n");
    write_file(fake_proc.path / "self/stat", "100 (self) S 1 100 100\n");

    pid_t found[16] = {};
    const size_t n = collect_proc_descendants(100, found, 16, fake_proc.path.c_str());
    std::vector<pid_t> got(found, found + n);
    std::sort(got.begin(), got.end());
    expect(got == std::vector<pid_t>({101, 102, 103}),
           "collect_proc_descendants finds multi-level non-zombie descendants only");
}

void test_runtime_socket() {
    // 1. Reject non-private runtime dir (0755) and symlinked runtime dir.
    {
        TempDir loose(0755);
        RuntimeSocket sock;
        expect(!supervisor_acquire_runtime_socket(loose.path.c_str(), &sock),
               "reject 0755 runtime dir");
    }
    {
        TempDir real_dir(0700);
        TempDir holder(0700);
        fs::path link = holder.path / "rt-link";
        fs::create_directory_symlink(real_dir.path, link);
        RuntimeSocket sock;
        expect(!supervisor_acquire_runtime_socket(link.c_str(), &sock),
               "reject symlinked runtime dir");
    }

    // 2. Skip locked wayland-0, skip symlink wayland-1, replace stale socket wayland-2.
    {
        TempDir rt(0700);

        // Hold wayland-0.lock.
        int hold_lock = open((rt.path / "wayland-0.lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        expect(hold_lock >= 0 && flock(hold_lock, LOCK_EX | LOCK_NB) == 0, "lock wayland-0.lock");

        // Place a symlink at wayland-1 (must NOT be unlinked).
        fs::create_symlink("/nonexistent", rt.path / "wayland-1");

        // Place a stale UID-owned socket at wayland-2.
        int stale_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un stale_addr = {};
        stale_addr.sun_family = AF_UNIX;
        std::snprintf(stale_addr.sun_path, sizeof(stale_addr.sun_path), "%s/wayland-2", rt.path.c_str());
        expect(bind(stale_fd, reinterpret_cast<sockaddr *>(&stale_addr), sizeof(stale_addr)) == 0,
               "bind stale wayland-2");
        close(stale_fd);

        RuntimeSocket sock;
        expect(supervisor_acquire_runtime_socket(rt.path.c_str(), &sock),
               "acquire wayland-2 replacing stale socket");
        expect(std::strcmp(sock.display_name, "wayland-2") == 0, "picked wayland-2");
        expect(fs::is_symlink(rt.path / "wayland-1"), "did not unlink symlinked wayland-1");

        // Verify socket is actually accepting connect().
        int cfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        expect(connect(cfd, reinterpret_cast<sockaddr *>(&stale_addr), sizeof(stale_addr)) == 0,
               "connect to acquired wayland-2 socket");
        close(cfd);

        supervisor_release_runtime_socket(&sock);
        expect(!fs::exists(rt.path / "wayland-2"), "release unlinks socket");
        expect(!fs::exists(rt.path / "wayland-2.lock"), "release unlinks lock");
        close(hold_lock);
    }
}

void test_incident_marker() {
    TempDir rt(0700);
    int rt_fd = open(rt.path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    expect(rt_fd >= 0, "open rt_fd");

    expect(supervisor_write_incident_marker(rt_fd, "wayland-0", 4242, -1, 11, 1796656200),
           "write first incident marker");
    fs::path marker = rt.path / kCrashIncidentFilename;
    struct stat st = {};
    expect(lstat(marker.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600,
           "marker is 0600 regular file");
    std::string body1 = read_file(marker);
    expect(body1.find("signal=11\n") != std::string::npos, "marker has signal=11");
    expect(body1.find("exit_status=-1\n") != std::string::npos, "marker has exit_status=-1");
    expect(body1.find("count=1\n") != std::string::npos, "marker has count=1");

    // Second crash for same supervisor_pid before claim -> coalesces count=2.
    expect(supervisor_write_incident_marker(rt_fd, "wayland-0", 4242, -1, 6, 1796656210),
           "write coalesced incident marker");
    std::string body2 = read_file(marker);
    expect(body2.find("signal=6\n") != std::string::npos, "coalesced marker updates signal=6");
    expect(body2.find("count=2\n") != std::string::npos, "coalesced marker increments count=2");

    // Different supervisor_pid resets count to 1.
    expect(supervisor_write_incident_marker(rt_fd, "wayland-0", 9999, 2, 0, 1796656220),
           "different supervisor resets count");
    std::string body3 = read_file(marker);
    expect(body3.find("exit_status=2\n") != std::string::npos, "marker has exit_status=2");
    expect(body3.find("count=1\n") != std::string::npos, "new supervisor starts at count=1");

    // Atomic rename claim resets subsequent write to count=1.
    fs::rename(marker, rt.path / "claimed");
    expect(supervisor_write_incident_marker(rt_fd, "wayland-0", 9999, -1, 11, 1796656230),
           "write after claim");
    expect(read_file(marker).find("count=1\n") != std::string::npos, "count resets after claim");

    close(rt_fd);
}

} // namespace

int main() {
    test_lock_state();
    test_crash_loop_tracker();
    test_proc_stat_parser_and_scanner();
    test_runtime_socket();
    test_incident_marker();

    if (failures != 0) {
        return EXIT_FAILURE;
    }
    std::puts("supervisor: all passed");
    return EXIT_SUCCESS;
}
