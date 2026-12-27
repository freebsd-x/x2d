// The painter (x2d/painter.h): what each of its calls puts on a canvas.
#include "x2d/painter.h"
#include "x2d/renderer.h"

#include <cmath>

#include <gtest/gtest.h>

using namespace fbx::x2d;
using fbx::raster::Canvas;
using fbx::raster::Raster;

namespace {

struct Px {
    int r, g, b, a;
};
Px at(const Canvas& c, int x, int y) {
    const Raster r = c.toRaster();
    const uint8_t* p = &r.rgba[(static_cast<size_t>(y) * r.width + static_cast<size_t>(x)) * 4];
    return {p[0], p[1], p[2], p[3]};
}
constexpr Color red{1, 0, 0, 1}, blue{0, 0, 1, 1}, green{0, 1, 0, 1};

}  // namespace

// A filled rectangle, scaled by 2.
TEST(Painter, FillsARectangleAtTheDisplaysScale) {
    Canvas c(100, 100);
    Painter p(c, 2);
    p.fillRect(10, 10, 20, 20, red);
    EXPECT_TRUE(at(c, 30, 30).r == 255 && at(c, 30, 30).a == 255);
    EXPECT_TRUE(at(c, 10, 10).a == 0);
    EXPECT_TRUE(at(c, 59, 59).a == 255);
    EXPECT_TRUE(at(c, 62, 62).a == 0);
}

// A circle: inside, outside, and the hole of an even-odd ring.
TEST(Painter, EvenOddLeavesTheHole) {
    Canvas c(100, 100);
    Painter p(c);
    Path ring;
    ring.circle(50, 50, 40).circle(50, 50, 20);
    p.fill(ring, blue, true);
    EXPECT_TRUE(at(c, 50, 50).a == 0);
    EXPECT_TRUE(at(c, 50, 20).b == 255);
    EXPECT_TRUE(at(c, 2, 2).a == 0);
}

// A stroked line, and the same line dashed.
TEST(Painter, StrokesALineWholeAndDashed) {
    Canvas c(100, 40);
    Painter p(c);
    Path l;
    l.moveTo(5, 10).lineTo(95, 10);
    p.stroke(l, red, {.width = 4});
    EXPECT_TRUE(at(c, 50, 10).r == 255);
    EXPECT_TRUE(at(c, 50, 14).a == 0);
    Path d;
    d.moveTo(0, 30).lineTo(100, 30);
    p.stroke(d, green, {.width = 4, .dashes = {10, 10}});
    EXPECT_TRUE(at(c, 5, 30).g == 255);
    EXPECT_TRUE(at(c, 15, 30).a == 0);
    EXPECT_TRUE(at(c, 25, 30).g == 255);
    EXPECT_TRUE(at(c, 35, 30).a == 0);
    Canvas c2(100, 40);
    Painter p2(c2);
    p2.stroke(d, green, {.width = 4, .dashes = {10, 10}, .dash_offset = 10});
    EXPECT_TRUE(at(c2, 5, 30).a == 0);
    EXPECT_TRUE(at(c2, 15, 30).g == 255);
}

// Dashes by themselves.
TEST(Painter, DashesCutALine) {
    std::vector<fbx::raster::Point> line{{0, 0}, {10, 0}, {10, 10}};
    auto d = dashed(line, false, {4, 2}, 0);   // 0-4, 6-10, 12-16, 18-20
    EXPECT_TRUE(d.size() == 4);
    EXPECT_TRUE(d[1].size() == 2 && std::fabs(d[1][0].x - 6) < 1e-4 && std::fabs(d[1][1].x - 10) < 1e-4);
    EXPECT_TRUE(d[2].front().y > 1.9f && d[2].front().y < 2.1f);
    EXPECT_TRUE(dashed(line, false, {}, 0).size() == 1);
    EXPECT_TRUE(dashed(line, false, {0, 0}, 0).size() == 1);
    EXPECT_TRUE(dashed(line, false, {3}, 0).size() == 4);   // 0-3, 6-9, 12-15, 18-20
    auto closed = dashed({{0, 0}, {10, 0}, {10, 10}, {0, 10}}, true, {5, 5}, 0);
    EXPECT_TRUE(closed.size() == 4);
}

// Turned a quarter: a rectangle along x lies along y.
TEST(Painter, TurnsAndPutsBack) {
    Canvas c(100, 100);
    Painter p(c);
    p.translate(50, 50);
    p.rotate(3.14159265f / 2);
    p.fillRect(0, -5, 40, 10, red);
    EXPECT_TRUE(at(c, 50, 80).r == 255);
    EXPECT_TRUE(at(c, 80, 50).a == 0);
    p.save();
    p.scale(2, 2);
    p.restore();
    p.fillRect(-40, -5, 30, 10, blue);
    EXPECT_TRUE(at(c, 50, 20).b == 255);
}

