#pragma once

// A Drawing made into pixels by the graphics card, on Vulkan 1.1.
//
//   Drawing d(w, h);
//   { Painter p(d, scale); ... }
//   raster::Raster out;
//   if (!gpu || !gpu->draw(d, out)) { raster::Canvas c(w, h); d.play(c); out = c.toRaster(); }
//
// It shows what Drawing::play shows, but for the edges of shapes: the processor works out
// how much of each pixel a shape covers, the card tries a few places in it (4, or 8), so an
// edge has that many steps from there to not there.
//
// How: each shape's triangles are counted into the stencil, then a rectangle over it is
// coloured where the count says inside (stencil, then cover). A clip is one bit of the
// stencil; a layer is a picture drawn off to the side and put down as one.

#include <cstdint>
#include <expected>
#include <memory>
#include <string>

#include "x2d/drawing.h"

namespace fbx::x2d {

class GpuRenderer {
public:
    struct Options {
        bool software = false;   // the processor's Vulkan, even where there's a card
        int samples = 4;         // places tried in a pixel: 4 or 8 (8 only where the device can)
    };
    // Opens the device (in a sandboxed app: before the sandbox closes). The error says why not.
    // Give it back before the program ends, not in a static's destructor: the processor's
    // Vulkan has taken itself apart by then.
    static std::expected<std::unique_ptr<GpuRenderer>, std::string> create(const Options& options);
    static std::expected<std::unique_ptr<GpuRenderer>, std::string> create() { return create(Options{}); }
    ~GpuRenderer();

    // The drawing on nothing, as straight RGBA in `out`. False: it couldn't (problem() says
    // why), `out` is as it was, and play() will do.
    bool draw(const Drawing& drawing, raster::Raster& out);
    [[nodiscard]] const std::string& problem() const noexcept;
    [[nodiscard]] const std::string& deviceName() const noexcept;
    [[nodiscard]] bool onCpu() const noexcept;
    [[nodiscard]] int samples() const noexcept;
    // How many pictures have gone to the device. One a drawing shows again and again goes
    // once: it is kept there while anyone holds it (so a picture, once drawn, mustn't be
    // changed: make another).
    [[nodiscard]] uint64_t picturesSent() const noexcept;

private:
    struct Impl;
    explicit GpuRenderer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace fbx::x2d
