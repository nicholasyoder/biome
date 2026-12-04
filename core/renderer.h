// SPDX-License-Identifier: LGPL-3.0-or-later
//
// GPU reset recovery (renderer->events.lost): recreates the renderer and
// allocator on an idle callback, re-binds compositor and outputs, destroys the
// old ones, and re-uploads compositor-owned textures.

#pragma once

#include "core/server.h"

void renderer_recovery_init(BiomeServer *server);
void renderer_recovery_finish(BiomeServer *server);
