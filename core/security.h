// SPDX-License-Identifier: LGPL-3.0-or-later
//
// security-context-v1 manager and Wayland global filter.

#pragma once

#include "core/server.h"

void security_init(BiomeServer *server);
void security_finish(BiomeServer *server);
