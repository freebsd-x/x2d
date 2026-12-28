// The graphics card's drawing (x2d/gpu.h) beside the processor's: the same picture, but for
// the edges of shapes, which the card smooths in fewer steps.
#include "x2d/gpu.h"
#include "x2d/painter.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>

#include <vulkan/vulkan.h>
#include <unistd.h>
#include <fcntl.h>
#include <vector>
#include <string>
#include <cstring>
#include <algorithm>
#include <gtest/gtest.h>

#include "shared_window.h"

using namespace fbx::x2d;
using fbx::raster::Canvas;
using fbx::raster::Raster;
using fbx::x2d::bench::Window;

namespace {

constexpr Color red{1, 0, 0, 1}, blue{0, 0, 1, 1}, green{0, 1, 0, 1};

// One for all the tests; given back before the program ends (not as it ends: the processor's
// Vulkan has taken itself apart by then).
std::unique_ptr<GpuRenderer> g_gpu;
GpuRenderer* gpu() {
    static bool tried = false;
    if (!tried) {
        tried = true;
        auto made = GpuRenderer::create({.software = std::getenv("X2D_TEST_CARD") == nullptr});
        if (made) g_gpu = std::move(*made);
        else std::printf("no Vulkan here: %s\n", made.error().c_str());
    }
    return g_gpu.get();
}
struct GiveBack : testing::Environment {
    void TearDown() override { g_gpu.reset(); }
};
const testing::Environment* const g_give_back = testing::AddGlobalTestEnvironment(new GiveBack);

struct Both {
    Raster cpu, card;
    bool drawn = false;
    std::string problem;
};
Both both(uint32_t w, uint32_t h, const std::function<void(Painter&)>& draw, float scale = 1) {
    Both b;
    Drawing d(w, h);
    {
        Painter p(d, scale);
        draw(p);
    }
    Canvas c(w, h);
    d.play(c);
    b.cpu = c.toRaster();
    b.drawn = gpu()->draw(d, b.card);
    b.problem = gpu()->problem();
    return b;
}
const uint8_t* at(const Raster& r, int x, int y) { return &r.rgba[(static_cast<size_t>(y) * r.width + static_cast<size_t>(x)) * 4]; }
// How far apart two pixels are, as they'd look on white: a pixel that's hardly there may
// have any colour.
int apart(const uint8_t* a, const uint8_t* b) {
    int most = std::abs(a[3] - b[3]);
    for (int c = 0; c < 3; ++c) most = std::max(most, std::abs(a[c] * a[3] - b[c] * b[3]) / 255);
    return most;
}
struct Likeness {
    int most = 0;          // the pixel furthest apart
    double far = 0;        // the part of all pixels more than `much` apart
    double mean = 0;
};
Likeness compare(const Raster& a, const Raster& b, int much = 40) {
    Likeness l;
    if (a.width != b.width || a.height != b.height || a.rgba.size() != b.rgba.size()) return {255, 1, 255};
    const size_t n = static_cast<size_t>(a.width) * a.height;
    size_t far = 0, sum = 0;
    for (size_t i = 0; i < n; ++i) {
        const int d = apart(&a.rgba[i * 4], &b.rgba[i * 4]);
        l.most = std::max(l.most, d);
        far += d > much;
        sum += static_cast<size_t>(d);
    }
    l.far = static_cast<double>(far) / static_cast<double>(n);
    l.mean = static_cast<double>(sum) / static_cast<double>(n);
    return l;
}
void save(const Raster& r, const char* name) {
    const char* dir = std::getenv("X2D_TEST_PICTURES");
    if (!dir) return;
    const std::string path = std::string(dir) + "/" + name + ".ppm";
    if (FILE* f = std::fopen(path.c_str(), "wb")) {
        std::fprintf(f, "P6\n%u %u\n255\n", r.width, r.height);
        for (size_t i = 0; i < r.rgba.size(); i += 4) {   // on white
            uint8_t px[3];
            for (int c = 0; c < 3; ++c) px[c] = static_cast<uint8_t>((r.rgba[i + c] * r.rgba[i + 3] + 255 * (255 - r.rgba[i + 3])) / 255);
            std::fwrite(px, 1, 3, f);
        }
        std::fclose(f);
    }
}

#define NEEDS_VULKAN() \
    if (!gpu()) GTEST_SKIP() << "no Vulkan here"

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
    p.fill(Path().circle(160, 40, 25), Brush::pattern(tile, 0, 0, 8));
    p.drawImage(*tile, 5, 110, 30, 30, 0.8f);
    p.drawText("x2d", 60, 140, 16, Color{0, 0, 0, 1});
}

}  // namespace

