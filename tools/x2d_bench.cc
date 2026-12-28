// How long a full-window canvas takes: by the processor, by the graphics card read back, and
// by the card straight into a picture shared with a window (as CanvasWidget does on a card).
//
//   x2d_bench [--size 1920x1080] [--frames 120] [--cpu-frames N] [--software] [--samples 8] [--out FILE.ppm]
//
// It needs no desktop. Each frame is a different drawing (things move), recorded anew.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../tests/unit/shared_window.h"
#include "x2d/gpu.h"
#include "x2d/painter.h"

using namespace fbx::x2d;
using fbx::raster::Raster;

namespace {

// What of the scene is drawn (--parts): to see what each costs.
enum Part : unsigned { kBackground = 1, kCircles = 2, kCurves = 4, kPanel = 8, kAll = 15 };
unsigned parts = kAll;

// A board of a game, at moment `t`: a background, things that move, lines, words.
void scene(Painter& p, float w, float h, float t) {
    if (parts & kBackground) p.fillRect(0, 0, w, h, Brush::linear(0, 0, 0, h, {{0, Color{0.08f, 0.09f, 0.16f, 1}}, {1, Color{0.22f, 0.16f, 0.30f, 1}}}));
    for (int i = 0; i < 300; ++i) {
        const float a = t * (0.4f + static_cast<float>(i % 7) * 0.1f) + static_cast<float>(i);
        const float x = w * (0.5f + 0.45f * std::cos(a * 0.7f + static_cast<float>(i) * 0.37f));
        const float y = h * (0.5f + 0.45f * std::sin(a * 0.9f + static_cast<float>(i) * 0.53f));
        const float r = 10 + static_cast<float>(i % 40);
        if (parts & kCircles) p.fill(Path().circle(x, y, r), Color{static_cast<float>(i % 7) / 7, static_cast<float>(i % 5) / 5, static_cast<float>(i % 3) / 3, 0.8f});
        if ((parts & kCurves) && i % 3 == 0)
            p.stroke(Path().moveTo(x, y).cubicTo(x + 80, y - 40, x + 40, y + 90, x + 120, y + 30), Color{1, 1, 1, 0.9f}, {.width = 3, .cap = Cap::Round});
    }
    if (!(parts & kPanel)) return;
    p.save();
    p.clip(Path().roundedRect(w * 0.25f, h * 0.35f, w * 0.5f, h * 0.3f, 24));
    p.beginLayer(0.85f);
    p.fillRect(0, 0, w, h, Color{0.05f, 0.05f, 0.08f, 1});
    for (int i = 0; i < 6; ++i) p.drawText("x2d on the graphics card", w * 0.28f, h * 0.42f + static_cast<float>(i) * 30, 22, Color{1, 1, 1, 1});
    p.endLayer();
    p.restore();
}

struct Timing {
    double record = 0, draw = 0;   // ms a frame
    double waited = -1;            // of draw: waiting for the device (-1: not a device's)
    bool ok = false;
};

void say(const char* what, const Timing& t) {
    if (!t.ok) return;
    const double all = t.record + t.draw;
    std::printf("%-44s %7.2f ms a frame (%6.1f a second); of it recording %.2f ms", what, all, 1000.0 / all, t.record);
    if (t.waited >= 0) std::printf(", getting it ready %.2f ms, the device %.2f ms", t.draw - t.waited, t.waited);
    std::printf("\n");
}

}  // namespace

