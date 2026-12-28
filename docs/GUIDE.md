# Drawing in 2D with x2d

x2d is the canvas of the FreeBSD-X SDK. The toolkit (xkit) draws boxes, text and
pictures; x2d draws everything else: a chart, a gauge, a drawing, a game's board.

It is drawn by the processor into a picture, so it looks the same on every machine,
with a graphics card or without, and works in tools that have no window at all. A large
canvas that changes every frame can be drawn by the graphics card instead, with the same
calls (see "On the graphics card").

```
   your app
      |
     xkit        windows and widgets; CanvasWidget shows an x2d drawing
      |
     x2d         paths, strokes, fills, text, pictures
      |
   xrender       the rasteriser, fonts, picture decoders
```

Drawing is in one header, `x2d/painter.h`, in namespace `fbx::x2d`. An app links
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
painter.drawImage(held, x, y, w, h);                     // a std::shared_ptr<const Raster>
painter.drawImage(sheet, {sx, sy, sw, sh}, {x, y, w, h});   // a part of one: a cell of a sprite sheet
```

A picture you draw again and again is best given as a `shared_ptr`: it is not copied,
and the graphics card keeps it from one frame to the next. Don't change it once it has
been drawn; make another.

Text is one line in the desktop's font, placed by the same transforms as everything
else. For paragraphs, labels and anything a screen reader should read, use the
toolkit's text widgets and lay the canvas beside them.

## On the graphics card

For a canvas the size of the window that changes every frame (a game's board, a big
chart that moves), the card can do the filling:

```cpp
chart->setOnCard(true);

return XApplication::Run(root, "/tmp/freebsdx.sock", false, false, [&](XBusClient&) {
    CanvasWidget::prepareCard();      // opens the device: before the sandbox closes
});
```

- Your drawing function is the same. Where there is no card (`prepareCard()` is false,
  `CanvasWidget::cardProblem()` says why), or the card fails, the processor draws as
  ever.
- The picture is the same but for the edges of shapes, which the card smooths in four
  steps where the processor works out exactly how much of a pixel is covered.
- Every redraw draws all of it: `redraw(x, y, w, h)` saves nothing here.
- Pictures and lines of text are kept on the card between frames.
- Heavy frames that follow one another (more than 11 ms each) are made while the card
  still draws the one before, and shown a frame later: what follows the pointer is then a
  sixtieth of a second behind it. Light frames are shown at once.

Without the toolkit the same is two classes. A `Drawing` (`x2d/drawing.h`) keeps what a
painter did; a `GpuRenderer` (`x2d/gpu.h`) makes it into pixels:

```cpp
#include "x2d/gpu.h"

auto gpu = GpuRenderer::create();                 // an error says why not
Drawing d(1280, 720);
{
    Painter p(d, scale);                          // the same Painter
    p.fill(shape, brush);
}
fbx::raster::Raster out;
if (!gpu || !(*gpu)->draw(d, out)) {              // no card: the processor, the same drawing
    fbx::raster::Canvas canvas(1280, 720);
    d.play(canvas);
    out = canvas.toRaster();
}
```

Give the renderer back before the program ends, not in a static object's destructor.
Link `x2d_gpu_dep`.

The two are both a `Renderer` (`x2d/renderer.h`), so a program can hold one and not mind
which it has:

```cpp
std::unique_ptr<Renderer> r = bestRenderer();     // the card, or else the processor
if (!r->draw(d, out)) show(r->problem());
```

- `CpuRenderer` is the processor's: always there, no Vulkan, and to the byte what a
  `Painter` puts on a canvas. It is in `x2d_dep`.
- `bestRenderer()` gives a `GpuRenderer` where there is a card and a `CpuRenderer`
  where there isn't. It never picks Vulkan worked out by the processor: our own drawing
  is as fast, and exact.
- `GpuRenderer::open` takes a picture of somebody else's on the same card (a window's)
  and `draw(drawing, surface)` fills it with no copy. `start(drawing, surface)` returns
  while the card still draws, so that the next frame can be made meanwhile; it, or
  `finish()`, waits for the one before. `CanvasWidget` does this for you.

`x2d_bench` tells how long a full-window canvas takes on a machine, with no desktop
running: by the processor, by the card read back, by the card into a shared picture, and
into two such by turns.
`x2d_bench --size 1920x1080 --frames 120`; `--software` for Vulkan on the processor.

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
changed, or have the card draw it ("On the graphics card"). The card's frame is still
handed to the desktop as a picture, so a canvas that seldom changes gains nothing there.

## Where to look

- The headers: `x2d/painter.h`, `x2d/drawing.h`, `x2d/renderer.h`, `x2d/gpu.h`. The
  widget: `xkit/canvas.h`.
- An app to start from, which builds against the installed SDK:
  `sdk/xkit/template-canvas`.
- Examples in the system's own apps: Task Manager's charts, Image Viewer's pen
  (`apps/ImageViewer.xapp/src/edit.cc`).
- Tests that show what each call puts down: `sdk/x2d/tests/unit/painter_test.cc`; and
  the card beside the processor: `sdk/x2d/tests/unit/gpu_test.cc`.
