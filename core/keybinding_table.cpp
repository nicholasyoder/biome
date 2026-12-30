// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/keybinding_table.h"

#include "core/config.h"

#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>

const std::vector<KeyActionInfo> &key_actions() {
    static const std::vector<KeyActionInfo> table = {
        {KeyAction::Close, "close", "Close window", "ALT+f4"},
        {KeyAction::WindowMenu, "window-menu", "Window menu", "ALT+space"},
        {KeyAction::Maximize, "maximize", "Maximize window", "LOGO+up"},
        {KeyAction::RestoreOrMinimize, "restore-or-minimize", "Restore or minimize window", "LOGO+down"},
        {KeyAction::SnapLeft, "snap-left", "Snap window to left half", "LOGO+left"},
        {KeyAction::SnapRight, "snap-right", "Snap window to right half", "LOGO+right"},
        {KeyAction::SnapTop, "snap-top", "Snap window to top half", ""},
        {KeyAction::SnapBottom, "snap-bottom", "Snap window to bottom half", ""},
        {KeyAction::SnapTopLeft, "snap-top-left", "Snap window to top left", ""},
        {KeyAction::SnapTopRight, "snap-top-right", "Snap window to top right", ""},
        {KeyAction::SnapBottomLeft, "snap-bottom-left", "Snap window to bottom left", ""},
        {KeyAction::SnapBottomRight, "snap-bottom-right", "Snap window to bottom right", ""},
        {KeyAction::SnapLeftThird, "snap-left-third", "Snap window to left third", ""},
        {KeyAction::SnapCenterThird, "snap-center-third", "Snap window to center third", ""},
        {KeyAction::SnapRightThird, "snap-right-third", "Snap window to right third", ""},
        {KeyAction::SnapLeftTwoThirds, "snap-left-two-thirds", "Snap window to left two-thirds", ""},
        {KeyAction::SnapRightTwoThirds, "snap-right-two-thirds", "Snap window to right two-thirds", ""},
        {KeyAction::WorkspacePrevious, "workspace-previous", "Previous workspace", "CTRL+ALT+left"},
        {KeyAction::WorkspaceNext, "workspace-next", "Next workspace", "CTRL+ALT+right"},
        {KeyAction::MoveToWorkspacePrevious, "move-to-workspace-previous",
            "Move window to previous workspace", "CTRL+ALT+SHIFT+left"},
        {KeyAction::MoveToWorkspaceNext, "move-to-workspace-next",
            "Move window to next workspace", "CTRL+ALT+SHIFT+right"},
        {KeyAction::Workspace1, "workspace-1", "Switch to workspace 1", "CTRL+ALT+1"},
        {KeyAction::Workspace2, "workspace-2", "Switch to workspace 2", "CTRL+ALT+2"},
        {KeyAction::Workspace3, "workspace-3", "Switch to workspace 3", "CTRL+ALT+3"},
        {KeyAction::Workspace4, "workspace-4", "Switch to workspace 4", "CTRL+ALT+4"},
    };
    return table;
}

bool trigger_reserved(const ParsedTrigger &trigger) {
    return (trigger.keysym == XKB_KEY_Tab || trigger.keysym == XKB_KEY_ISO_Left_Tab)
        && (trigger.modmask & WLR_MODIFIER_ALT) != 0;
}

std::vector<ActionBinding> resolve_keybindings(const BiomeConfig &config) {
    std::vector<ActionBinding> configured;
    std::vector<ActionBinding> defaults;
    for (const KeyActionInfo &info : key_actions()) {
        const QString key = QStringLiteral("Keybindings/") + QLatin1String(info.id);
        if (config.contains(key)) {
            const QString value = config.value(key).toString().trimmed();
            if (value.isEmpty()) {
                continue;
            }
            const std::optional<ParsedTrigger> parsed = parse_trigger(value);
            // Bare-modifier taps only dispatch to portal bindings.
            if (parsed && parsed->keysym != XKB_KEY_NoSymbol && trigger_allowed(*parsed)
                    && !trigger_reserved(*parsed)) {
                configured.push_back({info.action, *parsed});
                continue;
            }
            qWarning() << "Biome: keybinding" << info.id << "has unusable trigger" << value << "- using default";
        }
        if (const std::optional<ParsedTrigger> parsed = parse_trigger(QLatin1String(info.trigger))) {
            defaults.push_back({info.action, *parsed});
        }
    }

    std::vector<ActionBinding> result;
    for (const std::vector<ActionBinding> &group : {configured, defaults}) {
        for (const ActionBinding &binding : group) {
            const bool taken = std::any_of(result.cbegin(), result.cend(), [&](const ActionBinding &other) {
                return other.trigger.keysym == binding.trigger.keysym
                    && (other.trigger.modmask & kMatchableModifierMask)
                        == (binding.trigger.modmask & kMatchableModifierMask);
            });
            if (taken) {
                qWarning() << "Biome: keybinding trigger" << describe_trigger(binding.trigger)
                           << "is used twice - ignoring the second";
                continue;
            }
            result.push_back(binding);
        }
    }
    return result;
}

QByteArray key_actions_json() {
    QJsonArray actions;
    for (const KeyActionInfo &info : key_actions()) {
        actions.append(QJsonObject{
            {QStringLiteral("id"), QLatin1String(info.id)},
            {QStringLiteral("description"), QLatin1String(info.description)},
            {QStringLiteral("trigger"), QLatin1String(info.trigger)},
        });
    }
    const QJsonArray reserved = {
        QJsonObject{{QStringLiteral("description"), QStringLiteral("Switch windows")},
            {QStringLiteral("trigger"), QStringLiteral("ALT+tab")}},
        QJsonObject{{QStringLiteral("description"), QStringLiteral("Switch windows backwards")},
            {QStringLiteral("trigger"), QStringLiteral("ALT+SHIFT+tab")}},
    };
    return QJsonDocument(QJsonObject{
        {QStringLiteral("name"), QStringLiteral("Biome")},
        {QStringLiteral("service"), QStringLiteral("org.biome")},
        {QStringLiteral("config"), QStringLiteral("Biome/Biome.conf")},
        {QStringLiteral("dropins"), QStringLiteral("/etc/biome/conf.d")},
        {QStringLiteral("group"), QStringLiteral("Keybindings")},
        {QStringLiteral("actions"), actions},
        {QStringLiteral("reserved"), reserved},
    }).toJson();
}
