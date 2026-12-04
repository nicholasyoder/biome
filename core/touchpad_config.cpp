// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/touchpad_config.h"

#include "core/config.h"

#include <QDebug>
#include <QMetaType>
#include <QString>
#include <QVariant>

#include <cmath>
#include <type_traits>

static_assert(std::is_standard_layout_v<TouchpadConfig>,
    "TouchpadConfig is embedded in BiomeInput and must stay standard-layout");

namespace {

// Strict bool parsing: QVariant::toBool() treats arbitrary strings as true.
bool parse_bool(const BiomeConfig &config, const char *key, bool fallback) {
    const QString path = QStringLiteral("Touchpad/") + QLatin1String(key);
    if (!config.contains(path)) {
        return fallback;
    }
    const QVariant raw = config.value(path);
    if (raw.metaType().id() == QMetaType::Bool) {
        return raw.toBool();
    }
    const QString v = raw.toString().trimmed().toLower();
    if (v == "true" || v == "1" || v == "yes" || v == "on") {
        return true;
    }
    if (v == "false" || v == "0" || v == "no" || v == "off") {
        return false;
    }
    qWarning() << "Biome: touchpad" << key << "has invalid bool" << raw << "- using default";
    return fallback;
}

QString normalized_enum(const BiomeConfig &config, const char *key) {
    const QString path = QStringLiteral("Touchpad/") + QLatin1String(key);
    if (!config.contains(path)) {
        return {};
    }
    QString v = config.value(path).toString().trimmed().toLower();
    v.replace('-', '_');
    return v;
}

TouchpadConfig::TapButtonMap parse_tap_button_map(const BiomeConfig &config) {
    const QString v = normalized_enum(config, "tap_button_map");
    if (v.isEmpty()) return TouchpadConfig::TapButtonMap::Lrm;
    if (v == "lrm") return TouchpadConfig::TapButtonMap::Lrm;
    if (v == "lmr") return TouchpadConfig::TapButtonMap::Lmr;
    qWarning() << "Biome: touchpad tap_button_map has unknown value" << v << "- using lrm";
    return TouchpadConfig::TapButtonMap::Lrm;
}

TouchpadConfig::DragLock parse_drag_lock(const BiomeConfig &config) {
    const QString path = QStringLiteral("Touchpad/tap_drag_lock");
    if (!config.contains(path)) {
        return TouchpadConfig::DragLock::Disabled;
    }
    const QVariant raw = config.value(path);
    if (raw.metaType().id() == QMetaType::Bool) {
        return raw.toBool() ? TouchpadConfig::DragLock::Timeout : TouchpadConfig::DragLock::Disabled;
    }
    QString v = raw.toString().trimmed().toLower();
    v.replace('-', '_');
    if (v == "disabled" || v == "false" || v == "0" || v == "no" || v == "off") {
        return TouchpadConfig::DragLock::Disabled;
    }
    if (v == "timeout" || v == "enabled" || v == "true" || v == "1" || v == "yes" || v == "on") {
        return TouchpadConfig::DragLock::Timeout;
    }
    if (v == "sticky") {
        return TouchpadConfig::DragLock::Sticky;
    }
    qWarning() << "Biome: touchpad tap_drag_lock has unknown value" << raw << "- using disabled";
    return TouchpadConfig::DragLock::Disabled;
}

TouchpadConfig::ClickMethod parse_click_method(const BiomeConfig &config) {
    const QString v = normalized_enum(config, "click_method");
    if (v.isEmpty()) return TouchpadConfig::ClickMethod::Clickfinger;
    if (v == "clickfinger") return TouchpadConfig::ClickMethod::Clickfinger;
    if (v == "button_areas") return TouchpadConfig::ClickMethod::ButtonAreas;
    if (v == "none") return TouchpadConfig::ClickMethod::None;
    qWarning() << "Biome: touchpad click_method has unknown value" << v << "- using clickfinger";
    return TouchpadConfig::ClickMethod::Clickfinger;
}

TouchpadConfig::ScrollMethod parse_scroll_method(const BiomeConfig &config) {
    const QString v = normalized_enum(config, "scroll_method");
    if (v.isEmpty()) return TouchpadConfig::ScrollMethod::TwoFinger;
    if (v == "two_finger" || v == "2fg") return TouchpadConfig::ScrollMethod::TwoFinger;
    if (v == "edge") return TouchpadConfig::ScrollMethod::Edge;
    if (v == "none") return TouchpadConfig::ScrollMethod::None;
    qWarning() << "Biome: touchpad scroll_method has unknown value" << v << "- using two_finger";
    return TouchpadConfig::ScrollMethod::TwoFinger;
}

TouchpadConfig::AccelProfile parse_accel_profile(const BiomeConfig &config) {
    const QString v = normalized_enum(config, "accel_profile");
    if (v.isEmpty()) return TouchpadConfig::AccelProfile::Adaptive;
    if (v == "adaptive") return TouchpadConfig::AccelProfile::Adaptive;
    if (v == "flat") return TouchpadConfig::AccelProfile::Flat;
    qWarning() << "Biome: touchpad accel_profile has unknown value" << v << "- using adaptive";
    return TouchpadConfig::AccelProfile::Adaptive;
}

TouchpadConfig::SendEvents parse_send_events(const BiomeConfig &config) {
    const QString v = normalized_enum(config, "send_events");
    if (v.isEmpty()) return TouchpadConfig::SendEvents::Enabled;
    if (v == "enabled") return TouchpadConfig::SendEvents::Enabled;
    if (v == "disabled") return TouchpadConfig::SendEvents::Disabled;
    if (v == "disabled_on_external_mouse") {
        return TouchpadConfig::SendEvents::DisabledOnExternalMouse;
    }
    qWarning() << "Biome: touchpad send_events has unknown value" << v << "- using enabled";
    return TouchpadConfig::SendEvents::Enabled;
}

double parse_accel_speed(const BiomeConfig &config) {
    const QString path = QStringLiteral("Touchpad/accel_speed");
    if (!config.contains(path)) {
        return 0.0;
    }
    bool ok = false;
    const QVariant raw = config.value(path);
    const double speed = raw.toString().trimmed().toDouble(&ok);
    if (!ok || !std::isfinite(speed) || speed < -1.0 || speed > 1.0) {
        qWarning() << "Biome: touchpad accel_speed has invalid value" << raw
                   << "(expected -1.0..1.0) - using 0.0";
        return 0.0;
    }
    return speed;
}

} // namespace

