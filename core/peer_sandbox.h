// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Fail-closed peer sandbox detection for the Wayland global filter.

#pragma once

#include <sys/stat.h>
#include <sys/types.h>

// Inspects an already-opened /proc/<pid> directory against host_root (stat("/")).
// Returns true only when the peer looks unsandboxed; any inspection failure fails closed.
bool peer_proc_is_trusted(int proc_fd, const struct stat &host_root);

// Verifies peer identity via SO_PEERPIDFD + cred_pid, checks /proc/<pid> for
// Flatpak/Snap markers, and confirms pidfd stayed alive across the check.
bool peer_socket_is_trusted(int client_fd, pid_t cred_pid);
