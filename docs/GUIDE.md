# Drawing in 2D with x2d

x2d is the canvas of the FreeBSD-X SDK. The toolkit (xkit) draws boxes, text and
pictures; x2d draws everything else: a chart, a gauge, a drawing, a game's board.

It is drawn by the processor into a picture, so it looks the same on every machine,
with a graphics card or without, and works in tools that have no window at all.

```
   your app
      |
     xkit        windows and widgets; CanvasWidget shows an x2d drawing
      |
     x2d         paths, strokes, fills, text, pictures
      |
   xrender       the rasteriser, fonts, picture decoders
```

Everything is in one header, `x2d/painter.h`, in namespace `fbx::x2d`. An app links
`libfbx-ui`, which has x2d in it.

## In an app: CanvasWidget

`CanvasWidget` (`xkit/canvas.h`) is a widget that calls you to draw. It is as wide as
its place in the layout and as tall as you say.

```cpp
#include "xkit/canvas.h"
using namespace fbx::xkit;

auto chart = std::make_shared<CanvasWidget>([&](Painter& p, float width, float height) {
    Path line;
    line.moveTo(0, height);
    for (size_t i = 0; i < values.size(); ++i)
        line.lineTo(width * i / (values.size() - 1), height * (1 - values[i]));
    p.stroke(line, Color{0, 0.38f, 0.87f, 1}, {.width = 2, .join = Join::Round});
});
chart->setHeight(120);
chart->setAccessibilityLabel(tr("Processor use over the last minute"));
```

- Units are the layout's: the painter is already scaled for the display, so a width of
  2 is two layout pixels on any screen.
- Call `chart->redraw()` when what it shows changes, or `redraw(x, y, w, h)` for a part
  of it: only that part is drawn again and sent to the screen. Your function may still
  draw everything; what falls outside the part is clipped away cheaply.
- `setOnPointer` tells you where the pointer is over it, for a tooltip or a crosshair.
- To a screen reader a canvas is one picture. Say what it shows with
  `setAccessibilityLabel`.
- `xkit/painter.h` has the same names in `fbx::xkit`, and the toolkit's `Color` (a
  theme's colours are of that type) is taken wherever a colour is wanted.

## Paths

A `Path` is lines, curves and arcs in the order you add them. `moveTo` starts a new
piece; `close()` joins a piece's end to its start.

```cpp
Path p;
p.moveTo(10, 10).lineTo(90, 10).quadTo(100, 10, 100, 20);       // a corner rounded by hand
p.cubicTo(100, 60, 60, 100, 10, 100).close();
p.arc(50, 50, 20, 0, 3.14159f);                                  // half a circle
p.rect(0, 0, 40, 30).roundedRect(50, 0, 40, 30, 6).circle(20, 60, 8).ellipse(70, 60, 16, 8);
```

Angles are radians, clockwise from the x axis as the screen has it (y grows downwards).

## Filling and stroking

```cpp
painter.fill(path, Color{0.1f, 0.4f, 0.9f});                    // one colour
painter.fill(path, brush, /*even_odd=*/true);                   // holes where pieces overlap
painter.stroke(path, Color{0, 0, 0}, {.width = 3, .cap = Cap::Round, .join = Join::Round});
painter.stroke(path, Color{0, 0, 0}, {.width = 1, .dashes = {6, 4}});   // 6 drawn, 4 not
```

A `Stroke` has a width, caps (`Butt`, `Round`, `Square`), joins (`Miter` with a
`miter_limit`, `Round`, `Bevel`), and dashes with an offset.

A `Brush` is what a shape is filled or stroked with:

```cpp
Brush::linear(0, 0, 0, 100, {{0, Color{1, 1, 1}}, {1, Color{0.8f, 0.9f, 1}}});   // along a line
Brush::radial(50, 50, 40, {{0, Color{1, 1, 0.6f}}, {1, Color{1, 0.5f, 0, 0}}});  // round a point
Brush::pattern(picture, 0, 0, 1);                                                // a picture, repeated
```

A colour is four numbers from 0 to 1: red, green, blue, and `a`, how much of it is
there. Any colour type with float `r`, `g`, `b`, `a` is taken where a `Color` is.

## Moving, turning, clipping, layers

```cpp
painter.save();                 // remembers the transform and the clip
painter.translate(100, 50);
painter.rotate(0.3f);
painter.scale(2, 2);
painter.clip(shape);            // only inside it from now on
painter.fill(...);
painter.restore();              // as it was at save()

painter.beginLayer(0.5f);       // what's drawn until endLayer is put down as one thing,
painter.fill(a, red);           // half see-through: where a and b overlap it is not
painter.fill(b, red);           // twice as strong
painter.endLayer();
```

## Text and pictures

```cpp
painter.drawText("42 %", x, baseline, textSize(TextRole::Body), Color{0, 0, 0});
const auto size = Painter::measureText("42 %", 14);      // width, ascent, descent
painter.drawImage(picture, x, y, w, h, /*opacity=*/1);   // an fbx::raster::Raster, stretched
```

Text is one line in the desktop's font, placed by the same transforms as everything
else. For paragraphs, labels and anything a screen reader should read, use the
toolkit's text widgets and lay the canvas beside them.

## Without the toolkit

A tool or a game makes its own canvas and reads the pixels back:

```cpp
#include "x2d/painter.h"
using namespace fbx::x2d;

fbx::raster::Canvas canvas(320, 200);
Painter p(canvas);
p.fill(Path().circle(160, 100, 80), Color{0.9f, 0.2f, 0.2f});
const fbx::raster::Raster out = canvas.readRect(0, 0, 320, 200);   // out.rgba: 4 bytes a pixel
```

Outside the FreeBSD-X build, link what `pkg-config fbx-ui` says.

## What it costs

The processor fills every pixel a shape covers, so the cost follows the area drawn, not
the number of shapes. A chart or a drawing redrawn when it changes is cheap; a canvas
the size of the window redrawn sixty times a second is not. Redraw the part that
changed. Drawing on the graphics card with the same API is on the roadmap (item 19).

## Where to look

- The header: `x2d/painter.h`. The widget: `xkit/canvas.h`.
- Examples in the system's own apps: Task Manager's charts, Image Viewer's pen
  (`apps/ImageViewer.xapp/src/edit.cc`).
- Tests that show what each call puts down: `sdk/x2d/tests/unit/painter_test.cc`.
