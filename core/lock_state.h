// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Sealed 1-page memfd holding fail-closed session lock state across
// compositor restarts. No Qt or wlroots dependencies.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

static_assert(std::atomic<uint32_t>::is_always_lock_free,
              "lock-state atomic must be lock-free for cross-process shared mapping");

struct LockStatePage {
    std::atomic<uint32_t> *word = nullptr;
    size_t size = 0;
};

// Allocates a pre-faulted, sealed 1-page memfd initialized to 0 (unlocked).
// Returns fd (>= 0, O_CLOEXEC) on success, or -1 on error.
int lock_state_create_memfd();

// Verifies seals + exact page size on fd, maps it MAP_SHARED, and closes fd
// unconditionally so no descendant can inherit a writable fd.
bool lock_state_open_and_close(int fd, LockStatePage *out);

void lock_state_unmap(LockStatePage *state);

// Non-zero reads as locked (fail-closed). Returns false if unmapped.
bool lock_state_read(const LockStatePage *state);

// Atomic store into the pre-faulted page; no-op if unmapped.
void lock_state_write(LockStatePage *state, bool locked);
