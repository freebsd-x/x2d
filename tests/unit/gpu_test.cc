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

using namespace fbx::x2d;
using fbx::raster::Canvas;
using fbx::raster::Raster;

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
// The window's side of a shared picture, as xkit's engine makes one: a device of its own on
// the same card, a picture whose memory it gives away by fd, and its pixels read back.
struct Window {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE, back_memory = VK_NULL_HANDLE;
    VkBuffer back = VK_NULL_HANDLE;
    uint32_t family = 0, w = 0, h = 0;
    SharedMemory shared;
    std::string why;   // not made

    Window(uint32_t width, uint32_t height, const std::string& device_name) : w(width), h(height) { make(device_name); }
    void make(const std::string& device_name) {
        const VkApplicationInfo app{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
        const VkInstanceCreateInfo ii{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
        if (vkCreateInstance(&ii, nullptr, &instance) != VK_SUCCESS) return void(why = "no Vulkan");
        uint32_t n = 0;
        vkEnumeratePhysicalDevices(instance, &n, nullptr);
        std::vector<VkPhysicalDevice> all(n);
        vkEnumeratePhysicalDevices(instance, &n, all.data());
        for (VkPhysicalDevice d : all) {
            VkPhysicalDeviceProperties p;
            vkGetPhysicalDeviceProperties(d, &p);
            if (device_name == p.deviceName) physical = d;
        }
        if (!physical) return void(why = "the renderer's device isn't found again");
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> have(n);
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, have.data());
        const char* share = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
        if (std::none_of(have.begin(), have.end(), [&](const auto& e) { return std::strcmp(e.extensionName, share) == 0; }))
            return void(why = "this device passes no memory by fd");
        VkPhysicalDeviceIDProperties ids{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 more{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &ids};
        vkGetPhysicalDeviceProperties2(physical, &more);
        std::memcpy(shared.device.data(), ids.deviceUUID, 16);
        std::memcpy(shared.driver.data(), ids.driverUUID, 16);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, nullptr);
        std::vector<VkQueueFamilyProperties> families(n);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, families.data());
        while (family < n && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
        const float priority = 1;
        const VkDeviceQueueCreateInfo qi{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
        const VkDeviceCreateInfo di{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi,
                                    .enabledExtensionCount = 1, .ppEnabledExtensionNames = &share};
        if (vkCreateDevice(physical, &di, nullptr, &device) != VK_SUCCESS) return void(why = "no device");
        vkGetDeviceQueue(device, family, 0, &queue);
        const VkCommandPoolCreateInfo pi{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
        vkCreateCommandPool(device, &pi, nullptr, &pool);
        const VkCommandBufferAllocateInfo ci{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        vkAllocateCommandBuffers(device, &ci, &commands);

        VkPhysicalDeviceMemoryProperties memories;
        vkGetPhysicalDeviceMemoryProperties(physical, &memories);
        const auto type = [&](uint32_t bits, VkMemoryPropertyFlags want) {
            for (uint32_t i = 0; i < memories.memoryTypeCount; ++i)
                if ((bits & (1u << i)) && (memories.memoryTypes[i].propertyFlags & want) == want) return i;
            return 0u;
        };
        const VkExternalMemoryImageCreateInfo ei{.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
        const VkImageCreateInfo im{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &ei, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {w, h, 1},
                                   .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                   .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
        if (vkCreateImage(device, &im, nullptr, &image) != VK_SUCCESS) return void(why = "no picture to share");
        VkMemoryRequirements need;
        vkGetImageMemoryRequirements(device, image, &need);
        const VkMemoryDedicatedAllocateInfo of{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = image};
        const VkExportMemoryAllocateInfo out{.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = &of, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
        const VkMemoryAllocateInfo ai{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &out, .allocationSize = need.size, .memoryTypeIndex = type(need.memoryTypeBits, 0)};
        if (vkAllocateMemory(device, &ai, nullptr, &memory) != VK_SUCCESS) return void(why = "no memory to share");
        vkBindImageMemory(device, image, memory, 0);
        const auto get_fd = reinterpret_cast<PFN_vkGetMemoryFdKHR>(vkGetDeviceProcAddr(device, "vkGetMemoryFdKHR"));
        const VkMemoryGetFdInfoKHR gi{.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = memory, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
        if (!get_fd || get_fd(device, &gi, &shared.fd) != VK_SUCCESS) return void(why = "its memory isn't given away");
        shared.bytes = need.size, shared.width = w, shared.height = h;

        const VkBufferCreateInfo bi{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = static_cast<VkDeviceSize>(w) * h * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        vkCreateBuffer(device, &bi, nullptr, &back);
        vkGetBufferMemoryRequirements(device, back, &need);
        const VkMemoryAllocateInfo ba{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size,
                                      .memoryTypeIndex = type(need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
        vkAllocateMemory(device, &ba, nullptr, &back_memory);
        vkBindBufferMemory(device, back, back_memory, 0);
        run([&] { move(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL); });   // as it's lent
    }
    ~Window() {
        if (device) {
            vkDeviceWaitIdle(device);
            vkDestroyBuffer(device, back, nullptr);
            vkFreeMemory(device, back_memory, nullptr);
            vkDestroyImage(device, image, nullptr);
            vkFreeMemory(device, memory, nullptr);
            vkDestroyCommandPool(device, pool, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (shared.fd >= 0) ::close(shared.fd);
        if (instance) vkDestroyInstance(instance, nullptr);
    }
    void move(VkImageLayout from, VkImageLayout to) {
        const VkImageMemoryBarrier b{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .oldLayout = from, .newLayout = to,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
                                     .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }
    void run(const std::function<void()>& what) {
        vkResetCommandBuffer(commands, 0);
        const VkCommandBufferBeginInfo bi{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        vkBeginCommandBuffer(commands, &bi);
        what();
        vkEndCommandBuffer(commands);
        const VkSubmitInfo si{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &commands};
        vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
        vkQueueWaitIdle(queue);
    }
    // What's in the picture, as it is there (premultiplied).
    Raster read() {
        run([&] {
            const VkBufferImageCopy copy{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
            vkCmdCopyImageToBuffer(commands, image, VK_IMAGE_LAYOUT_GENERAL, back, 1, &copy);
        });
        Raster r;
        r.width = w, r.height = h;
        r.rgba.resize(static_cast<size_t>(w) * h * 4);
        void* bytes = nullptr;
        vkMapMemory(device, back_memory, 0, VK_WHOLE_SIZE, 0, &bytes);
        std::memcpy(r.rgba.data(), bytes, r.rgba.size());
        vkUnmapMemory(device, back_memory);
        return r;
    }
};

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