bool TouchpadConfig::operator==(const TouchpadConfig &o) const {
    return tap == o.tap &&
        tap_button_map == o.tap_button_map &&
        tap_and_drag == o.tap_and_drag &&
        tap_drag_lock == o.tap_drag_lock &&
        click_method == o.click_method &&
        scroll_method == o.scroll_method &&
        natural_scroll == o.natural_scroll &&
        disable_while_typing == o.disable_while_typing &&
        middle_emulation == o.middle_emulation &&
        left_handed == o.left_handed &&
        accel_speed == o.accel_speed &&
        accel_profile == o.accel_profile &&
        send_events == o.send_events;
}

TouchpadConfig parse_touchpad_config(const BiomeConfig &config) {
    TouchpadConfig cfg;
    cfg.tap = parse_bool(config, "tap", cfg.tap);
    cfg.tap_button_map = parse_tap_button_map(config);
    cfg.tap_and_drag = parse_bool(config, "tap_and_drag", cfg.tap_and_drag);
    cfg.tap_drag_lock = parse_drag_lock(config);
    cfg.click_method = parse_click_method(config);
    cfg.scroll_method = parse_scroll_method(config);
    cfg.natural_scroll = parse_bool(config, "natural_scroll", cfg.natural_scroll);
    cfg.disable_while_typing = parse_bool(config, "disable_while_typing", cfg.disable_while_typing);
    cfg.middle_emulation = parse_bool(config, "middle_emulation", cfg.middle_emulation);
    cfg.left_handed = parse_bool(config, "left_handed", cfg.left_handed);
    cfg.accel_speed = parse_accel_speed(config);
    cfg.accel_profile = parse_accel_profile(config);
    cfg.send_events = parse_send_events(config);
    return cfg;
}

TouchpadConfig load_touchpad_config() {
    return parse_touchpad_config(biome_config());
}