TEST(Gpu, APlainFillIsTheSameToTheByte) {
    NEEDS_VULKAN();
    const Both b = both(64, 48, [](Painter& p) {
        p.fillRect(0, 0, 64, 48, Color{0.2f, 0.4f, 0.6f, 1});
        p.fillRect(8, 8, 16, 16, red);                       // on whole pixels: no edge to smooth
        p.fillRect(32, 8, 16, 16, Color{0, 1, 0, 0.5f});
    });
    ASSERT_TRUE(b.drawn) << b.problem;
    const Likeness l = compare(b.cpu, b.card);
    EXPECT_LE(l.most, 1) << "rounding, at most";
    EXPECT_EQ(at(b.card, 16, 16)[0], 255);
    EXPECT_EQ(at(b.card, 60, 40)[2], 153);
}

TEST(Gpu, NothingDrawnIsNothing) {
    NEEDS_VULKAN();
    const Both b = both(20, 10, [](Painter&) {});
    ASSERT_TRUE(b.drawn) << b.problem;
    EXPECT_EQ(b.card.width, 20u);
    EXPECT_EQ(b.card.height, 10u);
    EXPECT_EQ(b.card.rgba, std::vector<uint8_t>(800, 0));
}

TEST(Gpu, EvenOddLeavesTheHoleAndNonZeroFillsIt) {
    NEEDS_VULKAN();
    const auto rings = Path().rect(10, 10, 60, 60).rect(25, 25, 30, 30);
    const Both hole = both(80, 80, [&](Painter& p) { p.fill(rings, red, true); });
    const Both whole = both(80, 80, [&](Painter& p) { p.fill(rings, red); });
    ASSERT_TRUE(hole.drawn && whole.drawn);
    EXPECT_EQ(at(hole.card, 40, 40)[3], 0);
    EXPECT_EQ(at(hole.card, 15, 15)[3], 255);
    EXPECT_EQ(at(whole.card, 40, 40)[3], 255);
    EXPECT_LE(compare(hole.cpu, hole.card).most, 1);
    // Round the other way inside: a hole by the count too.
    const auto wound = Path().rect(10, 10, 60, 60).moveTo(25, 25).lineTo(25, 55).lineTo(55, 55).lineTo(55, 25).close();
    const Both counted = both(80, 80, [&](Painter& p) { p.fill(wound, red); });
    EXPECT_EQ(at(counted.card, 40, 40)[3], at(counted.cpu, 40, 40)[3]);
    EXPECT_LE(compare(counted.cpu, counted.card).most, 1);
}

TEST(Gpu, ClipsToAShapeToTwoAndBackAgain) {
    NEEDS_VULKAN();
    const Both b = both(100, 100, [](Painter& p) {
        p.save();
        p.clipRect(0, 0, 50, 100);
        p.save();
        p.clipRect(0, 0, 100, 50);
        p.fillRect(0, 0, 100, 100, green);      // the top left quarter
        p.restore();
        p.fillRect(0, 60, 100, 10, blue);       // the left half of a bar
        p.restore();
        p.fillRect(80, 80, 10, 10, red);        // anywhere again
        p.clip(Path());                          // nothing: nothing more is drawn
        p.fillRect(0, 0, 100, 100, red);
    });
    ASSERT_TRUE(b.drawn) << b.problem;
    EXPECT_EQ(at(b.card, 25, 25)[1], 255);
    EXPECT_EQ(at(b.card, 75, 25)[3], 0);
    EXPECT_EQ(at(b.card, 25, 55)[3], 0);
    EXPECT_EQ(at(b.card, 25, 65)[2], 255);
    EXPECT_EQ(at(b.card, 75, 65)[3], 0);
    EXPECT_EQ(at(b.card, 85, 85)[0], 255);
    EXPECT_LE(compare(b.cpu, b.card).most, 1);
}

TEST(Gpu, ALayerFadesAsOne) {
    NEEDS_VULKAN();
    const Both b = both(100, 100, [](Painter& p) {
        p.fillRect(0, 0, 100, 100, Color{1, 1, 1, 1});
        p.beginLayer(0.5f);
        p.fillRect(10, 10, 50, 50, red);
        p.fillRect(30, 30, 50, 50, red);
        p.beginLayer(0.5f);                     // one in another
        p.fillRect(0, 80, 100, 10, blue);
        p.endLayer();
        p.endLayer();
    });
    ASSERT_TRUE(b.drawn) << b.problem;
    EXPECT_EQ(at(b.card, 15, 15)[1], at(b.card, 45, 45)[1]) << "not twice as strong where they overlap";
    EXPECT_NEAR(at(b.card, 15, 15)[1], 128, 2);
    EXPECT_NEAR(at(b.card, 50, 85)[0], 191, 2) << "a quarter there";
    EXPECT_LE(compare(b.cpu, b.card).most, 2);
}

