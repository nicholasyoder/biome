// SPDX-License-Identifier: LGPL-3.0-or-later

#include "ipc/path_watcher.h"

#include <QFileInfo>

#include <utility>

PathWatcher::PathWatcher(QString path, std::function<void()> on_change, int debounce_ms)
    : path_(QFileInfo(path).absoluteFilePath()), on_change_(std::move(on_change)) {
    debounce_.setSingleShot(true);
    debounce_.setInterval(debounce_ms);

    QObject::connect(&debounce_, &QTimer::timeout, &debounce_, [this] {
        rearm();
        if (on_change_) {
            on_change_();
        }
    });
    auto trigger = [this] { debounce_.start(); };
    QObject::connect(&watcher_, &QFileSystemWatcher::fileChanged, &debounce_, trigger);
    QObject::connect(&watcher_, &QFileSystemWatcher::directoryChanged, &debounce_, trigger);

    rearm();
}

PathWatcher::~PathWatcher() {
    debounce_.stop();
}

void PathWatcher::rearm() {
    if (!watcher_.files().isEmpty()) {
        watcher_.removePaths(watcher_.files());
    }
    if (!watcher_.directories().isEmpty()) {
        watcher_.removePaths(watcher_.directories());
    }

    if (QFileInfo::exists(path_)) {
        watcher_.addPath(path_);
    }
    QString dir = QFileInfo(path_).path();
    while (!QFileInfo::exists(dir) && dir != QFileInfo(dir).path()) {
        dir = QFileInfo(dir).path();
    }
    if (QFileInfo::exists(dir)) {
        watcher_.addPath(dir);
    }
}

std::unique_ptr<PathWatcher> watch_path(
    const QString &path, std::function<void()> on_change, int debounce_ms) {
    return std::make_unique<PathWatcher>(path, std::move(on_change), debounce_ms);
}
