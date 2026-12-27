#pragma once

// A drawing kept as what was drawn, not as pixels: what a Painter did, in the order it did
// it, in the pixels of the picture it is for. The same drawing can then be made into pixels
// by the processor (play) or by the graphics card (x2d/gpu.h), and comes out alike.
//
//   Drawing d(640, 480);
//   Painter p(d, scale);          // the same Painter, every call of it
//   p.fill(path, brush);
//   d.play(canvas);               // or GpuRenderer::draw(d, ...)

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "xrender/raster.h"

namespace fbx::x2d {

class Drawing {
public:
    // For a picture of this many pixels.
    Drawing(uint32_t width, uint32_t height) : width_(width), height_(height) {}
    [[nodiscard]] uint32_t width() const noexcept { return width_; }
    [[nodiscard]] uint32_t height() const noexcept { return height_; }

    struct Op {
        enum class Kind : uint8_t {
            Fill,         // contours by even_odd, with paint
            Pattern,      // contours by even_odd, with picture laid side by side through matrix
            Image,        // picture through matrix, opacity; tint (if any) in place of its colour;
                          // only its `part` (x, y, width, height in its pixels) if that has a width
            Clip,         // from now only inside contours (and inside what it was clipped to)
            Unclip,       // the last `count` clips are no more
            BeginLayer,   // what follows is put down as one at EndLayer, `opacity` see-through
            EndLayer,
            Clear,        // every pixel see-through again
        };
        Kind kind = Kind::Fill;
        bool even_odd = false;
        raster::Contours contours;
        raster::Paint paint;
        std::shared_ptr<const raster::Raster> picture;
        raster::Matrix matrix;
        float opacity = 1;
        std::optional<raster::Color> tint;
        uint32_t count = 0;
        std::array<uint32_t, 4> part{};
    };
    [[nodiscard]] const std::vector<Op>& ops() const noexcept { return ops_; }
    [[nodiscard]] bool empty() const noexcept { return ops_.empty(); }
    // Nothing drawn again, for the next frame.
    void clear() noexcept { ops_.clear(); }

    // Made into pixels by the processor, over what the canvas has: just as if the Painter
    // had drawn on that canvas itself. The canvas should be of the drawing's size.
    void play(raster::Canvas& canvas) const;

private:
    friend class Painter;
    friend class GpuRenderer;   // (its trial drawing)
    uint32_t width_, height_;
    std::vector<Op> ops_;
};

}  // namespace fbx::x2d
