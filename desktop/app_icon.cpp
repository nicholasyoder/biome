// SPDX-License-Identifier: LGPL-3.0-or-later

#include "app_icon.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QImage>
#include <QPixmap>
#include <QPixmapCache>
#include <QSet>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTextStream>

#include <cstdlib>
#include <unordered_map>
#include <utility>

namespace {

// Covers the largest QSS icon slot (the switcher's 48px) at 2x output scale.
constexpr int kIconRasterSize = 96;

QStringList data_dirs() {
    QStringList dirs;
    const char *data_home = std::getenv("XDG_DATA_HOME");
    dirs << ((data_home != nullptr && data_home[0] != '\0')
        ? QString::fromLocal8Bit(data_home)
        : (QDir::homePath() + QStringLiteral("/.local/share")));
    const char *env = std::getenv("XDG_DATA_DIRS");
    QString value = (env != nullptr && env[0] != '\0')
        ? QString::fromLocal8Bit(env)
        : QStringLiteral("/usr/local/share:/usr/share");
    dirs << value.split(':', Qt::SkipEmptyParts);
    return dirs;
}

QStringList application_dirs() {
    QStringList dirs;
    for (const QString &dir : data_dirs()) {
        dirs << dir + QStringLiteral("/applications");
    }
    return dirs;
}

struct DesktopEntry {
    QString icon;
    QString startup_wm_class;
    bool no_display = false;
    bool hidden = false;
};

DesktopEntry read_desktop_entry(const QString &path) {
    DesktopEntry entry;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return entry;
    }
    bool in_entry = false;
    QTextStream in(&file);
    while (!in.atEnd()) {
        const QString line = in.readLine().trimmed();
        if (line.isEmpty() || line.startsWith('#')) {
            continue;
        }
        if (line.startsWith('[') && line.endsWith(']')) {
            if (in_entry) {
                break;
            }
            in_entry = (line == QLatin1String("[Desktop Entry]"));
            continue;
        }
        if (!in_entry) {
            continue;
        }
        const qsizetype eq = line.indexOf('=');
        if (eq <= 0) {
            continue;
        }
        const QString key = line.left(eq).trimmed();
        const QString val = line.mid(eq + 1).trimmed();
        if (key == QLatin1String("Icon")) {
            entry.icon = val;
        } else if (key == QLatin1String("StartupWMClass")) {
            entry.startup_wm_class = val;
        } else if (key == QLatin1String("NoDisplay")) {
            entry.no_display = (val.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
        } else if (key == QLatin1String("Hidden")) {
            entry.hidden = (val.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
        }
    }
    return entry;
}

QIcon icon_from_desktop_file(const QString &path) {
    const QString icon_value = read_desktop_entry(path).icon;
    if (icon_value.isEmpty()) {
        return QIcon();
    }
    return QDir::isAbsolutePath(icon_value) ? QIcon(icon_value) : QIcon::fromTheme(icon_value);
}

IconImagePtr rasterize(const QIcon &icon) {
    if (icon.isNull()) {
        return nullptr;
    }
    QPixmap pixmap = icon.pixmap(kIconRasterSize, kIconRasterSize);
    if (pixmap.isNull()) {
        return nullptr;
    }
    QImage image = pixmap.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (image.width() != kIconRasterSize || image.height() != kIconRasterSize) {
        image = image.scaled(kIconRasterSize, kIconRasterSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    auto result = std::make_shared<biome_decoration::IconImage>();
    result->size = kIconRasterSize;
    result->pixels.assign(image.constBits(), image.constBits() + static_cast<size_t>(image.sizeInBytes()));
    return result;
}

std::unordered_map<std::string, IconImagePtr> g_app_id_icon_cache;

QStringList icon_theme_search_paths() {
    QStringList dirs;
    dirs << QDir::homePath() + "/.icons";
    for (const QString &dir : data_dirs()) {
        dirs << dir + "/icons";
    }
    return dirs;
}

bool icon_theme_exists(const QString &name) {
    if (name.isEmpty()) {
        return false;
    }
    QStringList dirs = QIcon::themeSearchPaths();
    for (const QString &dir : icon_theme_search_paths()) {
        if (!dirs.contains(dir)) {
            dirs.append(dir);
        }
    }
    for (const QString &dir : dirs) {
        if (QFileInfo::exists(dir + "/" + name + "/index.theme")) {
            return true;
        }
    }
    return false;
}

QString read_gtk_icon_theme(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
    }
    bool in_settings = false;
    QTextStream in(&file);
    while (!in.atEnd()) {
        const QString line = in.readLine().trimmed();
        if (line.isEmpty() || line.startsWith('#') || line.startsWith(';')) {
            continue;
        }
        if (line.startsWith('[') && line.endsWith(']')) {
            in_settings = (line == QLatin1String("[Settings]"));
            continue;
        }
        if (!in_settings) {
            continue;
        }
        const qsizetype eq = line.indexOf('=');
        if (eq > 0 && line.left(eq).trimmed() == QLatin1String("gtk-icon-theme-name")) {
            QString val = line.mid(eq + 1).trimmed();
            if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
                val = val.mid(1, val.size() - 2);
            }
            return val;
        }
    }
    return {};
}

} // namespace

QString gtk_icon_settings_path() {
    const QString cfg = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QString base = cfg.isEmpty() ? (QDir::homePath() + QStringLiteral("/.config")) : cfg;
    return base + QStringLiteral("/gtk-3.0/settings.ini");
}

bool apply_gtk_fallback_icon_theme() {
    QString theme = read_gtk_icon_theme(gtk_icon_settings_path());
    if (!icon_theme_exists(theme)) {
        theme = QStringLiteral("hicolor");
    }
    if (theme == QIcon::themeName()) {
        return false;
    }
    QIcon::setThemeName(theme);
    return true;
}

bool init_icon_theme() {
    // Keep the QPlatformTheme's icon theme when it provides an installed one:
    // calling QIcon::setThemeName() pins a user override and blocks Qt's live
    // QIconLoader::updateSystemTheme() updates.
    if (icon_theme_exists(QIcon::themeName())) {
        return true;
    }
    QIcon::setThemeSearchPaths(icon_theme_search_paths());
    apply_gtk_fallback_icon_theme();
    return false;
}

void clear_app_icon_cache() {
    g_app_id_icon_cache.clear();
    QPixmapCache::clear();
}

QString find_desktop_file(const QString &app_id, const QStringList &app_dirs) {
    QString id = app_id;
    if (id.endsWith(QLatin1String(".desktop"))) {
        id.chop(8);
    }
    if (id.isEmpty()) {
        return {};
    }

    // Prefer visible entries over NoDisplay=true so a visible StartupWMClass
    // match beats a hidden system entry sharing the same bare app_id.
    QString nodisplay_exact;
    if (!id.contains('/') && !id.contains('\\')) {
        QStringList exact_names{id + QStringLiteral(".desktop")};
        const QString lower = id.toLower() + QStringLiteral(".desktop");
        if (lower != exact_names.first()) {
            exact_names.append(lower);
        }
        for (const QString &filename : exact_names) {
            for (const QString &dir : app_dirs) {
                const QString path = dir + QLatin1Char('/') + filename;
                if (!QFileInfo::exists(path)) {
                    continue;
                }
                const DesktopEntry entry = read_desktop_entry(path);
                if (!entry.hidden) {
                    if (!entry.no_display) {
                        return path;
                    }
                    if (nodisplay_exact.isEmpty()) {
                        nodisplay_exact = path;
                    }
                }
                break;
            }
        }
    }

    QString visible_wm_ci;
    QString nodisplay_wm_exact;
    QString nodisplay_wm_ci;
    QSet<QString> seen_names;
    for (const QString &dir : app_dirs) {
        QDir applications_dir(dir);
        if (!applications_dir.exists()) {
            continue;
        }
        const QFileInfoList entries = applications_dir.entryInfoList(
            QStringList{QStringLiteral("*.desktop")}, QDir::Files, QDir::Name);
        for (const QFileInfo &info : entries) {
            const QString name = info.fileName();
            if (seen_names.contains(name)) {
                continue;
            }
            seen_names.insert(name);
            const DesktopEntry entry = read_desktop_entry(info.absoluteFilePath());
            if (entry.hidden || entry.startup_wm_class.isEmpty()) {
                continue;
            }
            const bool exact_wm = (entry.startup_wm_class == id);
            if (!exact_wm && entry.startup_wm_class.compare(id, Qt::CaseInsensitive) != 0) {
                continue;
            }
            if (!entry.no_display) {
                if (exact_wm) {
                    return info.absoluteFilePath();
                }
                if (visible_wm_ci.isEmpty()) {
                    visible_wm_ci = info.absoluteFilePath();
                }
            } else if (exact_wm) {
                if (nodisplay_wm_exact.isEmpty()) {
                    nodisplay_wm_exact = info.absoluteFilePath();
                }
            } else if (nodisplay_wm_ci.isEmpty()) {
                nodisplay_wm_ci = info.absoluteFilePath();
            }
        }
    }

    if (!visible_wm_ci.isEmpty()) {
        return visible_wm_ci;
    }
    if (!nodisplay_exact.isEmpty()) {
        return nodisplay_exact;
    }
    if (!nodisplay_wm_exact.isEmpty()) {
        return nodisplay_wm_exact;
    }
    return nodisplay_wm_ci;
}

IconImagePtr resolve_app_id_icon(const std::string &app_id) {
    if (app_id.empty()) {
        return nullptr;
    }
    auto cached = g_app_id_icon_cache.find(app_id);
    if (cached != g_app_id_icon_cache.end()) {
        return cached->second;
    }

    const QString path = find_desktop_file(QString::fromStdString(app_id), application_dirs());

    IconImagePtr result;
    if (!path.isEmpty()) {
        result = rasterize(icon_from_desktop_file(path));
    }
    g_app_id_icon_cache.emplace(app_id, result);
    return result;
}

IconImagePtr resolve_xwayland_icon(
        xcb_ewmh_connection_t *ewmh, xcb_window_t window, const std::string &wm_class) {
    if (ewmh != nullptr) {
        xcb_get_property_cookie_t cookie = xcb_ewmh_get_wm_icon(ewmh, window);
        xcb_ewmh_get_wm_icon_reply_t reply;
        if (xcb_ewmh_get_wm_icon_reply(ewmh, cookie, &reply, nullptr)) {
            // Pick the size closest to kIconRasterSize, preferring downscale on ties.
            xcb_ewmh_wm_icon_iterator_t iter = xcb_ewmh_get_wm_icon_iterator(&reply);
            uint32_t *best_data = nullptr;
            uint32_t best_width = 0;
            uint32_t best_height = 0;
            while (iter.rem > 0) {
                if (iter.width > 0 && iter.height > 0) {
                    int distance = static_cast<int>(iter.width) - kIconRasterSize;
                    int best_distance = static_cast<int>(best_width) - kIconRasterSize;
                    bool closer = best_data == nullptr
                        || std::abs(distance) < std::abs(best_distance)
                        || (std::abs(distance) == std::abs(best_distance) && distance >= 0 && best_distance < 0);
                    if (closer) {
                        best_data = iter.data;
                        best_width = iter.width;
                        best_height = iter.height;
                    }
                }
                xcb_ewmh_get_wm_icon_next(&iter);
            }

            IconImagePtr result;
            if (best_data != nullptr) {
                QImage image(reinterpret_cast<const uchar *>(best_data),
                    static_cast<int>(best_width), static_cast<int>(best_height), QImage::Format_ARGB32);
                result = rasterize(QIcon(QPixmap::fromImage(
                    image.convertToFormat(QImage::Format_ARGB32_Premultiplied))));
            }
            xcb_ewmh_get_wm_icon_reply_wipe(&reply);
            if (result != nullptr) {
                return result;
            }
        }
    }

    return resolve_app_id_icon(wm_class);
}