// A layer is drawn only where its clip lets it show. What comes of it is the same.
TEST(Gpu, ALayerInAClipIsDrawnOnlyThere) {
    NEEDS_VULKAN();
    const Both b = both(200, 160, [](Painter& p) {
        p.fillRect(0, 0, 200, 160, Color{1, 1, 1, 1});
        p.fillRect(5, 5, 30, 30, blue);
        p.save();
        p.clip(Path().roundedRect(40, 30, 120, 90, 16));
        p.beginLayer(0.75f);
        p.fillRect(0, 0, 200, 160, red);            // far beyond the clip
        p.fill(Path().circle(100, 75, 30), green);
        p.save();
        p.clip(Path().rect(60, 40, 50, 100));       // a clip of the layer's own, made and taken away
        p.fillRect(0, 0, 200, 160, blue);
        p.restore();
        p.beginLayer(0.5f);                         // one in another, in a narrower clip yet
        p.fillRect(120, 0, 80, 160, Color{0, 0, 0, 1});
        p.endLayer();
        p.fill(Path().circle(150, 110, 20), green); // the first clip holds again
        p.endLayer();
        p.restore();
        p.fill(Path().circle(170, 20, 15), green);  // nothing clips any more
        p.fillRect(0, 140, 200, 20, blue);
    });
    ASSERT_TRUE(b.drawn) << b.problem;
    save(b.card, "layer-in-clip");
    EXPECT_EQ(at(b.card, 20, 80)[1], 255) << "white outside the clip";
    EXPECT_NEAR(at(b.card, 50, 100)[1], 64, 2) << "red, three quarters, where only the layer is";
    EXPECT_EQ(at(b.card, 100, 150)[2], 255) << "drawn after it, below it";
    EXPECT_EQ(at(b.card, 170, 20)[1], 255);
    EXPECT_LE(compare(b.cpu, b.card).most, 64) << "smoothed edges differ a little, as without a layer";
    EXPECT_LT(compare(b.cpu, b.card).far, 0.001);
    EXPECT_LT(compare(b.cpu, b.card).mean, 0.5);
}

// Clips taken away in a layer that were there before it, and a layer nothing of which can show.
TEST(Gpu, LayersAndClipsThatDontPair) {
    NEEDS_VULKAN();
    const Both b = both(120, 120, [](Painter& p) {
        p.fillRect(0, 0, 120, 120, Color{1, 1, 1, 1});
        p.save();
        p.clip(Path().rect(10, 10, 50, 50));
        p.beginLayer(0.5f);
        p.fillRect(0, 0, 120, 120, red);
        p.restore();                                // the clip goes while the layer is open
        p.endLayer();
        p.fillRect(70, 70, 40, 40, blue);           // and nothing clips this
        p.save();
        p.clip(Path().rect(200, 200, 10, 10));      // outside the picture
        p.beginLayer(0.5f);
        p.fillRect(0, 0, 120, 120, green);
        p.endLayer();
        p.restore();
        p.fillRect(0, 100, 30, 20, green);
    });
    ASSERT_TRUE(b.drawn) << b.problem;
    EXPECT_EQ(at(b.card, 90, 90)[2], 255);
    EXPECT_EQ(at(b.card, 90, 90)[0], 0);
    EXPECT_EQ(at(b.card, 10, 110)[1], 255);
    EXPECT_NEAR(at(b.card, 30, 30)[1], 128, 2);
    EXPECT_EQ(at(b.card, 90, 30)[1], 255) << "the layer was begun in the clip: it shows only there";
}

// Shapes that bulge nowhere inwards are coloured at once, the others counted first: what
// comes of it is the same, see-through ones are no stronger where their triangles meet, and
// a star that crosses itself isn't taken for one of the first.
TEST(Gpu, PlainShapesAndTheOthersLookTheSame) {
    NEEDS_VULKAN();
    const Color half{1, 0, 0, 0.5f};
    const Both b = both(240, 160, [&](Painter& p) {
        p.fillRect(0, 0, 240, 160, Color{1, 1, 1, 1});
        p.fill(Path().circle(40, 40, 30), half);                     // plain
        p.fill(Path().roundedRect(80, 10, 70, 60, 14), half);        // plain
        p.fill(Path().moveTo(170, 10).lineTo(230, 10).lineTo(230, 70).lineTo(200, 40).lineTo(170, 70).close(), half);   // a notch: not plain
        // A five-pointed star drawn in one stroke: every corner turns one way, yet it crosses
        // itself. By even-odd its middle is a hole.
        Path star;
        for (int i = 0; i < 5; ++i) {
            const float a = static_cast<float>(i) * 4.0f * 3.14159265f / 5.0f - 1.5707963f;
            const float x = 60 + 45 * std::cos(a), y = 115 + 45 * std::sin(a);
            i ? star.lineTo(x, y) : star.moveTo(x, y);
        }
        p.fill(star.close(), blue, true);
        p.save();
        p.clip(Path().circle(170, 115, 35));
        p.fillRect(120, 80, 100, 70, Brush::linear(120, 0, 220, 0, {{0, red}, {1, blue}}));   // plain, in a clip
        p.restore();
        p.fillRect(-50, 150, 400, 40, green);                        // partly outside
        p.fillRect(300, 300, 10, 10, green);                         // all outside
    });
    ASSERT_TRUE(b.drawn) << b.problem;
    save(b.card, "plain-shapes");
    EXPECT_NEAR(at(b.card, 40, 40)[1], 128, 2) << "half red on white, once";
    EXPECT_NEAR(at(b.card, 30, 50)[1], 128, 2);
    EXPECT_NEAR(at(b.card, 115, 40)[1], 128, 2);
    EXPECT_NEAR(at(b.card, 180, 30)[1], 128, 2);
    EXPECT_EQ(at(b.card, 200, 60)[1], 255) << "the notch is not filled";
    EXPECT_EQ(at(b.card, 60, 115)[0], 255) << "the star's middle is a hole";
    EXPECT_EQ(at(b.card, 60, 82)[0], 0) << "and its points are blue";
    EXPECT_EQ(at(b.card, 125, 85)[1], 255) << "outside the clip";
    EXPECT_EQ(at(b.card, 120, 155)[1], 255);
    EXPECT_EQ(at(b.card, 120, 155)[0], 0);
    // (Many edges in a small picture: they are smoothed a little differently, as they were
    // when every shape was counted first; the numbers are the same as then.)
    const Likeness l = compare(b.cpu, b.card);
    EXPECT_LT(l.far, 0.004);
    EXPECT_LT(l.mean, 1.0);
}

