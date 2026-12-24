// SPDX-License-Identifier: LGPL-3.0-or-later

#include "shadow.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace biome_decoration {

namespace {

// Pieces reach this far under the frame, so that no gap shows at its edge.
constexpr int kOverlap = 1;
constexpr size_t kCacheSize = 8;

// Which end of an axis a piece sits at; Middle is the stretched part.
enum class End { Near, Middle, Far };
struct Placement {
    End x, y;
};
constexpr Placement kPlacements[kShadowPieceCount] = {
    {End::Near, End::Near}, {End::Middle, End::Near}, {End::Far, End::Near},
    {End::Near, End::Middle}, {End::Far, End::Middle},
    {End::Near, End::Far}, {End::Middle, End::Far}, {End::Far, End::Far},
};

// How much of a pixel at (x, y) from a rounded corner's two edges is inside it.
double corner_coverage(double x, double y, double radius) {
    if (x < radius && y < radius) {
        return std::clamp(radius - std::hypot(radius - x, radius - y) + 0.5, 0.0, 1.0);
    }
    return std::clamp(std::min(x, y) + 0.5, 0.0, 1.0);
}

// One blurred corner of a large rounded rectangle, by distance from its edges.
// The other corners mirror it, and beyond its extent the blur doesn't change.
class BlurredCorner {
public:
    BlurredCorner(double blur, double radius)
            : reach_(static_cast<int>(std::ceil(blur))),
              size_(2 * reach_ + static_cast<int>(std::ceil(radius)) + 1),
              values_(static_cast<size_t>(size_) * size_) {
        // CSS's definition: sigma is half the blur radius. Cut off at 2 sigma
        // and normalized, so it reaches exactly 0.
        std::vector<float> kernel(2 * reach_ + 1);
        const double sigma = blur / 2;
        float sum = 0;
        for (int i = -reach_; i <= reach_; ++i) {
            sum += kernel[i + reach_] = static_cast<float>(std::exp(-i * i / (2 * sigma * sigma)));
        }
        for (float &weight : kernel) {
            weight /= sum;
        }

        std::vector<float> mask(values_.size());
        for (int y = reach_; y < size_; ++y) {
            for (int x = reach_; x < size_; ++x) {
                mask[index(x, y)] = static_cast<float>(corner_coverage(x - reach_ + 0.5, y - reach_ + 0.5, radius));
            }
        }
        std::vector<float> rows(values_.size());
        for (int y = reach_; y < size_; ++y) {
            for (int x = 0; x < size_; ++x) {
                for (int i = -reach_; i <= reach_; ++i) {
                    rows[index(x, y)] += kernel[i + reach_] * mask[index(std::clamp(x + i, 0, size_ - 1), y)];
                }
            }
        }
        for (int y = 0; y < size_; ++y) {
            for (int i = -reach_; i <= reach_; ++i) {
                const int from = std::clamp(y + i, 0, size_ - 1);
                for (int x = 0; x < size_; ++x) {
                    values_[index(x, y)] += kernel[i + reach_] * rows[index(x, from)];
                }
            }
        }
    }

    double at(double x, double y) const {
        x = std::clamp(x + reach_ - 0.5, 0.0, size_ - 1.0);
        y = std::clamp(y + reach_ - 0.5, 0.0, size_ - 1.0);
        const int x0 = static_cast<int>(x), y0 = static_cast<int>(y);
        const int x1 = std::min(x0 + 1, size_ - 1), y1 = std::min(y0 + 1, size_ - 1);
        const double fx = x - x0, fy = y - y0;
        return (values_[index(x0, y0)] * (1 - fx) + values_[index(x1, y0)] * fx) * (1 - fy) +
            (values_[index(x0, y1)] * (1 - fx) + values_[index(x1, y1)] * fx) * fy;
    }

private:
    size_t index(int x, int y) const { return static_cast<size_t>(y) * size_ + x; }

    int reach_, size_; // pixels
    std::vector<float> values_;
};

// One axis of a piece's image: pixel centres as logical distances inwards from
// the frame's edge at that end.
struct Axis {
    End end;
    int outside, inside; // logical
    int offset; // of the shadow, inwards
    int pixels;

