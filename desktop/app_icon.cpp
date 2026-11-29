// SPDX-License-Identifier: LGPL-3.0-or-later

#include "app_icon.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QImage>
#include <QPixmap>
#include <QPixmapCache>
#include <QSettings>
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
    dirs << QDir::homePath() + "/.local/share";
    const char *env = std::getenv("XDG_DATA_DIRS");
    QString value = (env != nullptr && env[0] != '\0')
        ? QString::fromLocal8Bit(env)
        : QStringLiteral("/usr/local/share:/usr/share");
    dirs << value.split(':', Qt::SkipEmptyParts);
    return dirs;
}

QString find_desktop_file_exact(const QString &id) {
    for (const QString &dir : data_dirs()) {
        QString path = dir + "/applications/" + id + ".desktop";
        if (QFileInfo::exists(path)) {
            return path;
        }
    }
    return QString();
}

// Non-recursive fallback matching StartupWMClass=.
QString find_desktop_file_by_wm_class(const QString &id) {
    for (const QString &dir : data_dirs()) {
        QDir applications_dir(dir + "/applications");
        if (!applications_dir.exists()) {
            continue;
        }
        const QFileInfoList entries =
            applications_dir.entryInfoList(QStringList() << "*.desktop", QDir::Files);
        for (const QFileInfo &entry : entries) {
            QSettings settings(entry.absoluteFilePath(), QSettings::IniFormat);
            if (settings.value("Desktop Entry/StartupWMClass").toString() == id) {
                return entry.absoluteFilePath();
            }
        }
    }
    return QString();
}

QIcon icon_from_desktop_file(const QString &path) {
    QSettings settings(path, QSettings::IniFormat);
    QString icon_value = settings.value("Desktop Entry/Icon").toString();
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

IconImagePtr resolve_app_id_icon(const std::string &app_id) {
    if (app_id.empty()) {
        return nullptr;
    }
    auto cached = g_app_id_icon_cache.find(app_id);
    if (cached != g_app_id_icon_cache.end()) {
        return cached->second;
    }

    QString id = QString::fromStdString(app_id);
    QString path = find_desktop_file_exact(id);
    if (path.isEmpty()) {
        path = find_desktop_file_by_wm_class(id);
    }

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
