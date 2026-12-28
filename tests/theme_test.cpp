// SPDX-License-Identifier: LGPL-3.0-or-later

#include "decoration/menu.h"
#include "decoration/shadow.h"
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

        // 6 px invisible outside resize border ring around unmaximized decorations only.
        using biome_decoration::Region;
        constexpr int cw = 300, ch = 200;
        constexpr int b = biome_decoration::kOutsideResizeBorder;
        expect(b == 6, "outside resize border is 6 px");
        frame->setMaximizedState(false);
        frame->layoutFor(cw, ch);
        const int fw = frame->width(), fh = frame->height();
        expect(frame->hitTest(fw / 2, -1, cw, ch, false) == Region::ResizeN, "1 px above frame -> ResizeN");
        expect(frame->hitTest(fw / 2, -b, cw, ch, false) == Region::ResizeN, "6 px above frame -> ResizeN");
        expect(frame->hitTest(fw / 2, -b - 1, cw, ch, false) == Region::None, "7 px above frame -> None");
        expect(frame->hitTest(fw / 2, fh, cw, ch, false) == Region::ResizeS, "1 px below frame -> ResizeS");
        expect(frame->hitTest(fw / 2, fh + b - 1, cw, ch, false) == Region::ResizeS, "6 px below frame -> ResizeS");
        expect(frame->hitTest(fw / 2, fh + b, cw, ch, false) == Region::None, "7 px below frame -> None");
        expect(frame->hitTest(-1, fh / 2, cw, ch, false) == Region::ResizeW, "1 px left of frame -> ResizeW");
        expect(frame->hitTest(-b, fh / 2, cw, ch, false) == Region::ResizeW, "6 px left of frame -> ResizeW");
        expect(frame->hitTest(-b - 1, fh / 2, cw, ch, false) == Region::None, "7 px left of frame -> None");
        expect(frame->hitTest(fw, fh / 2, cw, ch, false) == Region::ResizeE, "1 px right of frame -> ResizeE");
        expect(frame->hitTest(fw + b - 1, fh / 2, cw, ch, false) == Region::ResizeE, "6 px right of frame -> ResizeE");
        expect(frame->hitTest(fw + b, fh / 2, cw, ch, false) == Region::None, "7 px right of frame -> None");
        expect(frame->hitTest(-b, -b, cw, ch, false) == Region::ResizeNW, "outside NW corner -> ResizeNW");
        expect(frame->hitTest(fw + b - 1, -b, cw, ch, false) == Region::ResizeNE, "outside NE corner -> ResizeNE");
        expect(frame->hitTest(-b, fh + b - 1, cw, ch, false) == Region::ResizeSW, "outside SW corner -> ResizeSW");
        expect(frame->hitTest(fw + b - 1, fh + b - 1, cw, ch, false) == Region::ResizeSE, "outside SE corner -> ResizeSE");

        // Maximized windows have no outside resize ring.
        frame->setMaximizedState(true);
        frame->layoutFor(cw, ch);
        const int mw = frame->width(), mh = frame->height();
        expect(frame->hitTest(mw / 2, -1, cw, ch, true) == Region::None, "maximized above -> None");
        expect(frame->hitTest(-1, mh / 2, cw, ch, true) == Region::None, "maximized left -> None");
        expect(frame->hitTest(mw, mh / 2, cw, ch, true) == Region::None, "maximized right -> None");
        expect(frame->hitTest(mw / 2, mh, cw, ch, true) == Region::None, "maximized below -> None");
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

    // Shadow values come from the theme, are limited, and don't outlive their rules.
    write_file(dir + "/shadow/theme.conf", "[General]\nname=Shadow\n");
    write_file(dir + "/shadow/biome.css",
        "#biomeFrame { qproperty-shadowBlur: 20; qproperty-shadowRadius: 9999; qproperty-shadowOffsetY: 5; }\n"
        "#biomeFrame[focused=\"true\"] { qproperty-shadowColor: rgba(10, 20, 30, 50%); }\n");
    {
        using namespace biome_decoration;
        load_decoration_theme(dir, QStringLiteral("shadow"));
        std::unique_ptr<DecorationFrame> frame(create_decoration_frame());
        const ShadowStyle style = frame->shadowStyle();
        expect(style.color.red() == 10 && qAbs(style.color.alpha() - 127) <= 1, "shadow colour and opacity");
        expect(style.blur == 20 && style.radius == 64 && style.offset_x == 0 && style.offset_y == 5, "shadow sizes");
        frame->setFocusedState(false);
        expect(!frame->shadowStyle().visible(), "shadow colour resets once its rule stops matching");
        load_decoration_theme(dir, QStringLiteral("biome-only"));
        frame->repolish();
        expect(frame->shadowStyle() == ShadowStyle{}, "no shadow in a theme without one");
        expect(window_shadow({}, 1.0) == nullptr, "invisible style has no shadow");

        const auto shadow = window_shadow({QColor(0, 0, 0, 128), 20, 4, 0, 5}, 1.25);
        expect(shadow == window_shadow({QColor(0, 0, 0, 128), 20, 4, 0, 5}, 1.25), "shadow is cached");
        for (const QSize size : {QSize(400, 300), QSize(31, 17), QSize(400, 20)}) {
            const QRect inner(QPoint(0, 0), size), outer = inner.adjusted(-20, -15, 20, 25);
            QRect bounds;
            int area = 0;
            for (const ShadowPiece &piece : shadow_pieces(*shadow, size.width(), size.height())) {
                bounds |= piece.rect;
                const QRect inside = piece.rect & inner;
                area += piece.rect.width() * piece.rect.height() - inside.width() * inside.height();
            }
            expect(bounds == outer, "shadow reaches blur + offset past the frame");
            expect(area == outer.width() * outer.height() - size.width() * size.height(),
                "shadow pieces cover the outside exactly once");
        }
        // Clear at the outer corner, half opacity on a straight edge, clear under the frame.
        const QImage &corner = shadow->images[0];
        expect(qAlpha(corner.pixel(0, 0)) == 0, "shadow fades out");
        expect(qAlpha(corner.pixel(corner.width() - 1, corner.height() - 1)) == 0, "no shadow under the frame");
        const QImage &left = shadow->images[3];
        expect(qAbs(qAlpha(left.pixel(left.width() - 1, 0)) - 64) <= 5, "shadow is at half strength at its edge");
    }

    // UI and text scale: built-in fallback, external themes, frame metrics, shadow radius, and menus.
    {
        using namespace biome_decoration;
        load_decoration_theme({}, {}, {}, 1.0, 0.0);
        std::unique_ptr<DecorationFrame> frame(create_decoration_frame());
        const auto m100 = frame->metrics(false);
        const auto menu100 = render_menu(0, {{1, "Restore", false, true, false, false, {}},
                                             {2, "Close", false, true, false, false, {}}}, -1, 1.0);

        load_decoration_theme({}, {}, {}, 1.5, 0.0);
        frame->repolish();
        frame->layoutFor(200, 200);
        frame->invalidateMetrics();
        const auto m150 = frame->metrics(false);
        expect(m150.left > m100.left && m150.top > m100.top && m150.bottom > m100.bottom,
            "builtin theme metrics grow at 1.5x scale");
        expect(qApp->styleSheet().contains(QStringLiteral("* { font-size:")),
            "scaled builtin theme emits base font-size rule");
        const auto menu150 = render_menu(0, {{1, "Restore", false, true, false, false, {}},
                                             {2, "Close", false, true, false, false, {}}}, -1, 1.0);
        expect(menu150.frame.logical_width > menu100.frame.logical_width
               && menu150.frame.logical_height > menu100.frame.logical_height,
            "rendered window menu grows at 1.5x scale");

        // External theme: scales borders and shadowRadius, keeps shadowBlur/OffsetY unscaled,
        // and supports independent text_scale.
        write_file(dir + "/scaled/theme.conf", "[General]\nname=Scaled\n");
        write_file(dir + "/scaled/biome.css",
            "biome_decoration--DecorationFrame#biomeFrame { qproperty-shadowBlur: 24; qproperty-shadowRadius: 15; qproperty-shadowOffsetY: 6; qproperty-shadowColor: rgba(0, 0, 0, 50%); }\n"
            "QWidget#biomeBorderLeft { min-width: 4px; }\n"
            "QWidget#biomeBorderRight { min-width: 4px; }\n"
            "QWidget#biomeBorderBottom { min-height: 4px; }\n"
            "biome_decoration--DecorationButton { padding: 4px 8px; qproperty-iconSize: 8px 8px; }\n");
        write_file(dir + "/scaled/shared.css", "QMenu { icon-size: 22px; padding: 6px; }\n");

        load_decoration_theme(dir, QStringLiteral("scaled"), {}, 1.5, 0.0);
        frame->repolish();
        frame->layoutFor(200, 200);
        frame->invalidateMetrics();
        const auto ext150 = frame->metrics(false);
        expect(ext150.left == 6 && ext150.right == 6 && ext150.bottom == 6,
            "external theme 4px borders scale to 6px at 1.5x");
        const ShadowStyle sh150 = frame->shadowStyle();
        expect(sh150.radius == 23 && sh150.blur == 24 && sh150.offset_y == 6,
            "external theme scales shadowRadius while keeping shadowBlur and shadowOffsetY");
        expect(qApp->styleSheet().contains(QStringLiteral("icon-size: 33px;")),
            "external theme shared.css icon-size scales to 33px at 1.5x");

        load_decoration_theme(dir, QStringLiteral("scaled"), {}, 1.0, 1.5);
        frame->repolish();
        frame->layoutFor(200, 200);
        frame->invalidateMetrics();
        const auto extTextOnly = frame->metrics(false);
        expect(extTextOnly.left == 4 && extTextOnly.right == 4 && extTextOnly.bottom == 4,
            "text_scale-only keeps UI borders at 1.0x");
        expect(qApp->styleSheet().contains(QStringLiteral("* { font-size:")),
            "text_scale-only emits base font-size rule");
    }

    if (failures != 0) {
        return EXIT_FAILURE;
    }
    std::puts("theme: all passed");
    return EXIT_SUCCESS;
}
