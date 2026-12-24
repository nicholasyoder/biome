// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Window drop shadows: a blurred rounded rectangle, cut into corners and
// stretchable edges so that resizing a window never redraws it.

#pragma once

#include <QColor>
#include <QImage>
#include <QRect>
#include <QRectF>

#include <array>
#include <memory>

namespace biome_decoration {

// Logical pixels, from the theme's qproperty-shadow* values on #biomeFrame.
struct ShadowStyle {
    QColor color; // alpha is the shadow's opacity
    int blur = 0; // how far it fades out past its edge, like CSS's blur radius
    int radius = 0;
    int offset_x = 0, offset_y = 0;

    bool visible() const { return blur > 0 && color.isValid() && color.alpha() > 0; }
    bool operator==(const ShadowStyle &o) const {
        return color == o.color && blur == o.blur && radius == o.radius && offset_x == o.offset_x &&
            offset_y == o.offset_y;
    }
};

constexpr int kShadowPieceCount = 8;

struct Shadow {
    ShadowStyle style;
    double scale = 1.0;
    int left = 0, top = 0, right = 0, bottom = 0; // reach outside the frame
    int corner = 0; // reach of the corner pieces inside the frame
    std::array<QImage, kShadowPieceCount> images; // premultiplied ARGB32
};

// Null if style draws nothing. Recent ones are cached and shared.
std::shared_ptr<const Shadow> window_shadow(const ShadowStyle &style, double scale);

// Where a piece goes around a frame of the given size, relative to its
// top-left, and which part of the image to show. Empty rect: not needed.
struct ShadowPiece {
    QRect rect;
    QRectF source;
};
std::array<ShadowPiece, kShadowPieceCount> shadow_pieces(const Shadow &shadow, int frame_width, int frame_height);

} // namespace biome_decoration