TEST(Gpu, GradientsAlongALineAndRoundAPoint) {
    NEEDS_VULKAN();
    const Both b = both(200, 100, [](Painter& p) {
        p.fillRect(0, 0, 100, 100, Brush::linear(0, 0, 100, 0, {{0, red}, {0.5f, green}, {1, blue}}));
        p.fillRect(100, 0, 100, 100, Brush::radial(150, 50, 50, {{0, Color{1, 1, 1, 1}}, {1, Color{0, 0, 0, 0}}}));
    });
    ASSERT_TRUE(b.drawn) << b.problem;
    EXPECT_GT(at(b.card, 2, 50)[0], 240);
    EXPECT_GT(at(b.card, 50, 50)[1], 240);
    EXPECT_GT(at(b.card, 97, 50)[2], 240);
    EXPECT_GT(at(b.card, 150, 50)[3], 245);
    EXPECT_EQ(at(b.card, 102, 2)[3], 0) << "past its edge: its last colour, none";
    const Likeness l = compare(b.cpu, b.card);
    EXPECT_LE(l.most, 4) << "a ramp of 256 colours, not worked out pixel by pixel";
}

// A part of a picture, by the card as by the processor: one cell of a sheet, stretched and
// turned, with nothing of the cells beside it at its edges.
TEST(Gpu, APartOfAPicture) {
    NEEDS_VULKAN();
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
    const Both b = both(160, 80, [&](Painter& p) {
        p.drawImage(sheet, {8, 0, 8, 8}, {10, 10, 60, 60});
        p.drawImage(sheet, {0, 8, 8, 8}, {80, 4, 8, 8}, 0.5f);
        p.translate(120, 40);
        p.rotate(0.5f);
        p.drawImage(sheet, {8, 8, 8, 8}, {-15, -15, 30, 30});
    });
    ASSERT_TRUE(b.drawn) << b.problem;
    for (int x : {11, 40, 68})
        for (int y : {11, 40, 68}) {
            EXPECT_GT(at(b.card, x, y)[1], 250) << x << "," << y;
            EXPECT_LT(at(b.card, x, y)[0], 5) << "the red cell beside it, at " << x << "," << y;
            EXPECT_LT(at(b.card, x, y)[2], 5) << "the white cell under it, at " << x << "," << y;
        }
    EXPECT_EQ(at(b.card, 5, 40)[3], 0);
    EXPECT_EQ(at(b.card, 74, 40)[3], 0);
    EXPECT_NEAR(at(b.card, 84, 8)[3], 128, 2);
    EXPECT_GT(at(b.card, 120, 40)[0], 250);
    const Likeness l = compare(b.cpu, b.card);
    EXPECT_LT(l.far, 0.02) << "most " << l.most;
}

TEST(Gpu, PicturesStretchedTurnedTintedAndRepeated) {
    NEEDS_VULKAN();
    auto pic = std::make_shared<Raster>();
    pic->width = 4, pic->height = 4;
    for (int i = 0; i < 16; ++i) {
        const bool on = (i % 4 < 2) != (i / 4 < 2);
        const uint8_t px[4] = {static_cast<uint8_t>(on ? 255 : 0), 0, static_cast<uint8_t>(on ? 0 : 255), 255};
        pic->rgba.insert(pic->rgba.end(), px, px + 4);
    }
    const Both b = both(160, 80, [&](Painter& p) {
        p.drawImage(*pic, 0, 0, 80, 80);
        p.fill(Path().rect(80, 0, 80, 80), Brush::pattern(pic, 80, 0, 5));
    });
    ASSERT_TRUE(b.drawn) << b.problem;
    EXPECT_GT(at(b.card, 60, 10)[0], 250);
    EXPECT_GT(at(b.card, 10, 10)[2], 250);
    EXPECT_GT(at(b.card, 95, 5)[0], 250) << "the pattern's second square";
    EXPECT_GT(at(b.card, 85, 5)[2], 250);
    EXPECT_GT(at(b.card, 105, 5)[2], 250) << "and round again";
    const Likeness l = compare(b.cpu, b.card);
    EXPECT_LT(l.far, 0.02) << "most " << l.most;
    EXPECT_LT(l.mean, 3);
}

