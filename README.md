# x2d

FreeBSD-X's 2D canvas: the library apps, games and tools draw with.

- **Path**: lines, curves, arcs, rectangles, rounded rectangles, ellipses.
- **Painter**: fill and stroke (width, caps, joins, dashes), one colour, linear and
  radial gradients, picture patterns; translate, rotate, scale; clips; see-through
  layers; text in the desktop's font; pictures.

Everything is drawn by the processor into a picture (`fbx::raster::Canvas`), so it looks
the same with a graphics card and without. x2d stands on the SDK's rasteriser and fonts
(`sdk/xrender`) and needs nothing of the toolkit.

```
        apps
         |
        xkit      windows and widgets; CanvasWidget shows what a Painter drew
         |
        x2d       this: paths, text, pictures
         |
       xrender    the rasteriser, fonts, picture decoders
```

Its 3D counterpart is `sdk/x3d`.

```cpp
#include "x2d/painter.h"
using namespace fbx::x2d;

fbx::raster::Canvas canvas(320, 200);
Painter p(canvas);
Path heart;
heart.moveTo(160, 170).cubicTo(40, 90, 110, 20, 160, 70).cubicTo(210, 20, 280, 90, 160, 170).close();
p.fill(heart, Brush::linear(0, 20, 0, 170, {{0, Color{1, 0.3f, 0.4f}}, {1, Color{0.7f, 0, 0.2f}}}));
p.stroke(heart, Color{0.4f, 0, 0.1f}, {.width = 3, .join = Join::Round});
```

`xkit/painter.h` keeps the same names in `fbx::xkit` for apps written before x2d was a
library of its own.

The guide is [`docs/GUIDE.md`](docs/GUIDE.md).

Tests: `tests/unit/painter_test.cc` (`meson test "x2d Painter"`).

MIT licence.
