#pragma once

// What makes a Drawing into pixels: the processor (CpuRenderer, here) or the graphics card
// (GpuRenderer, x2d/gpu.h). An app can hold one and not mind which:
//
//   std::unique_ptr<Renderer> r = bestRenderer();     // (x2d/gpu.h) the card, or else this
//   raster::Raster out;
//   if (!r->draw(drawing, out)) show(r->problem());
//
// The two show the same drawing, but for the edges of shapes: the processor works out how
// much of each pixel a shape covers, the card tries a few places in it.

#include <string>

#include "x2d/drawing.h"

namespace fbx::x2d {

class Renderer {
public:
    virtual ~Renderer() = default;
    // The drawing on nothing, as straight RGBA in `out`. False: it couldn't (problem() says
    // why) and `out` is as it was.
    virtual bool draw(const Drawing& drawing, raster::Raster& out) = 0;
    [[nodiscard]] virtual const std::string& problem() const noexcept = 0;
    // Is it the processor that draws (this one; or the card's API worked out by it)?
    [[nodiscard]] virtual bool onCpu() const noexcept = 0;
};

// The processor's: Drawing::play on a canvas of the drawing's size. Always there; the same
// pixels, to the byte, as a Painter drawing on that canvas itself.
class CpuRenderer final : public Renderer {
public:
    bool draw(const Drawing& drawing, raster::Raster& out) override;
    [[nodiscard]] const std::string& problem() const noexcept override { return problem_; }
    [[nodiscard]] bool onCpu() const noexcept override { return true; }

private:
    std::string problem_;
};

}  // namespace fbx::x2d