// A picture shown frame after frame goes to the card once; a new one goes; one nobody
// holds any more is forgotten (and another at its address isn't taken for it).
TEST(Gpu, APictureIsSentOnceAndKept) {
    NEEDS_VULKAN();
    const auto picture = [](uint8_t r, uint8_t g) {
        auto pic = std::make_shared<Raster>();
        pic->width = 8, pic->height = 8;
        for (int i = 0; i < 64; ++i) {
            const uint8_t px[4] = {r, g, 0, 255};
            pic->rgba.insert(pic->rgba.end(), px, px + 4);
        }
        return std::shared_ptr<const Raster>(std::move(pic));
    };
    const auto frame = [&](const std::vector<std::shared_ptr<const Raster>>& pics, Raster& out) {
        Drawing d(64, 32);
        {
            Painter p(d);
            float x = 0;
            for (const auto& pic : pics) p.drawImage(pic, x, 0, 32, 32), x += 32;
        }
        return gpu()->draw(d, out);
    };
    auto reds = picture(255, 0);
    Raster out;
    const uint64_t before = gpu()->picturesSent();
    ASSERT_TRUE(frame({reds, reds}, out)) << gpu()->problem();
    EXPECT_EQ(gpu()->picturesSent(), before + 1) << "twice in a drawing is once";
    for (int i = 0; i < 3; ++i) ASSERT_TRUE(frame({reds}, out));
    EXPECT_EQ(gpu()->picturesSent(), before + 1) << "and kept for the next";
    EXPECT_GT(at(out, 10, 10)[0], 250);

    const auto greens = picture(0, 255);
    ASSERT_TRUE(frame({reds, greens}, out));
    EXPECT_EQ(gpu()->picturesSent(), before + 2);
    EXPECT_GT(at(out, 10, 10)[0], 250);
    EXPECT_GT(at(out, 40, 10)[1], 250);

    // Many come and go: each is shown as itself, whatever address it has.
    reds.reset();
    for (int i = 0; i < 20; ++i) {
        const auto one = picture(static_cast<uint8_t>(i * 10), 255);
        ASSERT_TRUE(frame({one}, out));
        ASSERT_EQ(at(out, 10, 10)[0], i * 10) << i;
    }
    EXPECT_EQ(gpu()->picturesSent(), before + 22);
    ASSERT_TRUE(frame({greens}, out));
    EXPECT_EQ(gpu()->picturesSent(), before + 22) << "still held, still there";
}

// The same words in the next frame are the same picture: made once, sent once.
TEST(Gpu, TextDrawnAgainIsNotSentAgain) {
    NEEDS_VULKAN();
    const auto frame = [&](const char* words, Raster& out) {
        Drawing d(200, 40);
        {
            Painter p(d);
            p.drawText(words, 4, 28, 20, red);
            p.drawText(words, 4, 28, 20, blue);
        }
        return gpu()->draw(d, out);
    };
    Raster first, again;
    ASSERT_TRUE(frame("Sent once, x2d", first)) << gpu()->problem();
    const uint64_t before = gpu()->picturesSent();
    ASSERT_TRUE(frame("Sent once, x2d", again));
    EXPECT_EQ(gpu()->picturesSent(), before);
    EXPECT_EQ(first.rgba, again.rgba);
    ASSERT_TRUE(frame("Other words", again));
    EXPECT_EQ(gpu()->picturesSent(), before + 1) << "in two colours, one picture";
    EXPECT_NE(first.rgba, again.rgba);
}

// What a failed drawing leaves is nothing kept: the next goes as if the first.
TEST(Gpu, AfterAFailureAPictureGoesAgain) {
    NEEDS_VULKAN();
    auto pic = std::make_shared<Raster>();
    pic->width = 2, pic->height = 2, pic->rgba.assign(16, 255);
    const std::shared_ptr<const Raster> held = pic;
    const auto frame = [&](uint32_t w, Raster& out) {
        Drawing d(w, 16);
        {
            Painter p(d);
            p.drawImage(held, 0, 0, 16, 16);
        }
        return gpu()->draw(d, out);
    };
    Raster out;
    ASSERT_TRUE(frame(16, out));
    const uint64_t before = gpu()->picturesSent();
    EXPECT_FALSE(frame(0, out));
    ASSERT_TRUE(frame(16, out)) << gpu()->problem();
    EXPECT_EQ(gpu()->picturesSent(), before + 1);
    EXPECT_EQ(at(out, 8, 8)[0], 255);
}

