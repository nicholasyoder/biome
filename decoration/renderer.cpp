// SPDX-License-Identifier: LGPL-3.0-or-later

#include "renderer.h"
#include "frame_widget.h"
#include "layout.h"

#include <QImage>
#include <QPainter>
#include <QRect>
#include <QRegion>
#include <QString>
#include <QTransform>
#include <QWidget>

#include <cmath>
#include <cstring>

namespace biome_decoration {

namespace {

constexpr double kEpsilon = 1e-3;

// The inner end's spare row/column is only partly painted: fill it from its neighbour.
void bleed_inner_edges(QImage &image, const QRect &source, double scale, bool outer_right, bool outer_bottom) {
    const int w = image.width(), h = image.height();
    if (w >= 2 && w > source.width() * scale + kEpsilon) {
        const int to = outer_right ? 0 : w - 1, from = outer_right ? 1 : w - 2;
        for (int y = 0; y < h; ++y) {
            auto *row = reinterpret_cast<uint32_t *>(image.scanLine(y));
            row[to] = row[from];
        }
    }
    if (h >= 2 && h > source.height() * scale + kEpsilon) {
        const int to = outer_bottom ? 0 : h - 1, from = outer_bottom ? 1 : h - 2;
        std::memcpy(image.scanLine(to), image.constScanLine(from), static_cast<size_t>(w) * 4);
    }
}

// Paints source (logical, within widget) into an image of the given size.
QImage paint_widget(QWidget *widget, double scale, const QRect &source, QSize pixels, const QTransform &transform) {
    QImage image(pixels, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(scale);
    image.fill(Qt::transparent);
    IconButton::render_scale = scale;
    {
        QPainter painter(&image);
        painter.setTransform(transform);
        widget->render(&painter, QPoint(), QRegion(source));
    }
    IconButton::render_scale = 1.0;
    return image;
}

} // namespace

RenderedFrame render_widget(QWidget *widget, double scale, QSize pixels) {
    const QRect rect = widget->rect();
    const QSizeF scaled = QSizeF(rect.size()) * scale;
    const bool stretch = !pixels.isEmpty();
    if (!stretch) {
        pixels = scaled.toSize(); // rounds
    }
    if (pixels.isEmpty()) {
        return {};
    }

    RenderedFrame frame;
    QTransform transform;
    if (stretch) {
        transform.scale(pixels.width() / scaled.width(), pixels.height() / scaled.height());
    }
    frame.image = paint_widget(widget, scale, rect, pixels, transform);
    frame.logical_width = rect.width();
    frame.logical_height = rect.height();
    return frame;
}

bool update_decoration(DecorationFrame *widget, int content_width, int content_height,
        bool focused, bool urgent, bool maximized, const char *title, const IconImage *icon,
        Region hovered_region, Region pressed_region) {
    if (widget == nullptr || content_width <= 0 || content_height <= 0) {
        return false;
    }
    widget->setMaximizedState(maximized);
    widget->layoutFor(content_width, content_height);
    widget->setFocusedState(focused);
    widget->setUrgentState(urgent);
    widget->setTitle(QString::fromUtf8(title != nullptr ? title : ""));
    widget->setIcon(icon);
    widget->setHoveredRegion(hovered_region);
    widget->setPressedRegion(pressed_region);
    return true;
}

int strip_pixels(int length, double scale) {
    return static_cast<int>(std::ceil(length * scale - kEpsilon));
}

RenderedFrame render_decoration_strip(DecorationFrame *widget, Strip strip, double scale) {
    const QRect source = widget->stripRect(strip);
    if (source.isEmpty()) {
        return {};
    }
    const bool right = strip_outer_right(strip), bottom = strip_outer_bottom(strip);
    const int width = strip_pixels(source.width(), scale), height = strip_pixels(source.height(), scale);
    RenderedFrame frame;
    // Outer edges land on whole pixels; the leftover fraction goes to the inner end.
    const QTransform shift = QTransform::fromTranslate(
        right ? width / scale - source.width() : 0, bottom ? height / scale - source.height() : 0);
    frame.image = paint_widget(widget, scale, source, {width, height}, shift);
    bleed_inner_edges(frame.image, source, scale, right, bottom);
    frame.logical_width = source.width();
    frame.logical_height = source.height();
    return frame;
}

} // namespace biome_decoration
