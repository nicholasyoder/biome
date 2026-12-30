// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/keybinding_table.h"

#include "core/config.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>

#include <cstdio>

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

std::vector<ActionBinding> resolve(const QTemporaryDir &dir, const char *contents) {
    const QString path = dir.filePath(QStringLiteral("test.conf"));
    QFile f(path);
    expect(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "open config");
    f.write(contents);
    f.close();
    return resolve_keybindings(load_biome_config_file(path));
}

// describe_trigger() of the action's binding, or "" if unbound.
QString trigger_of(const std::vector<ActionBinding> &bindings, KeyAction action) {
    for (const ActionBinding &b : bindings) {
        if (b.action == action) {
            return describe_trigger(b.trigger);
        }
    }
    return {};
}

} // namespace

int main() {
    QTemporaryDir dir;

    QSet<QString> ids;
    size_t bound = 0;
    for (const KeyActionInfo &info : key_actions()) {
        ids.insert(QLatin1String(info.id));
        if (*info.trigger != '\0') {
            const auto parsed = parse_trigger(QLatin1String(info.trigger));
            expect(parsed && trigger_allowed(*parsed), info.id);
            ++bound;
        }
    }
    expect(ids.size() == qsizetype(key_actions().size()), "ids are unique");

    const auto defaults = resolve(dir, "");
    expect(defaults.size() == bound, "every default binds, none collide");
    expect(trigger_of(defaults, KeyAction::SnapLeft) == "Meta+Left", "snap-left default");
    expect(trigger_of(defaults, KeyAction::SnapTop).isEmpty(), "snap-top unbound by default");
    expect(trigger_of(defaults, KeyAction::SnapLeftThird).isEmpty(), "snap-left-third unbound by default");
    expect(trigger_of(defaults, KeyAction::SnapCenterThird).isEmpty(), "snap-center-third unbound by default");
    expect(trigger_of(defaults, KeyAction::SnapRightThird).isEmpty(), "snap-right-third unbound by default");
    expect(trigger_of(defaults, KeyAction::SnapLeftTwoThirds).isEmpty(), "snap-left-two-thirds unbound by default");
    expect(trigger_of(defaults, KeyAction::SnapRightTwoThirds).isEmpty(), "snap-right-two-thirds unbound by default");

    const auto custom = resolve(dir,
        "[Keybindings]\n"
        "snap-left=CTRL+LOGO+h\n"
        "snap-top=LOGO+t\n"
        "snap-left-third=LOGO+1\n"
        "snap-center-third=LOGO+2\n"
        "snap-right-third=LOGO+3\n"
        "snap-left-two-thirds=LOGO+4\n"
        "snap-right-two-thirds=LOGO+5\n"
        "close=\n"
        "maximize=nonsense+\n"
        "window-menu=LOGO\n"
        "snap-right=x\n"
        "workspace-1=ALT+tab\n");
    expect(trigger_of(custom, KeyAction::SnapLeft) == "Ctrl+Meta+h", "override");
    expect(trigger_of(custom, KeyAction::SnapTop) == "Meta+t", "bind an unbound action");
    expect(trigger_of(custom, KeyAction::SnapLeftThird) == "Meta+1", "bind snap-left-third");
    expect(trigger_of(custom, KeyAction::SnapCenterThird) == "Meta+2", "bind snap-center-third");
    expect(trigger_of(custom, KeyAction::SnapRightThird) == "Meta+3", "bind snap-right-third");
    expect(trigger_of(custom, KeyAction::SnapLeftTwoThirds) == "Meta+4", "bind snap-left-two-thirds");
    expect(trigger_of(custom, KeyAction::SnapRightTwoThirds) == "Meta+5", "bind snap-right-two-thirds");
    expect(trigger_of(custom, KeyAction::Close).isEmpty(), "empty value unbinds");
    expect(trigger_of(custom, KeyAction::Maximize) == "Meta+Up", "unparseable keeps default");
    expect(trigger_of(custom, KeyAction::WindowMenu) == "Alt+space", "bare modifier keeps default");
    expect(trigger_of(custom, KeyAction::SnapRight) == "Meta+Right", "bare key keeps default");
    expect(trigger_of(custom, KeyAction::Workspace1) == "Ctrl+Alt+1", "reserved trigger keeps default");

    const auto clash = resolve(dir, "[Keybindings]\nworkspace-4=ALT+F4\n");
    expect(trigger_of(clash, KeyAction::Workspace4) == "Alt+F4", "configured action wins a clash");
    expect(trigger_of(clash, KeyAction::Close).isEmpty(), "the default loses it");

    const QJsonObject json = QJsonDocument::fromJson(key_actions_json()).object();
    expect(json.value(QStringLiteral("group")) == QStringLiteral("Keybindings"), "json group");
    expect(json.value(QStringLiteral("actions")).toArray().size() == qsizetype(key_actions().size()), "json actions");

    return failures == 0 ? 0 : 1;
}