// A clip, then put back.
TEST(Painter, ClipsToAShapeAndToTwo) {
    Canvas c(100, 100);
    Painter p(c);
    p.save();
    p.clip(Path().circle(50, 50, 20));
    p.fillRect(0, 0, 100, 100, red);
    p.restore();
    EXPECT_TRUE(at(c, 50, 50).r == 255);
    EXPECT_TRUE(at(c, 5, 5).a == 0);
    EXPECT_TRUE(at(c, 50, 25).a == 0 || at(c, 50, 25).a < 255);
    p.fillRect(0, 0, 10, 10, blue);
    EXPECT_TRUE(at(c, 5, 5).b == 255);
    // two clips: only where both are
    Canvas c2(100, 100);
    Painter p2(c2);
    p2.clipRect(0, 0, 50, 100);
    p2.clipRect(0, 0, 100, 50);
    p2.fillRect(0, 0, 100, 100, green);
    EXPECT_TRUE(at(c2, 25, 25).g == 255);
    EXPECT_TRUE(at(c2, 75, 25).a == 0);
    EXPECT_TRUE(at(c2, 25, 75).a == 0);
}

// A layer half see-through: two overlapping shapes in it don't show through each other.
TEST(Painter, ALayerFadesAsOne) {
    Canvas c(100, 100);
    Painter p(c);
    p.beginLayer(0.5f);
    p.fillRect(10, 10, 50, 50, red);
    p.fillRect(30, 30, 50, 50, red);
    p.endLayer();
    const Px once = at(c, 15, 15), twice = at(c, 45, 45);
    EXPECT_TRUE(once.a > 120 && once.a < 135);
    EXPECT_TRUE(twice.a == once.a);
}

// Gradients: red at one end, blue at the other; and from the middle outwards.
TEST(Painter, GradientsAlongALineAndRoundAPoint) {
    Canvas c(100, 20);
    Painter p(c);
    p.fillRect(0, 0, 100, 20, Brush::linear(0, 0, 100, 0, {{0, red}, {1, blue}}));
    EXPECT_TRUE(at(c, 2, 10).r > 240 && at(c, 2, 10).b < 15);
    EXPECT_TRUE(at(c, 97, 10).b > 240);
    EXPECT_TRUE(std::abs(at(c, 50, 10).r - at(c, 50, 10).b) < 12);
    Canvas c2(100, 100);
    Painter p2(c2);
    p2.fillRect(0, 0, 100, 100, Brush::radial(50, 50, 50, {{0, red}, {1, blue}}));
    EXPECT_TRUE(at(c2, 50, 50).r > 240);
    EXPECT_TRUE(at(c2, 50, 2).b > 230);
    // under a transform the gradient moves with the shape
    Canvas c3(200, 20);
    Painter p3(c3, 2);
    p3.fillRect(0, 0, 100, 10, Brush::linear(0, 0, 100, 0, {{0, red}, {1, blue}}));
    EXPECT_TRUE(at(c3, 195, 10).b > 240);
    EXPECT_TRUE(std::abs(at(c3, 100, 10).r - at(c3, 100, 10).b) < 12);
}

// A pattern: a 2x2 checker, each of its pixels 10 units.
TEST(Painter, APictureAsAPattern) {
    auto pic = std::make_shared<Raster>();
    pic->width = pic->height = 2;
    pic->rgba = {255, 0, 0, 255, 0, 0, 255, 255, 0, 0, 255, 255, 255, 0, 0, 255};
    Canvas c(80, 80);
    Painter p(c);
    p.fill(Path().circle(40, 40, 38), Brush::pattern(pic, 0, 0, 10));
    EXPECT_TRUE(at(c, 25, 25).r > 200);
    EXPECT_TRUE(at(c, 35, 25).b > 200);
    EXPECT_TRUE(at(c, 45, 45).r > 200);
    EXPECT_TRUE(at(c, 1, 1).a == 0);
}

// A picture, stretched, and through a clip.
TEST(Painter, APictureStretchedThroughAClip) {
    Raster pic;
    pic.width = pic.height = 1;
    pic.rgba = {0, 255, 0, 255};
    Canvas c(50, 50);
    Painter p(c);
    p.clipRect(0, 0, 25, 50);
    p.drawImage(pic, 10, 10, 30, 30);
    EXPECT_TRUE(at(c, 20, 20).g == 255);
    EXPECT_TRUE(at(c, 35, 20).a == 0);
}

