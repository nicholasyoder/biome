// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Debounced file watcher that survives missing ancestors and atomic renames
// (QSettings/QSaveFile) by watching both the file and its nearest existing
// ancestor directory, re-arming on every callback.

#pragma once

#include <QFileSystemWatcher>
#include <QString>
#include <QTimer>

#include <functional>
#include <memory>

class PathWatcher {
public:
    PathWatcher(QString path, std::function<void()> on_change, int debounce_ms = 150);
    ~PathWatcher();

    PathWatcher(const PathWatcher &) = delete;
    PathWatcher &operator=(const PathWatcher &) = delete;

private:
    void rearm();

    QString path_;
    std::function<void()> on_change_;
    QFileSystemWatcher watcher_;
    QTimer debounce_;
};

std::unique_ptr<PathWatcher> watch_path(
    const QString &path, std::function<void()> on_change, int debounce_ms = 150);
