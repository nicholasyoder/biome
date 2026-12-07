// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/lock_state.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

constexpr int kRequiredSeals = F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL;

size_t host_page_size() {
    const long ps = sysconf(_SC_PAGESIZE);
    if (ps <= 0 || static_cast<size_t>(ps) < sizeof(std::atomic<uint32_t>)) {
        return 0;
    }
    return static_cast<size_t>(ps);
}

bool pwrite_zero_page(int fd, size_t page_size) {
    char zeros[4096] = {};
    size_t written = 0;
    while (written < page_size) {
        const size_t chunk = (page_size - written) < sizeof(zeros) ? (page_size - written) : sizeof(zeros);
        const ssize_t n = pwrite(fd, zeros, chunk, static_cast<off_t>(written));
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

} // namespace

int lock_state_create_memfd() {
    const size_t page_size = host_page_size();
    if (page_size == 0) {
        return -1;
    }

    const int fd = memfd_create("biome-lock-state", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) {
        return -1;
    }

    // Eagerly fault the page via pwrite (not ftruncate) so later stores cannot SIGBUS.
    if (!pwrite_zero_page(fd, page_size)) {
        close(fd);
        return -1;
    }

    struct stat st = {};
    if (fstat(fd, &st) != 0 || static_cast<size_t>(st.st_size) != page_size) {
        close(fd);
        return -1;
    }

    if (fcntl(fd, F_ADD_SEALS, kRequiredSeals) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

bool lock_state_open_and_close(int fd, LockStatePage *out) {
    if (out != nullptr) {
        out->word = nullptr;
        out->size = 0;
    }
    if (fd < 0) {
        return false;
    }

    const int flags = fcntl(fd, F_GETFD);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }

    const size_t page_size = host_page_size();
    struct stat st = {};
    const int seals = fcntl(fd, F_GET_SEALS);
    const bool valid =
        out != nullptr && page_size != 0 &&
        fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
        static_cast<size_t>(st.st_size) == page_size &&
        seals >= 0 && (seals & kRequiredSeals) == kRequiredSeals &&
        (seals & F_SEAL_WRITE) == 0;

    if (!valid) {
        close(fd);
        return false;
    }

    void *addr = mmap(nullptr, page_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (addr == MAP_FAILED) {
        return false;
    }

    out->word = static_cast<std::atomic<uint32_t> *>(addr);
    out->size = page_size;
    return true;
}

void lock_state_unmap(LockStatePage *state) {
    if (state == nullptr || state->word == nullptr) {
        return;
    }
    munmap(state->word, state->size);
    state->word = nullptr;
    state->size = 0;
}

bool lock_state_read(const LockStatePage *state) {
    if (state == nullptr || state->word == nullptr) {
        return false;
    }
    return state->word->load(std::memory_order_acquire) != 0u;
}

void lock_state_write(LockStatePage *state, bool locked) {
    if (state == nullptr || state->word == nullptr) {
        return;
    }
    state->word->store(locked ? 1u : 0u, std::memory_order_release);
}
