// SPDX-License-Identifier: LGPL-3.0-or-later

#include "ipc/path_watcher.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <cstdlib>

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

void write_plain(const QString &path, const char *text) {
    QFile f(path);
    expect(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "open plain");
    f.write(text);
    f.close();
}

void write_atomic(const QString &path, const char *text) {
    QSaveFile f(path);
    expect(f.open(QIODevice::WriteOnly), "open atomic");
    f.write(text);
    expect(f.commit(), "commit atomic");
}

bool wait_for(int &count, int target, int timeout_ms = 1000) {
    QElapsedTimer t;
    t.start();
    while (count < target && t.elapsed() < timeout_ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return count >= target;
}

void pump_ms(int ms) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
}

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);

    QTemporaryDir root;
    const QString target = root.filePath(QStringLiteral("a/b/config.ini"));

    int calls = 0;
    auto watcher = watch_path(target, [&] { ++calls; }, 30);

    // Create missing ancestor directories and file from scratch.
    expect(QDir().mkpath(root.filePath(QStringLiteral("a/b"))), "mkpath");
    write_plain(target, "v1\n");
    expect(wait_for(calls, 1), "fires after missing ancestors + file created");
    pump_ms(60);
    expect(calls == 1, "debounced to a single callback");

    // Burst of in-place writes collapses to one callback.
    calls = 0;
    write_plain(target, "v2\n");
    write_plain(target, "v3\n");
    write_plain(target, "v4\n");
    expect(wait_for(calls, 1), "fires after burst of in-place writes");
    pump_ms(60);
    expect(calls == 1, "burst collapsed into one callback");

    // Atomic rename replacement fires and re-arms for subsequent edits.
    calls = 0;
    write_atomic(target, "v5\n");
    expect(wait_for(calls, 1), "fires after atomic rename");
    pump_ms(60);
    calls = 0;
    write_plain(target, "v6\n");
    expect(wait_for(calls, 1), "still fires on in-place write after atomic rename");

    // Deletion and recreation still fire.
    calls = 0;
    expect(QFile::remove(target), "remove file");
    expect(wait_for(calls, 1), "fires after file deleted");
    pump_ms(60);
    calls = 0;
    write_plain(target, "v7\n");
    expect(wait_for(calls, 1), "fires after file recreated");

    if (failures != 0) {
        return EXIT_FAILURE;
    }
    std::puts("path_watcher: all passed");
    return EXIT_SUCCESS;
}
