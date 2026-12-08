// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Renderer/allocator creation (preferring wlr_vk_renderer with fallback to
// wlr_renderer_autocreate) and GPU reset recovery (renderer->events.lost).

#pragma once

#include "core/server.h"

bool renderer_should_try_vulkan(const char *wlr_renderer_env, const char *force_software_env);
bool renderer_create(wlr_backend *backend, wlr_renderer **out_renderer, wlr_allocator **out_allocator);

void renderer_recovery_init(BiomeServer *server);
void renderer_recovery_finish(BiomeServer *server);