    double frame_distance(int pixel) const {
        const double along = (pixel + 0.5) * (outside + inside) / pixels;
        return end == End::Far ? inside - along : along - outside;
    }
};

Axis make_axis(End end, bool is_corner, int near, int far, int offset, int corner, double scale) {
    if (end == End::Middle) {
        return {end, 0, 1, 0, 1};
    }
    Axis axis{end, end == End::Near ? near : far, is_corner ? corner : kOverlap, end == End::Near ? offset : -offset, 0};
    axis.pixels = std::max(1, static_cast<int>(std::lround((axis.outside + axis.inside) * scale)));
    return axis;
}

QImage render_piece(const Shadow &shadow, const BlurredCorner &blurred, Placement place) {
    const ShadowStyle &style = shadow.style;
    const bool is_corner = place.x != End::Middle && place.y != End::Middle;
    const Axis ax = make_axis(place.x, is_corner, shadow.left, shadow.right, style.offset_x, shadow.corner, shadow.scale);
    const Axis ay = make_axis(place.y, is_corner, shadow.top, shadow.bottom, style.offset_y, shadow.corner, shadow.scale);
    constexpr double kFar = 1e6;
    QImage image(ax.pixels, ay.pixels, QImage::Format_ARGB32_Premultiplied);
    for (int py = 0; py < ay.pixels; ++py) {
        auto *row = reinterpret_cast<QRgb *>(image.scanLine(py));
        const double y = ay.end == End::Middle ? kFar : ay.frame_distance(py);
        for (int px = 0; px < ax.pixels; ++px) {
            const double x = ax.end == End::Middle ? kFar : ax.frame_distance(px);
            double alpha = blurred.at((x - ax.offset) * shadow.scale, (y - ay.offset) * shadow.scale);
            if (is_corner) {
                // Nothing under the frame, where a translucent client would show it.
                alpha *= 1 - corner_coverage((x - kOverlap) * shadow.scale, (y - kOverlap) * shadow.scale,
                    style.radius * shadow.scale);
            }
            row[px] = qPremultiply(qRgba(style.color.red(), style.color.green(), style.color.blue(),
                static_cast<int>(std::lround(alpha * style.color.alpha()))));
        }
    }
    return image;
}

} // namespace

std::shared_ptr<const Shadow> window_shadow(const ShadowStyle &style, double scale) {
    static std::vector<std::shared_ptr<const Shadow>> cache; // most recent last
    if (!style.visible()) {
        return nullptr;
    }
    const auto it = std::find_if(cache.begin(), cache.end(),
        [&](const auto &shadow) { return shadow->style == style && shadow->scale == scale; });
    if (it != cache.end()) {
        std::rotate(it, it + 1, cache.end());
        return cache.back();
    }

    auto shadow = std::make_shared<Shadow>();
    shadow->style = style;
    shadow->scale = scale;
    shadow->left = std::max(0, style.blur - style.offset_x);
    shadow->right = std::max(0, style.blur + style.offset_x);
    shadow->top = std::max(0, style.blur - style.offset_y);
    shadow->bottom = std::max(0, style.blur + style.offset_y);
    shadow->corner = style.radius + style.blur + std::max(std::abs(style.offset_x), std::abs(style.offset_y));
    const BlurredCorner blurred(style.blur * scale, style.radius * scale);
    for (int i = 0; i < kShadowPieceCount; ++i) {
        shadow->images[i] = render_piece(*shadow, blurred, kPlacements[i]);
    }
    if (cache.size() >= kCacheSize) {
        cache.erase(cache.begin());
    }
    cache.push_back(shadow);
    return shadow;
}

std::array<ShadowPiece, kShadowPieceCount> shadow_pieces(const Shadow &shadow, int frame_width, int frame_height) {
    std::array<ShadowPiece, kShadowPieceCount> pieces;
    if (frame_width <= 0 || frame_height <= 0) {
        return pieces;
    }
    // Start and length on one axis; corners shrink to meet halfway on a small frame.
    struct Span {
        int start, length;
        double source_start, source_length; // as fractions of the image
    };
    const auto span = [&](End end, bool is_corner, int near, int far, int frame) -> Span {
        const int near_corner = std::min(shadow.corner, frame / 2);
        const int far_corner = std::min(shadow.corner, frame - frame / 2);
        if (end == End::Middle) {
            return {near_corner, frame - near_corner - far_corner, 0, 1};
        }
        const int outside = end == End::Near ? near : far;
        const int full = is_corner ? shadow.corner : kOverlap;
        const int inside = is_corner ? (end == End::Near ? near_corner : far_corner) : kOverlap;
        const double shown = static_cast<double>(outside + inside) / (outside + full);
        return end == End::Near ? Span{-outside, outside + inside, 0, shown}
                                : Span{frame - inside, outside + inside, 1 - shown, shown};
    };
    for (int i = 0; i < kShadowPieceCount; ++i) {
        const Placement place = kPlacements[i];
        const bool is_corner = place.x != End::Middle && place.y != End::Middle;
        const Span x = span(place.x, is_corner, shadow.left, shadow.right, frame_width);
        const Span y = span(place.y, is_corner, shadow.top, shadow.bottom, frame_height);
        if (x.length <= 0 || y.length <= 0) {
            continue;
        }
        const QImage &image = shadow.images[i];
        pieces[i].rect = {x.start, y.start, x.length, y.length};
        pieces[i].source = {x.source_start * image.width(), y.source_start * image.height(),
            x.source_length * image.width(), y.source_length * image.height()};
    }
    return pieces;
}

} // namespace biome_decoration