TEST(Gpu, EverythingLooksAsTheProcessorDrawsIt) {
    NEEDS_VULKAN();
    for (const float scale : {1.0f, 2.0f}) {
        const uint32_t w = static_cast<uint32_t>(200 * scale), h = static_cast<uint32_t>(150 * scale);
        const Both b = both(w, h, everything, scale);
        ASSERT_TRUE(b.drawn) << b.problem;
        save(b.cpu, scale == 1 ? "everything-cpu" : "everything-cpu-2x");
        save(b.card, scale == 1 ? "everything-card" : "everything-card-2x");
        const Likeness l = compare(b.cpu, b.card);
        // Edges differ by the steps of smoothing; nothing is missing or misplaced.
        EXPECT_LT(l.far, 0.03) << "at " << scale << ": most " << l.most << ", mean " << l.mean;
        EXPECT_LT(l.mean, 2.5) << "at " << scale;
        EXPECT_LE(l.most, 140) << "at " << scale;
    }
}

TEST(Gpu, OneAfterAnotherAndOfAnotherSize) {
    NEEDS_VULKAN();
    const Both first = both(120, 90, everything, 0.6f);
    const Both other = both(64, 64, [](Painter& p) { p.fill(Path().circle(32, 32, 20), blue); });
    const Both again = both(120, 90, everything, 0.6f);
    ASSERT_TRUE(first.drawn && other.drawn && again.drawn);
    EXPECT_EQ(first.card.rgba, again.card.rgba) << "nothing of one drawing is left in the next";
    EXPECT_EQ(at(other.card, 32, 32)[2], 255);
    EXPECT_EQ(at(other.card, 2, 2)[3], 0);
}

TEST(Gpu, WhatCantBeDrawnIsSaidAndLeavesTheRestAlone) {
    NEEDS_VULKAN();
    Raster out;
    out.width = 7;
    EXPECT_FALSE(gpu()->draw(Drawing(0, 10), out));
    EXPECT_FALSE(gpu()->problem().empty());
    EXPECT_FALSE(gpu()->draw(Drawing(1u << 30, 10), out));
    EXPECT_EQ(out.width, 7u) << "as it was";
    // Shapes of no numbers, pictures of none, layers left open or closed twice: no harm.
    const Both b = both(40, 40, [](Painter& p) {
        p.fill(Path().moveTo(0, 0).lineTo(std::nanf(""), 5).lineTo(9, 9), red);
        p.fill(Path().moveTo(1e30f, 1e30f).lineTo(-1e30f, 1e30f).lineTo(0, -1e30f), Color{0, 0, 1, 0.5f});
        p.drawImage(Raster{}, 0, 0, 10, 10);
        p.endLayer();
        p.fillRect(10, 10, 10, 10, green);
        p.beginLayer(1);
    });
    ASSERT_TRUE(b.drawn) << b.problem;
    EXPECT_EQ(at(b.card, 15, 15)[1], 255);
}

