#pragma once

// A Drawing made into pixels by the graphics card, on Vulkan (1.0 is enough to draw; drawing
// straight into a window's picture takes 1.1).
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

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>

#include "x2d/renderer.h"

namespace fbx::x2d {

// A picture of somebody else's on the same graphics card, drawn in without a copy (the
// app's window has such: xkit/shared_image.h): RGBA, 8 bits, optimal tiling, to be a colour
// attachment, sampled and copied from; memory of its own, exported as `fd`. Between drawings
// it's in the general layout and belongs to VK_QUEUE_FAMILY_EXTERNAL.
struct SharedMemory {
    int fd = -1;                                  // closed by open(), if it makes a surface of it
    uint64_t bytes = 0;
    uint32_t width = 0, height = 0;
    std::array<uint8_t, 16> device{}, driver{};   // the card it's on, and its driver (UUIDs)
};

class GpuRenderer final : public Renderer {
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
    ~GpuRenderer() override;

    // The drawing on nothing, as straight RGBA in `out`. False: it couldn't (problem() says
    // why), `out` is as it was, and play() will do.
    bool draw(const Drawing& drawing, raster::Raster& out) override;

    // Another's picture to draw in. Null: it can't be (problem() says why; the fd is still
    // the caller's), and draw() into a Raster will do. It may outlive the renderer.
    class Surface;
    [[nodiscard]] std::shared_ptr<Surface> open(const SharedMemory& memory);
    // The drawing, of the surface's size, in it: on nothing, its colours times their alpha
    // (premultiplied). The call returns when it is drawn. False: it couldn't.
    bool draw(const Drawing& drawing, Surface& surface);
    // The same, but it returns as soon as the device has the drawing: the next one can be
    // recorded, and got ready, while it draws. One at a time: a start() or a draw() waits by
    // itself for the one before. Nobody may look at the surface before finish(), or before
    // another start() has returned. False: it couldn't, nor did the one before if that was
    // still being drawn. `before` is called when all is ready, just before the device gets it:
    // for whoever must first wait until nobody reads the surface any more.
    bool start(const Drawing& drawing, Surface& surface, const std::function<void()>& before = {});
    // Waits until what start() sent is drawn (at once if nothing is). False: it couldn't.
    bool finish();
    [[nodiscard]] const std::string& problem() const noexcept override;
    [[nodiscard]] const std::string& deviceName() const noexcept;
    [[nodiscard]] bool onCpu() const noexcept override;
    [[nodiscard]] int samples() const noexcept;
    // How many pictures have gone to the device. One a drawing shows again and again goes
    // once: it is kept there while anyone holds it (so a picture, once drawn, mustn't be
    // changed: make another).
    [[nodiscard]] uint64_t picturesSent() const noexcept;
    // For measuring: the milliseconds, of all drawings so far, spent waiting for the device
    // to finish. The rest of a drawing's time is this library's own work on the processor.
    [[nodiscard]] double waitedMs() const noexcept;

private:
    struct Impl;
    explicit GpuRenderer(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> impl_;
};

// The card's where there is one, or else the processor's own (never Vulkan worked out by
// the processor: ours is as fast, and exact). In a sandboxed app: before the sandbox closes.
// Give it back before the program ends, as a GpuRenderer.
[[nodiscard]] std::unique_ptr<Renderer> bestRenderer();

}  // namespace fbx::x2d