// A part of a picture: that cell alone, stretched, and nothing of the cells beside it.
TEST(Painter, APartOfAPicture) {
    // A sheet of four cells, 8 by 8 each: red, green over blue, white.
    auto sheet = std::make_shared<Raster>();
    sheet->width = 16, sheet->height = 16;
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            const int cell = (y / 8) * 2 + x / 8;
            const uint8_t px[4] = {static_cast<uint8_t>(cell == 0 || cell == 3 ? 255 : 0), static_cast<uint8_t>(cell == 1 || cell == 3 ? 255 : 0),
                                   static_cast<uint8_t>(cell >= 2 ? 255 : 0), 255};
            sheet->rgba.insert(sheet->rgba.end(), px, px + 4);
        }
    Canvas c(100, 50);
    Painter p(c);
    p.drawImage(sheet, {8, 0, 8, 8}, {10, 5, 40, 40});    // the green cell, five times its size
    p.drawImage(sheet, {0, 8, 8, 8}, {60, 5, 8, 8}, 0.5f);   // the blue one, as it is, half there
    for (int x : {10, 11, 30, 48, 49})
        for (int y : {5, 6, 25, 43, 44}) {
            EXPECT_EQ(at(c, x, y).g, 255) << x << "," << y;
            EXPECT_EQ(at(c, x, y).r, 0) << "the red cell beside it, at " << x << "," << y;
            EXPECT_EQ(at(c, x, y).b, 0) << "the white cell under it, at " << x << "," << y;
        }
    EXPECT_EQ(at(c, 9, 25).a, 0);
    EXPECT_EQ(at(c, 50, 25).a, 0);
    EXPECT_NEAR(at(c, 63, 9).a, 128, 2);
    EXPECT_EQ(at(c, 68, 9).a, 0);

    // Past the picture's edge: what there is of it. Nothing at all: nothing.
    Canvas d(40, 40);
    Painter q(d);
    q.drawImage(sheet, {12, 12, 100, 100}, {0, 0, 20, 20});   // (4 by 4 of the white cell)
    EXPECT_EQ(at(d, 10, 10).r, 255);
    EXPECT_EQ(at(d, 10, 10).g, 255);
    q.drawImage(sheet, {40, 40, 8, 8}, {20, 20, 10, 10});
    q.drawImage(sheet, {0, 0, 0, 8}, {20, 20, 10, 10});
    q.drawImage(nullptr, {0, 0, 8, 8}, {20, 20, 10, 10});
    EXPECT_EQ(at(d, 25, 25).a, 0);
}

// Curves and arcs end where they say; a rounded rectangle's corner is cut.
TEST(Painter, CurvesArcsAndRoundedCorners) {
    Path q;
    q.moveTo(0, 0).quadTo(50, 100, 100, 0).cubicTo(120, 0, 120, 50, 100, 50);
    auto f = q.flattened(1);
    EXPECT_TRUE(f.size() == 1 && !f[0].closed);
    EXPECT_TRUE(std::fabs(f[0].points.back().x - 100) < 1e-3 && std::fabs(f[0].points.back().y - 50) < 1e-3);
    Path a;
    a.arc(50, 50, 10, 0, 3.14159265f);
    auto fa = a.flattened(1);
    EXPECT_TRUE(std::fabs(fa[0].points.front().x - 60) < 1e-3);
    EXPECT_TRUE(std::fabs(fa[0].points.back().x - 40) < 1e-2);
    EXPECT_TRUE(fa[0].points[fa[0].points.size() / 2].y > 59);
    Canvas c(60, 60);
    Painter p(c);
    p.fill(Path().roundedRect(5, 5, 50, 50, 15), red);
    EXPECT_TRUE(at(c, 6, 6).a == 0);
    EXPECT_TRUE(at(c, 30, 6).r == 255);
    EXPECT_TRUE(at(c, 12, 12).a == 255);
}

// ── a Drawing: what was drawn, kept ──

namespace {
// Something of everything a Painter does.
void everything(Painter& p) {
    p.fillRect(0, 0, 200, 150, Color{0.95f, 0.95f, 0.9f, 1});
    p.save();
    p.translate(100, 75);
    p.rotate(0.4f);
    p.fill(Path().roundedRect(-60, -30, 120, 60, 12), Brush::linear(-60, 0, 60, 0, {{0, red}, {1, blue}}));
    p.stroke(Path().circle(0, 0, 40), green, {.width = 5, .dashes = {9, 4}});
    p.restore();
    p.save();
    p.clip(Path().circle(50, 50, 35));
    p.save();
    p.clipRect(30, 0, 100, 60);
    p.fillRect(0, 0, 200, 150, Brush::radial(50, 50, 35, {{0, Color{1, 1, 0, 1}}, {1, Color{1, 0, 0, 0.2f}}}));
    p.restore();
    p.stroke(Path().moveTo(0, 80).lineTo(100, 60), blue, {.width = 6, .cap = Cap::Round});
    p.restore();
    p.beginLayer(0.5f);
    p.fill(Path().rect(120, 90, 50, 40).rect(130, 100, 30, 20), red, true);
    p.fillRect(150, 80, 40, 40, red);
    p.endLayer();
    auto tile = std::make_shared<Raster>();
    tile->width = tile->height = 2;
    tile->rgba = {255, 0, 0, 255, 0, 0, 255, 255, 0, 0, 255, 255, 255, 0, 0, 255};
    p.fill(Path().circle(160, 40, 25), Brush::pattern(tile, 0, 0, 4));
    p.drawImage(*tile, 5, 110, 30, 30, 0.8f);
    p.drawText("x2d", 60, 140, 16, Color{0, 0, 0, 1});
}
}  // namespace

