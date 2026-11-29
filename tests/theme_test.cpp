// SPDX-License-Identifier: LGPL-3.0-or-later

#include "decoration/theme.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QPalette>
#include <QStyle>
#include <QTemporaryDir>
#include <QTextStream>

#include <cstdio>
#include <cstdlib>
#include <memory>

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

void write_file(const QString &path, const char *text) {
    expect(QDir().mkpath(QFileInfo(path).absolutePath()), "mkpath for theme file");
    QFile f(path);
    expect(f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text), "open theme file");
    QTextStream(&f) << text;
}

} // namespace

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    QTemporaryDir root;
    const QString dir = root.path();

    // Built-in fallback loads cleanly with resolved palette colors and valid frame metrics.
    biome_decoration::load_decoration_theme();
    const QString builtin = qApp->styleSheet();
    expect(!builtin.isEmpty(), "builtin stylesheet is non-empty");
    expect(builtin.contains(QStringLiteral(":/biome/decoration/icons/")), "builtin references qrc icons");
    expect(!builtin.contains(QStringLiteral("palette(")), "builtin has no unresolved palette() calls");
    {
        std::unique_ptr<biome_decoration::DecorationFrame> frame(biome_decoration::create_decoration_frame());
        const auto normal = frame->metrics(false);
        const auto max = frame->metrics(true);
        expect(normal.left > 0 && normal.right > 0 && normal.top > 0 && normal.bottom > 0,
            "builtin unmaximized metrics > 0");
        expect(max.left == 0 && max.right == 0 && max.bottom == 0 && max.top > 0,
            "builtin maximized metrics drop borders");
    }

    // Theme with shared.css and [Palette] but no biome.css counts as unusable -> builtin fallback.
    write_file(dir + "/shared-only/theme.conf", "[General]\nname=SharedOnly\n\n[Palette]\nwindow=#112233\n");
    write_file(dir + "/shared-only/shared.css", "QMenu { background: #112233; }\n");
    biome_decoration::load_decoration_theme(dir, QStringLiteral("shared-only"));
    expect(qApp->styleSheet() == builtin, "theme with only shared.css falls back to builtin");
    expect(QApplication::palette().color(QPalette::Window)
            == QApplication::style()->standardPalette().color(QPalette::Window),
        "rejected theme does not leave its palette applied");

    // Theme with whitespace-only biome.css and non-empty shared.css also falls back.
    write_file(dir + "/blank-biome/theme.conf", "[General]\nname=BlankBiome\n");
    write_file(dir + "/blank-biome/biome.css", "   \n\t\n");
    write_file(dir + "/blank-biome/shared.css", "QMenu { background: #223344; }\n");
    biome_decoration::load_decoration_theme(dir, QStringLiteral("blank-biome"));
    expect(qApp->styleSheet() == builtin, "theme with blank biome.css falls back to builtin");

    // Layered theme inheriting biome.css from parent + shared.css + [Palette] + accent override.
    write_file(dir + "/parent/theme.conf", "[General]\nname=Parent\n\n[Palette]\nwindow=#121314\nhighlight=#102030\n");
    write_file(dir + "/parent/biome.css", "QWidget#biomeTitlebar { background: #121314; }\n");
    write_file(dir + "/child/theme.conf", "[General]\nname=Child\nparent_themes=parent\n");
    write_file(dir + "/child/shared.css", "QMenu { color: #fefefe; }\n");
    biome_decoration::load_decoration_theme(dir, QStringLiteral("child"), QColor(0xaa, 0xbb, 0xcc));
    const QString layered = qApp->styleSheet();
    expect(layered.contains(QStringLiteral("#121314")), "parent biome.css loaded");
    expect(layered.contains(QStringLiteral("#fefefe")), "child shared.css loaded");
    expect(layered.contains(QStringLiteral("rgb(170, 187, 204)")), "accent override applied to switcher highlight");
    expect(QApplication::palette().color(QPalette::Window) == QColor(0x12, 0x13, 0x14), "parent palette applied");
    expect(QApplication::palette().color(QPalette::Highlight) == QColor(0xaa, 0xbb, 0xcc), "accent overrides highlight");

    // Theme with biome.css and no shared.css still loads.
    write_file(dir + "/biome-only/theme.conf", "[General]\nname=BiomeOnly\n");
    write_file(dir + "/biome-only/biome.css", "QWidget#biomeTitlebar { background: #202020; }\n");
    biome_decoration::load_decoration_theme(dir, QStringLiteral("biome-only"));
    expect(qApp->styleSheet().contains(QStringLiteral("#202020")), "biome-only theme loads without shared.css");

    // Missing theme falls back cleanly and drops previous palette.
    biome_decoration::load_decoration_theme(dir, QStringLiteral("does-not-exist"));
    expect(qApp->styleSheet() == builtin, "missing theme falls back to builtin");
    expect(QApplication::palette().color(QPalette::Window)
            == QApplication::style()->standardPalette().color(QPalette::Window),
        "missing theme resets palette to standard");

    if (failures != 0) {
        return EXIT_FAILURE;
    }
    std::puts("theme: all passed");
    return EXIT_SUCCESS;
}
