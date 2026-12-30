// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Biome's built-in key actions and their default triggers. Also the source of
// the installed data/compositor-keybindings file that lets a shell's settings
// list and rebind them (architecture-notes.md "Configurable built-ins").

#pragma once

#include "core/trigger.h"

#include <QByteArray>
#include <QString>

#include <vector>

class BiomeConfig;

enum class KeyAction {
    Close,
    WindowMenu,
    Maximize,
    RestoreOrMinimize,
    SnapLeft,
    SnapRight,
    SnapTop,
    SnapBottom,
    SnapTopLeft,
    SnapTopRight,
    SnapBottomLeft,
    SnapBottomRight,
    SnapLeftThird,
    SnapCenterThird,
    SnapRightThird,
    SnapLeftTwoThirds,
    SnapRightTwoThirds,
    WorkspacePrevious,
    WorkspaceNext,
    MoveToWorkspacePrevious,
    MoveToWorkspaceNext,
    Workspace1,
    Workspace2,
    Workspace3,
    Workspace4,
};

struct KeyActionInfo {
    KeyAction action;
    const char *id; // config key; never rename
    const char *description;
    const char *trigger; // default; empty = unbound
};

const std::vector<KeyActionInfo> &key_actions();

// Alt+Tab with any other modifiers: the switcher takes these before any binding.
bool trigger_reserved(const ParsedTrigger &trigger);

struct ActionBinding {
    KeyAction action;
    ParsedTrigger trigger;
};

// Defaults overridden by [Keybindings] <id>=<trigger>; an empty value unbinds.
// Unusable values warn and keep the default. On a duplicate trigger, an
// explicitly configured action beats one on its default.
std::vector<ActionBinding> resolve_keybindings(const BiomeConfig &config);

// The installed JSON description.
QByteArray key_actions_json();