TEST(Drawing, PlaysBackJustAsItWasDrawn) {
    Canvas straight(200, 150);
    {
        Painter p(straight, 1);
        everything(p);
    }
    Drawing kept(200, 150);
    {
        Painter p(kept, 1);
        everything(p);
    }
    EXPECT_GT(kept.ops().size(), 10u);
    Canvas played(200, 150);
    kept.play(played);
    EXPECT_EQ(straight.toRaster().rgba, played.toRaster().rgba);
    // And again, over what's there; and at a display's scale.
    Canvas s2(300, 225), p2(300, 225);
    Drawing k2(300, 225);
    for (int twice = 0; twice < 2; ++twice) {
        Painter a(s2, 1.5f);
        everything(a);
        k2.clear();
        Painter b(k2, 1.5f);
        everything(b);
        b.clipRect(0, 0, 10, 10);   // left clipped: undone as the painter goes
        (void)b;
    }
    // (the second painter above is still alive in the loop's body: play after it's gone)
    k2.play(p2);
    k2.play(p2);
    EXPECT_EQ(s2.toRaster().rgba, p2.toRaster().rgba);
}

// The processor's renderer: the same pixels as a Painter on a canvas, and it says why not.
TEST(CpuRenderer, DrawsWhatThePainterDraws) {
    Canvas straight(200, 150);
    {
        Painter p(straight, 1);
        everything(p);
    }
    Drawing kept(200, 150);
    {
        Painter p(kept, 1);
        everything(p);
    }
    CpuRenderer cpu;
    Renderer& r = cpu;
    EXPECT_TRUE(r.onCpu());
    fbx::raster::Raster out;
    ASSERT_TRUE(r.draw(kept, out)) << r.problem();
    EXPECT_TRUE(r.problem().empty());
    EXPECT_EQ(out.width, 200u);
    EXPECT_EQ(out.height, 150u);
    EXPECT_EQ(out.rgba, straight.toRaster().rgba);

    const fbx::raster::Raster before = out;
    EXPECT_FALSE(r.draw(Drawing(0, 10), out));
    EXPECT_FALSE(r.problem().empty());
    EXPECT_EQ(out.rgba, before.rgba) << "what couldn't be drawn leaves the picture alone";
    ASSERT_TRUE(r.draw(Drawing(4, 4), out));          // nothing drawn: nothing there
    EXPECT_EQ(out.rgba, std::vector<uint8_t>(64, 0));
}

TEST(Drawing, ClipsEndWhereTheyWereRestored) {
    Drawing d(40, 40);
    {
        Painter p(d);
        p.save();
        p.clipRect(0, 0, 20, 40);
        p.clipRect(0, 0, 40, 20);
        p.fillRect(0, 0, 40, 40, red);
        p.restore();
        p.restore();   // (one too many: nothing)
        p.fillRect(30, 30, 5, 5, blue);
        p.clipRect(0, 0, 1, 1);
        p.beginLayer(1);   // left open
    }
    using K = Drawing::Op::Kind;
    std::vector<K> kinds;
    for (const auto& op : d.ops()) kinds.push_back(op.kind);
    EXPECT_EQ(kinds, (std::vector<K>{K::Clip, K::Clip, K::Fill, K::Unclip, K::Fill, K::Clip, K::BeginLayer, K::EndLayer, K::Unclip}));
    EXPECT_EQ(d.ops()[3].count, 2u);
    Canvas c(40, 40);
    d.play(c);
    EXPECT_EQ(at(c, 10, 10).r, 255);
    EXPECT_EQ(at(c, 30, 10).a, 0);
    EXPECT_EQ(at(c, 32, 32).b, 255);
    Canvas after(40, 40);   // nothing of the first play's clip is left for the next
    d.play(after);
    EXPECT_EQ(c.toRaster().rgba, after.toRaster().rgba);
}
