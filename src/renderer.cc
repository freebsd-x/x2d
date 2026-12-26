#include "x2d/renderer.h"

#include <new>

namespace fbx::x2d {

bool CpuRenderer::draw(const Drawing& drawing, raster::Raster& out) {
    if (!drawing.width() || !drawing.height()) {
        problem_ = "A drawing of no size";
        return false;
    }
    try {
        raster::Canvas canvas(drawing.width(), drawing.height());
        drawing.play(canvas);
        raster::Raster made = canvas.toRaster();
        if (made.empty()) throw std::bad_alloc();   // (a canvas too large to be made is empty)
        out = std::move(made);
    } catch (const std::bad_alloc&) {
        problem_ = "Out of memory";
        return false;
    }
    problem_.clear();
    return true;
}

}  // namespace fbx::x2d
