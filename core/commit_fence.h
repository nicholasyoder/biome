// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Slow-app commit fence gating: holds explicit-sync surface commits with
// unsignaled acquire fences via wlr_surface_lock_pending() until signaled, so a
// slow GPU client cannot stall cursor motion or other windows on the output.

#pragma once

#include "core/server.h"

void commit_fence_init(BiomeServer *server);
void commit_fence_finish(BiomeServer *server);