int main(int argc, char** argv) {
    uint32_t w = 1920, h = 1080;
    int frames = 120, samples = 4, cpu_frames = 0;
    bool software = false;
    std::string out_path;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const char* next = i + 1 < argc ? argv[i + 1] : "";
        if (a == "--size" && std::sscanf(next, "%ux%u", &w, &h) == 2) ++i;
        else if (a == "--frames") frames = std::max(1, std::atoi(next)), ++i;
        else if (a == "--cpu-frames") cpu_frames = std::max(1, std::atoi(next)), ++i;   // (a long run on the card needn't wait as long for the processor)
        else if (a == "--samples") samples = std::atoi(next), ++i;
        else if (a == "--out") out_path = next, ++i;
        else if (a == "--software") software = true;
        else if (a == "--parts" && *next) {
            parts = 0, ++i;
            for (const std::string list = std::string(next) + ","; const auto& [name, bit] : std::initializer_list<std::pair<const char*, unsigned>>{{"background,", kBackground}, {"circles,", kCircles}, {"curves,", kCurves}, {"panel,", kPanel}})
                for (size_t at = list.find(name); at != std::string::npos; at = std::string::npos)
                    if (at == 0 || list[at - 1] == ',') parts |= bit;
            if (!parts) return std::fprintf(stderr, "x2d_bench: --parts takes background, circles, curves, panel (with commas between)\n"), 2;
        } else return std::fprintf(stderr, "usage: x2d_bench [--size WxH] [--frames N] [--software] [--samples 8] [--parts background,circles,curves,panel] [--out FILE.ppm]\n"), 2;
    }
    if (!w || !h || w > 8192 || h > 8192) return std::fprintf(stderr, "x2d_bench: a size from 1x1 to 8192x8192\n"), 2;
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::duration t) { return std::chrono::duration<double, std::milli>(t).count(); };
    int count = 0;   // how many frames a run draws
    const auto run = [&](const auto& draw, const GpuRenderer* device = nullptr) {
        Timing t;
        double waited_before = 0;
        Drawing d(w, h);
        Clock::duration record{}, drawing{};
        for (int f = -1; f < count; ++f) {   // (the first isn't counted: it makes its pictures)
            const auto t0 = Clock::now();
            d.clear();
            {
                Painter p(d);
                scene(p, static_cast<float>(w), static_cast<float>(h), static_cast<float>(f < 0 ? f : f + frames - count) / 60.0f);   // (every run ends on the same frame, to compare)
            }
            const auto t1 = Clock::now();
            if (f == 0 && device) waited_before = device->waitedMs();
            if (!draw(d)) return t;
            if (f >= 0) record += t1 - t0, drawing += Clock::now() - t1;
        }
        t.record = ms(record) / count, t.draw = ms(drawing) / count, t.ok = true;
        if (device) t.waited = (device->waitedMs() - waited_before) / count;
        return t;
    };

    std::printf("x2d_bench: %ux%u, %d frames%s%s%s%s%s\n", w, h, frames, parts == kAll ? "" : "; only:", parts != kAll && (parts & kBackground) ? " background" : "",
                parts != kAll && (parts & kCircles) ? " circles" : "", parts != kAll && (parts & kCurves) ? " curves" : "", parts != kAll && (parts & kPanel) ? " panel" : "");
    Raster by_cpu, by_card;
    CpuRenderer cpu;
    count = cpu_frames > 0 ? cpu_frames : frames;
    say("the processor (our rasteriser)", run([&](const Drawing& d) { return cpu.draw(d, by_cpu); }));

    int result = 0;
    {
        auto made = GpuRenderer::create({.software = software, .samples = samples});
        if (!made) return std::printf("no graphics device: %s\n", made.error().c_str()), 1;
        GpuRenderer& gpu = **made;
        std::printf("device: %s%s, %d samples a pixel\n", gpu.deviceName().c_str(), gpu.onCpu() ? " (the processor: no card is used)" : "", gpu.samples());
        count = frames;
        const Timing back = run([&](const Drawing& d) { return gpu.draw(d, by_card); }, &gpu);
        if (!back.ok) std::printf("the card, read back: FAILED: %s\n", gpu.problem().c_str()), result = 1;
        say("the card, read back", back);

        bench::Window window(w, h, gpu.deviceName());
        if (!window.why.empty()) {
            std::printf("the card, into a shared picture: not tried: %s\n", window.why.c_str());
        } else if (const auto surface = gpu.open(window.shared)) {
            window.shared.fd = -1;
            const Timing shared = run([&](const Drawing& d) { return gpu.draw(d, *surface); }, &gpu);
            if (!shared.ok) std::printf("the card, into a shared picture: FAILED: %s\n", gpu.problem().c_str()), result = 1;
            say("the card, into a shared picture (no copy)", shared);
            if (shared.ok) {   // the window sees what was read back (but premultiplied)?
                const Raster theirs = window.read();
                size_t off = 0;
                for (size_t i = 0; i < theirs.rgba.size() && i < by_card.rgba.size(); i += 4)
                    for (int c = 0; c < 4; ++c) {
                        const int a = by_card.rgba[i + 3], want = c == 3 ? a : (by_card.rgba[i + c] * a + 127) / 255;
                        off += std::abs(want - theirs.rgba[i + c]) > 2;
                    }
                std::printf("the shared picture is %s what was read back (%zu values differ)\n", off ? "NOT" : "the same as", off);
                if (off) result = 1;
            }
            // And as a canvas does that moves: two pictures by turns, one drawn in while the
            // next frame is made.
            bench::Window second(w, h, gpu.deviceName());
            const auto turn = second.why.empty() ? gpu.open(second.shared) : nullptr;
            if (turn) {
                second.shared.fd = -1;
                int n = 0;
                Timing both = run([&](const Drawing& d) { return gpu.start(d, ++n % 2 ? *turn : *surface); }, &gpu);
                both.ok = gpu.finish() && both.ok;
                if (!both.ok) std::printf("the card, two pictures by turns: FAILED: %s\n", gpu.problem().c_str()), result = 1;
                say("the card, two pictures by turns", both);
                const Raster last = (n % 2 ? second : window).read();
                size_t off = 0;
                for (size_t i = 0; i < last.rgba.size() && i < by_card.rgba.size(); i += 4) {
                    const int a = by_card.rgba[i + 3];
                    for (int c = 0; c < 4; ++c) off += std::abs((c == 3 ? a : (by_card.rgba[i + c] * a + 127) / 255) - last.rgba[i + c]) > 2;
                }
                if (off) std::printf("its last picture is NOT what was read back (%zu values differ)\n", off), result = 1;
            }
        } else {
            std::printf("the card, into a shared picture: FAILED to open: %s\n", gpu.problem().c_str()), result = 1;
        }
    }   // (the device is given back here, before the program ends)

    if (!by_card.empty() && by_card.rgba.size() == by_cpu.rgba.size()) {
        size_t far = 0;
        for (size_t i = 0; i < by_cpu.rgba.size(); ++i) far += std::abs(int(by_cpu.rgba[i]) - int(by_card.rgba[i])) > 48;
        const double part = 100.0 * static_cast<double>(far) / static_cast<double>(by_cpu.rgba.size());
        std::printf("the card's picture beside the processor's: %.2f%% of values far apart (%s)\n", part, part < 3 ? "alike" : "NOT alike");
        if (part >= 3) result = 1;
    }
    if (!out_path.empty() && !by_card.empty()) {
        if (std::FILE* f = std::fopen(out_path.c_str(), "wb")) {
            std::fprintf(f, "P6\n%u %u\n255\n", w, h);
            for (size_t i = 0; i < by_card.rgba.size(); i += 4) {   // (on black)
                const int a = by_card.rgba[i + 3];
                for (int c = 0; c < 3; ++c) std::fputc(by_card.rgba[i + c] * a / 255, f);
            }
            std::fclose(f);
        }
    }
    std::printf("x2d_bench: %s\n", result ? "NOT PASSED" : "PASSED");
    return result;
}