// How long a full window of shapes takes each way. (A number to read, not a test of speed.)
// Drawn straight into the window's picture: the same as read back, but as the window wants
// it (premultiplied); drawn over, all of it, by the next; and of that size only.
TEST(Gpu, DrawsInTheWindowsOwnPicture) {
    NEEDS_VULKAN();
    Window window(96, 64, gpu()->deviceName());
    if (!window.why.empty()) GTEST_SKIP() << window.why;
    const auto drawing = [](uint32_t w, uint32_t h, bool second) {
        Drawing d(w, h);
        Painter p(d);
        if (second) {
            p.fill(Path().rect(50, 10, 30, 40), blue);
            return d;
        }
        p.fill(Path().rect(8, 8, 40, 40), red);
        p.beginLayer(0.5f);
        p.fill(Path().circle(60, 32, 20), green);
        p.endLayer();
        return d;
    };
    const auto same = [&](const Drawing& d) {
        Raster straight;
        if (!gpu()->draw(d, straight)) return std::string("not drawn: ") + gpu()->problem();
        const Raster theirs = window.read();
        for (size_t i = 0; i < straight.rgba.size(); i += 4)
            for (int c = 0; c < 4; ++c) {
                const int a = straight.rgba[i + 3], want = c == 3 ? a : (straight.rgba[i + c] * a + 127) / 255;
                if (std::abs(want - theirs.rgba[i + c]) > 2)
                    return "pixel " + std::to_string(i / 4) + " channel " + std::to_string(c) + ": " + std::to_string(theirs.rgba[i + c]) + ", not " + std::to_string(want);
            }
        return std::string();
    };

    SharedMemory elsewhere = window.shared;
    elsewhere.device[3] ^= 0xFF;
    EXPECT_EQ(gpu()->open(elsewhere), nullptr) << "memory of another card";
    EXPECT_FALSE(gpu()->problem().empty());
    EXPECT_NE(::fcntl(window.shared.fd, F_GETFD), -1) << "refused, the fd is still the caller's";

    const int fd = window.shared.fd;
    const auto surface = gpu()->open(window.shared);
    ASSERT_NE(surface, nullptr) << gpu()->problem();
    window.shared.fd = -1;
    EXPECT_EQ(::fcntl(fd, F_GETFD), -1) << "taken, the fd is closed";

    const Drawing first = drawing(96, 64, false);
    ASSERT_TRUE(gpu()->draw(first, *surface)) << gpu()->problem();
    EXPECT_EQ(same(first), "");
    const Raster shown = window.read();
    EXPECT_GT(at(shown, 20, 20)[0], 250);
    EXPECT_NEAR(at(shown, 60, 32)[1], 128, 3) << "half there: half its colour";
    EXPECT_NEAR(at(shown, 60, 32)[3], 128, 3);

    Raster other;                                        // (another size between: the samples are made anew)
    ASSERT_TRUE(gpu()->draw(drawing(200, 100, false), other));
    const Drawing second = drawing(96, 64, true);
    ASSERT_TRUE(gpu()->draw(second, *surface)) << gpu()->problem();
    ASSERT_TRUE(gpu()->draw(second, *surface)) << gpu()->problem();
    EXPECT_EQ(at(window.read(), 20, 20)[3], 0) << "what was there is drawn over";
    EXPECT_EQ(same(second), "");

    EXPECT_FALSE(gpu()->draw(drawing(64, 64, false), *surface)) << "a drawing of another size";
    ASSERT_TRUE(gpu()->draw(first, *surface)) << "and after that: " << gpu()->problem();
    EXPECT_EQ(same(first), "");
}

// The next drawing got ready while the one before is still being drawn: both come out as
// they would one at a time, whatever is let go of or changes size between.
TEST(Gpu, DrawsOneWhileTheNextIsMadeReady) {
    NEEDS_VULKAN();
    Window windows[2] = {{160, 120, gpu()->deviceName()}, {160, 120, gpu()->deviceName()}};
    std::shared_ptr<GpuRenderer::Surface> surfaces[2];
    for (int i = 0; i < 2; ++i) {
        if (!windows[i].why.empty()) GTEST_SKIP() << windows[i].why;
        surfaces[i] = gpu()->open(windows[i].shared);
        ASSERT_NE(surfaces[i], nullptr) << gpu()->problem();
        windows[i].shared.fd = -1;
    }
    EXPECT_TRUE(gpu()->finish()) << "nothing sent: nothing to wait for";
    // Each with a picture, a gradient and a layer of its own, which nobody holds afterwards.
    const auto frame = [](int n) {
        auto d = std::make_unique<Drawing>(160, 120);
        auto picture = std::make_shared<Raster>();
        picture->width = picture->height = 8;
        for (int i = 0; i < 64; ++i) picture->rgba.insert(picture->rgba.end(), {static_cast<uint8_t>(n * 40), static_cast<uint8_t>(255 - n * 40), 90, 255});
        Painter p(*d);
        p.fillRect(0, 0, 160, 120, Brush::linear(0, 0, 160, 0, {{0, blue}, {1, Color{static_cast<float>(n) / 6, 1, 0, 1}}}));
        p.beginLayer(0.5f);
        p.fill(Path().circle(20 + static_cast<float>(n) * 20, 60, 15), red);
        p.endLayer();
        p.drawImage(picture, static_cast<float>(n) * 20, 90, 24, 24);
        return d;
    };
    std::vector<Raster> alone(6);
    for (int n = 0; n < 6; ++n) ASSERT_TRUE(gpu()->draw(*frame(n), alone[static_cast<size_t>(n)])) << gpu()->problem();
    const auto right = [&](int n) {
        const Raster seen = windows[n % 2].read();
        const Raster& want = alone[static_cast<size_t>(n)];
        size_t off = 0;
        for (size_t i = 0; i < want.rgba.size(); ++i) off += std::abs(int(seen.rgba[i]) - int(want.rgba[i])) > 2;
        return off;   // (all of it is opaque: premultiplied is the same)
    };
    for (int n = 0; n < 6; ++n) {
        ASSERT_TRUE(gpu()->start(*frame(n), *surfaces[n % 2])) << gpu()->problem();
        if (n) EXPECT_EQ(right(n - 1), 0u) << "drawing " << n - 1 << " while " << n << " is under way";
    }
    ASSERT_TRUE(gpu()->finish()) << gpu()->problem();
    EXPECT_EQ(right(5), 0u);
    // Asked just before it's sent: what the surface showed is there until then.
    int asked = 0;
    ASSERT_TRUE(gpu()->start(*frame(1), *surfaces[1], [&] {
        ++asked;
        EXPECT_EQ(right(5), 0u);
    })) << gpu()->problem();
    ASSERT_TRUE(gpu()->finish());
    EXPECT_EQ(asked, 1);
    EXPECT_EQ(right(1), 0u);
    // One under way, and then one of another size, read back.
    ASSERT_TRUE(gpu()->start(*frame(4), *surfaces[0]));
    Raster other;
    Drawing small(50, 40);
    {
        Painter p(small);
        p.fillRect(0, 0, 50, 40, green);
    }
    ASSERT_TRUE(gpu()->draw(small, other)) << gpu()->problem();
    EXPECT_EQ(at(other, 25, 20)[1], 255);
    EXPECT_EQ(right(4), 0u);
    // One that can't be drawn, while one is under way; and then on.
    ASSERT_TRUE(gpu()->start(*frame(3), *surfaces[1]));
    EXPECT_FALSE(gpu()->start(small, *surfaces[0])) << "a drawing of another size";
    ASSERT_TRUE(gpu()->start(*frame(2), *surfaces[0])) << gpu()->problem();
    surfaces[1].reset();   // (the other's goes while this one is under way)
    ASSERT_TRUE(gpu()->finish()) << gpu()->problem();
    EXPECT_EQ(right(2), 0u);
}

// Held as a renderer, whichever it is, they show the same drawing; and the best there is
// here is one that draws.
TEST(Gpu, IsARendererAsTheProcessorsIs) {
    NEEDS_VULKAN();
    Drawing d(120, 80);
    {
        Painter p(d);
        p.fill(Path().rect(10, 10, 60, 40), red);
        p.fill(Path().circle(80, 40, 25), Brush::linear(55, 0, 105, 0, {{0, blue}, {1, green}}));
    }
    CpuRenderer cpu;
    Raster by_cpu, by_card;
    for (const auto& [renderer, out] : {std::pair<Renderer*, Raster*>{&cpu, &by_cpu}, {gpu(), &by_card}})
        ASSERT_TRUE(renderer->draw(d, *out)) << renderer->problem();
    const Likeness l = compare(by_cpu, by_card);
    EXPECT_LT(l.far, 0.02) << "most " << l.most;

    const std::unique_ptr<Renderer> best = bestRenderer();
    ASSERT_NE(best, nullptr);
    EXPECT_EQ(best->onCpu(), dynamic_cast<CpuRenderer*>(best.get()) != nullptr) << "a card, or our own drawing: not Vulkan worked out by the processor";
    Raster by_best;
    ASSERT_TRUE(best->draw(d, by_best)) << best->problem();
    EXPECT_LT(compare(by_cpu, by_best).far, 0.02);
}

TEST(Gpu, HowLongAFrameTakes) {
    NEEDS_VULKAN();
    constexpr uint32_t w = 1280, h = 800;
    Drawing d(w, h);
    {
        Painter p(d);
        p.fillRect(0, 0, w, h, Brush::linear(0, 0, 0, h, {{0, Color{0.1f, 0.1f, 0.2f, 1}}, {1, Color{0.3f, 0.2f, 0.4f, 1}}}));
        for (int i = 0; i < 300; ++i) {
            const float x = static_cast<float>((i * 97) % 1240), y = static_cast<float>((i * 61) % 760), r = 12 + static_cast<float>(i % 40);
            p.fill(Path().circle(x + 20, y + 20, r), Color{static_cast<float>(i % 7) / 7, static_cast<float>(i % 5) / 5, static_cast<float>(i % 3) / 3, 0.8f});
            p.stroke(Path().moveTo(x, y).cubicTo(x + 80, y - 40, x + 40, y + 90, x + 120, y + 30), Color{1, 1, 1, 0.9f}, {.width = 3, .cap = Cap::Round});
        }
    }
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::duration t) { return std::chrono::duration<double, std::milli>(t).count(); };
    Raster out;
    ASSERT_TRUE(gpu()->draw(d, out)) << gpu()->problem();   // (the first makes its pictures)
    auto t0 = Clock::now();
    for (int i = 0; i < 5; ++i) ASSERT_TRUE(gpu()->draw(d, out));
    const double card = ms(Clock::now() - t0) / 5;
    Canvas c(w, h);
    t0 = Clock::now();
    for (int i = 0; i < 5; ++i) {
        c.clear();
        d.play(c);
    }
    const double cpu = ms(Clock::now() - t0) / 5;
    std::printf("1280x800, 300 circles and 300 curves: the processor's rasteriser %.1f ms; Vulkan on %s (%d samples) %.1f ms\n", cpu, gpu()->deviceName().c_str(),
                gpu()->samples(), card);
    const Likeness l = compare(c.toRaster(), out);
    EXPECT_LT(l.far, 0.03) << "most " << l.most << " mean " << l.mean;
}
