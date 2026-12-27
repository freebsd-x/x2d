#include "x2d/painter.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fbx::x2d {

namespace {

using raster::Canvas;
using raster::Contours;
using raster::Matrix;
using raster::Point;

constexpr float kPi = 3.14159265358979323846f;

float dist(Point a, Point b) noexcept { return std::hypot(b.x - a.x, b.y - a.y); }

// From angle `from` through `sweep` (its sign the direction), the first point included.
// (Its ends exactly on the circle: the rasteriser pushes an arc's points out a little for
// its area, and a line joined there would show a tick.)
void appendCircle(std::vector<Point>& out, float cx, float cy, float rx, float ry, float from, float sweep, float scale) {
    const size_t first = out.size();
    raster::appendEllipseArc(out, cx, cy, rx, ry, from, from + sweep, scale);
    if (out.size() == first) return;
    out[first] = {cx + rx * std::cos(from), cy + ry * std::sin(from)};
    out.back() = {cx + rx * std::cos(from + sweep), cy + ry * std::sin(from + sweep)};
}

uint8_t byte(float v) noexcept { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); }

}  // namespace

raster::Color toRaster(Color c) noexcept { return {byte(c.r), byte(c.g), byte(c.b), byte(c.a)}; }

// ── Path ──

Path& Path::moveTo(float x, float y) { ops_.push_back({Kind::Move, {x, y}}); return *this; }
Path& Path::lineTo(float x, float y) { ops_.push_back({Kind::Line, {x, y}}); return *this; }
Path& Path::quadTo(float cx, float cy, float x, float y) { ops_.push_back({Kind::Quad, {cx, cy, x, y}}); return *this; }
Path& Path::cubicTo(float c1x, float c1y, float c2x, float c2y, float x, float y) {
    ops_.push_back({Kind::Cubic, {c1x, c1y, c2x, c2y, x, y}});
    return *this;
}
Path& Path::arc(float cx, float cy, float r, float from, float to, bool anticlockwise) {
    // As a web page's canvas has it: at most once round, the way asked.
    float sweep = to - from;
    if (!std::isfinite(sweep) || r < 0) return *this;
    if (!anticlockwise) {
        if (sweep >= 2 * kPi) sweep = 2 * kPi;
        else if (sweep < 0) sweep = std::fmod(sweep, 2 * kPi) + 2 * kPi;
    } else {
        if (sweep <= -2 * kPi) sweep = -2 * kPi;
        else if (sweep > 0) sweep = std::fmod(sweep, 2 * kPi) - 2 * kPi;
    }
    ops_.push_back({Kind::Arc, {cx, cy, r, r, from, sweep}});
    return *this;
}
Path& Path::close() { ops_.push_back({Kind::Close, {}}); return *this; }
Path& Path::rect(float x, float y, float w, float h) {
    return moveTo(x, y).lineTo(x + w, y).lineTo(x + w, y + h).lineTo(x, y + h).close();
}
Path& Path::roundedRect(float x, float y, float w, float h, float radius) {
    const float r = std::clamp(radius, 0.0f, std::min(w, h) / 2);
    if (r <= 0) return rect(x, y, w, h);
    moveTo(x + r, y).lineTo(x + w - r, y);
    ops_.push_back({Kind::Arc, {x + w - r, y + r, r, r, -kPi / 2, kPi / 2}});
    lineTo(x + w, y + h - r);
    ops_.push_back({Kind::Arc, {x + w - r, y + h - r, r, r, 0, kPi / 2}});
    lineTo(x + r, y + h);
    ops_.push_back({Kind::Arc, {x + r, y + h - r, r, r, kPi / 2, kPi / 2}});
    lineTo(x, y + r);
    ops_.push_back({Kind::Arc, {x + r, y + r, r, r, kPi, kPi / 2}});
    return close();
}
Path& Path::ellipse(float cx, float cy, float rx, float ry) {
    if (rx <= 0 || ry <= 0) return *this;
    moveTo(cx + rx, cy);
    ops_.push_back({Kind::Arc, {cx, cy, rx, ry, 0, 2 * kPi}});
    return close();
}

std::vector<Path::Piece> Path::flattened(float scale) const {
    std::vector<Piece> out;
    const auto here = [&]() -> std::vector<Point>& {
        if (out.empty() || out.back().closed) out.emplace_back();
        return out.back().points;
    };
    Point start{};   // where the piece began: where one after a close() begins
    for (const Op& op : ops_) {
        switch (op.kind) {
        case Kind::Move:
            out.emplace_back();
            out.back().points.push_back(start = {op.v[0], op.v[1]});
            break;
        case Kind::Line: {
            auto& p = here();
            if (p.empty()) p.push_back(start);
            p.push_back({op.v[0], op.v[1]});
            break;
        }
        case Kind::Quad: {
            auto& p = here();
            if (p.empty()) p.push_back(start);
            raster::appendQuadratic(p, p.back(), {op.v[0], op.v[1]}, {op.v[2], op.v[3]}, scale);
            break;
        }
        case Kind::Cubic: {
            auto& p = here();
            if (p.empty()) p.push_back(start);
            raster::appendCubic(p, p.back(), {op.v[0], op.v[1]}, {op.v[2], op.v[3]}, {op.v[4], op.v[5]}, scale);
            break;
        }
        case Kind::Arc: {
            auto& p = here();
            const bool first = p.empty();
            appendCircle(p, op.v[0], op.v[1], op.v[2], op.v[3], op.v[4], op.v[5], scale);
            if (first && !p.empty()) start = p.front();
            break;
        }
        case Kind::Close:
            if (!out.empty() && !out.back().closed && !out.back().points.empty()) {
                start = out.back().points.front();
                out.back().closed = true;
            }
            break;
        }
    }
    std::erase_if(out, [](const Piece& p) { return p.points.empty(); });
    return out;
}

// ── Dashes ──

std::vector<std::vector<Point>> dashed(const std::vector<Point>& in, bool closed, const std::vector<float>& dashes, float offset) {
    std::vector<float> pattern;
    float total = 0;
    for (float d : dashes) {
        if (!std::isfinite(d) || d < 0) return {in};
        pattern.push_back(d);
        total += d;
    }
    if (pattern.empty() || total <= 0 || in.size() < 2) return {in};
    if (pattern.size() % 2) {   // (an odd count goes round twice: 5 is 5 on, 5 off)
        const auto once = pattern;
        pattern.insert(pattern.end(), once.begin(), once.end());
        total *= 2;
    }
    std::vector<Point> line = in;
    if (closed) line.push_back(in.front());

    // Where in the pattern the line begins.
    float into = std::isfinite(offset) ? std::fmod(offset, total) : 0;
    if (into < 0) into += total;
    size_t at = 0;
    while (into >= pattern[at] && pattern[at] < total) {
        into -= pattern[at];
        at = (at + 1) % pattern.size();
    }
    float left = pattern[at] - into;   // of this dash or gap
    bool on = at % 2 == 0;

    std::vector<std::vector<Point>> out;
    // (A dash that ends at a corner has that point once.)
    const auto add = [](std::vector<Point>& dash, Point p) {
        if (dash.back().x != p.x || dash.back().y != p.y) dash.push_back(p);
    };
    if (on) out.push_back({line.front()});
    for (size_t i = 1; i < line.size(); ++i) {
        Point a = line[i - 1];
        const Point b = line[i];
        float len = dist(a, b);
        while (len > left) {
            const float t = len > 0 ? left / len : 0;
            a = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
            len -= left;
            if (on) add(out.back(), a);
            on = !on;
            at = (at + 1) % pattern.size();
            left = pattern[at];
            if (on) out.push_back({a});
            if (left <= 0 && len <= 0) break;
            if (out.size() > 100000) return out;   // (dashes far finer than the line is long)
        }
        left -= len;
        if (on) add(out.back(), b);
    }
    std::erase_if(out, [](const std::vector<Point>& d) { return d.size() < 2; });
    return out;
}

// ── Brush ──

Brush::Brush(Color color) : color_(toRaster(color)) {}
Brush::Brush(raster::Color color) : color_(color) {}

Brush Brush::linear(float x1, float y1, float x2, float y2, std::vector<Stop> stops) {
    Brush b;
    b.gradient_ = std::make_shared<raster::GradientPaint>();
    b.gradient_->kind = raster::GradientPaint::Kind::Linear;
    b.gradient_->x1 = x1, b.gradient_->y1 = y1, b.gradient_->x2 = x2, b.gradient_->y2 = y2;
    for (const Stop& s : stops) b.gradient_->stops.push_back({std::clamp(s.offset, 0.0f, 1.0f), toRaster(s.color)});
    return b;
}

Brush Brush::radial(float cx, float cy, float r, std::vector<Stop> stops) {
    Brush b;
    b.gradient_ = std::make_shared<raster::GradientPaint>();
    b.gradient_->kind = raster::GradientPaint::Kind::Radial;
    b.gradient_->cx = b.gradient_->fx = cx, b.gradient_->cy = b.gradient_->fy = cy, b.gradient_->r = r;
    for (const Stop& s : stops) b.gradient_->stops.push_back({std::clamp(s.offset, 0.0f, 1.0f), toRaster(s.color)});
    return b;
}

Brush Brush::pattern(std::shared_ptr<const raster::Raster> picture, float x, float y, float size) {
    Brush b;
    b.picture_ = std::move(picture);
    b.px_ = x, b.py_ = y, b.psize_ = size;
    return b;
}

// ── Painter ──

Painter::Painter(Canvas& canvas, float scale) : canvas_(&canvas), width_(canvas.width()), height_(canvas.height()) {
    states_.push_back({Matrix::scaling(scale, scale), nullptr});
}
Painter::Painter(Drawing& drawing, float scale) : drawing_(&drawing), width_(drawing.width()), height_(drawing.height()) {
    states_.push_back({Matrix::scaling(scale, scale), nullptr});
}
Painter::~Painter() {
    while (!layers_.empty()) endLayer();
    // (A Drawing is left unclipped, for whoever draws on it next.)
    if (drawing_ && states_.back().clips) drawing_->ops_.push_back({.kind = Drawing::Op::Kind::Unclip, .count = states_.back().clips});
}

Canvas& Painter::target() noexcept { return layers_.empty() ? *canvas_ : *layers_.back().canvas; }

void Painter::save() { states_.push_back(states_.back()); }
void Painter::restore() {
    if (states_.size() < 2) return;
    const uint32_t had = states_.back().clips;
    states_.pop_back();
    if (drawing_ && had > states_.back().clips) drawing_->ops_.push_back({.kind = Drawing::Op::Kind::Unclip, .count = had - states_.back().clips});
}
void Painter::translate(float x, float y) { states_.back().ctm = states_.back().ctm.after(Matrix::translate(x, y)); }
void Painter::rotate(float radians) {
    const float c = std::cos(radians), s = std::sin(radians);
    states_.back().ctm = states_.back().ctm.after(Matrix{c, s, -s, c, 0, 0});
}
void Painter::scale(float x, float y) { states_.back().ctm = states_.back().ctm.after(Matrix::scaling(x, y)); }

void Painter::narrow(const Contours& device, bool even_odd) {
    if (drawing_) {
        drawing_->ops_.push_back({.kind = Drawing::Op::Kind::Clip, .even_odd = even_odd, .contours = device});
        ++states_.back().clips;
        return;
    }
    Canvas cover = Canvas::coverage(width_, height_, device, even_odd);
    if (states_.back().mask) cover.keepWhere(*states_.back().mask, true);
    states_.back().mask = std::make_shared<const Canvas>(std::move(cover));
}

// As raster::transformed(), in the contours themselves.
static void place(Contours& contours, const Matrix& m) {
    for (auto& c : contours)
        for (raster::Point& p : c) p = m.apply(p);
}

void Painter::clip(const Path& path, bool even_odd) {
    const Matrix& m = states_.back().ctm;
    Contours device;
    for (const auto& piece : path.flattened(m.scale())) device.push_back(piece.points);
    narrow(raster::transformed(device, m), even_odd);
}
void Painter::clipRect(float x, float y, float w, float h) { clip(Path().rect(x, y, w, h)); }

void Painter::beginLayer(float opacity) {
    if (drawing_) {
        drawing_->ops_.push_back({.kind = Drawing::Op::Kind::BeginLayer, .opacity = std::clamp(opacity, 0.0f, 1.0f)});
        layers_.push_back({nullptr, 1});
        return;
    }
    layers_.push_back({std::make_unique<Canvas>(canvas_->width(), canvas_->height()), std::clamp(opacity, 0.0f, 1.0f)});
}
void Painter::endLayer() {
    if (layers_.empty()) return;
    if (drawing_) {
        layers_.pop_back();
        drawing_->ops_.push_back({.kind = Drawing::Op::Kind::EndLayer});
        return;
    }
    Layer top = std::move(layers_.back());
    layers_.pop_back();
    // (What's in it was clipped as it was drawn.)
    target().composite(*top.canvas, top.opacity);
}

void Painter::paint(Contours device, bool even_odd, const Brush& brush) {
    if (device.empty()) return;
    const State& st = states_.back();
    raster::Paint paint;
    paint.color = brush.color_;
    if (brush.gradient_) {
        auto g = std::make_shared<raster::GradientPaint>(*brush.gradient_);
        g->to_canvas = st.ctm;
        paint.gradient = std::move(g);
    }
    if (!brush.picture_) {
        if (drawing_) drawing_->ops_.push_back({.kind = Drawing::Op::Kind::Fill, .even_odd = even_odd, .contours = std::move(device), .paint = std::move(paint)});
        else fillWith(device, even_odd, paint);
        return;
    }
    // A pattern: the picture laid side by side under the shape, kept where the shape is.
    if (brush.picture_->empty() || !(brush.psize_ > 0)) return;
    const Matrix tile = st.ctm.after(Matrix::translate(brush.px_, brush.py_).after(Matrix::scaling(brush.psize_, brush.psize_)));
    if (drawing_) drawing_->ops_.push_back({.kind = Drawing::Op::Kind::Pattern, .even_odd = even_odd, .contours = std::move(device), .picture = brush.picture_, .matrix = tile});
    else patternWith(device, even_odd, *brush.picture_, tile);
}

void Painter::fillWith(const Contours& device, bool even_odd, const raster::Paint& paint) {
    const State& st = states_.back();
    if (!st.mask) {
        target().fill(device, even_odd, paint);
        return;
    }
    Canvas drawn(width_, height_);
    drawn.fill(device, even_odd, paint);
    target().composite(drawn, 1.0f, st.mask.get());
}

void Painter::patternWith(const Contours& device, bool even_odd, const raster::Raster& pic, const Matrix& tile) {
    const State& st = states_.back();
    const auto back = tile.inverse();
    if (!back) return;
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;   // the shape, in the picture's pixels
    for (const auto& c : device)
        for (Point p : c) {
            const Point q = back->apply(p);
            x0 = std::min(x0, q.x), y0 = std::min(y0, q.y), x1 = std::max(x1, q.x), y1 = std::max(y1, q.y);
        }
    const float pw = static_cast<float>(pic.width), ph = static_cast<float>(pic.height);
    const int i0 = static_cast<int>(std::floor(x0 / pw)), i1 = static_cast<int>(std::floor(x1 / pw));
    const int j0 = static_cast<int>(std::floor(y0 / ph)), j1 = static_cast<int>(std::floor(y1 / ph));
    if (static_cast<int64_t>(i1 - i0 + 1) * (j1 - j0 + 1) > 10000) return;   // (a picture far too small for the shape)
    Canvas drawn(width_, height_);
    for (int j = j0; j <= j1; ++j)
        for (int i = i0; i <= i1; ++i)
            drawn.drawRaster(pic, tile.after(Matrix::translate(static_cast<float>(i) * pw, static_cast<float>(j) * ph)));
    Canvas cover = Canvas::coverage(width_, height_, device, even_odd);
    if (st.mask) cover.keepWhere(*st.mask, true);
    target().composite(drawn, 1.0f, &cover);
}

// A path's pieces as contours where the picture has them. (They are handed on, not copied:
// a frame of many shapes is mostly this.)
static Contours placed(std::vector<Path::Piece> pieces, const Matrix& m) {
    Contours shape;
    shape.reserve(pieces.size());
    for (auto& piece : pieces) shape.push_back(std::move(piece.points));
    place(shape, m);
    return shape;
}

void Painter::fill(const Path& path, const Brush& brush, bool even_odd) {
    const Matrix& m = states_.back().ctm;
    paint(placed(path.flattened(m.scale()), m), even_odd, brush);
}

void Painter::stroke(const Path& path, const Brush& brush, const Stroke& style) {
    if (!(style.width > 0)) return;
    const Matrix& m = states_.back().ctm;
    const float scale = m.scale();
    const raster::StrokeStyle how{style.width, static_cast<uint8_t>(style.cap), static_cast<uint8_t>(style.join), style.miter_limit};
    Contours outline;
    for (const auto& piece : path.flattened(scale)) {
        if (style.dashes.empty()) {
            for (auto& c : raster::strokeOutline(piece.points, piece.closed, how, scale)) outline.push_back(std::move(c));
            continue;
        }
        for (const auto& dash : dashed(piece.points, piece.closed, style.dashes, style.dash_offset))
            for (auto& c : raster::strokeOutline(dash, false, how, scale)) outline.push_back(std::move(c));
    }
    // (Outlined before it's transformed: a line stretched one way is thicker that way.)
    place(outline, m);
    paint(std::move(outline), false, brush);
}

void Painter::fillRect(float x, float y, float w, float h, const Brush& brush) { fill(Path().rect(x, y, w, h), brush); }

void Painter::drawImage(const raster::Raster& picture, float x, float y, float w, float h, float opacity) {
    if (picture.empty() || !(w > 0) || !(h > 0)) return;
    if (drawing_) {   // (kept: a copy of the picture, which isn't ours to hold)
        drawImage(std::make_shared<const raster::Raster>(picture), x, y, w, h, opacity);
        return;
    }
    imageWith(picture, imageTo(picture, x, y, w, h), opacity, nullptr);
}

void Painter::drawImage(std::shared_ptr<const raster::Raster> picture, float x, float y, float w, float h, float opacity) {
    if (!picture || picture->empty() || !(w > 0) || !(h > 0)) return;
    const Matrix to = imageTo(*picture, x, y, w, h);
    if (drawing_) {
        drawing_->ops_.push_back({.kind = Drawing::Op::Kind::Image, .picture = std::move(picture), .matrix = to, .opacity = opacity});
        return;
    }
    imageWith(*picture, to, opacity, nullptr);
}

void Painter::drawImage(std::shared_ptr<const raster::Raster> picture, const Rect& source, const Rect& to, float opacity) {
    if (!picture || picture->empty() || !(to.w > 0) || !(to.h > 0)) return;
    // The part in whole pixels, within the picture.
    const float pw = static_cast<float>(picture->width), ph = static_cast<float>(picture->height);
    if (!std::isfinite(source.x + source.y + source.w + source.h)) return;
    const float x0 = std::clamp(std::round(source.x), 0.0f, pw), y0 = std::clamp(std::round(source.y), 0.0f, ph);
    const float x1 = std::clamp(std::round(source.x + source.w), 0.0f, pw), y1 = std::clamp(std::round(source.y + source.h), 0.0f, ph);
    if (!(x1 > x0) || !(y1 > y0)) return;
    const std::array<uint32_t, 4> part{static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)};
    // (From the whole picture's pixels to the canvas: the part's corner comes to `to`'s.)
    const Matrix m = states_.back().ctm.after(Matrix::translate(to.x, to.y).after(
        Matrix::scaling(to.w / (x1 - x0), to.h / (y1 - y0)).after(Matrix::translate(-x0, -y0))));
    if (drawing_) {
        drawing_->ops_.push_back({.kind = Drawing::Op::Kind::Image, .picture = std::move(picture), .matrix = m, .opacity = opacity, .part = part});
        return;
    }
    partWith(*picture, part, m, opacity);
}

void Painter::partWith(const raster::Raster& picture, const std::array<uint32_t, 4>& part, const Matrix& to, float opacity) {
    // By the processor: the part cut out, and drawn as a picture of its own.
    if (part[0] >= picture.width || part[1] >= picture.height) return;
    raster::Raster cut;
    cut.width = std::min(part[2], picture.width - part[0]), cut.height = std::min(part[3], picture.height - part[1]);
    cut.tainted = picture.tainted;
    if (cut.empty() || picture.rgba.size() < static_cast<size_t>(picture.width) * picture.height * 4) return;
    cut.rgba.resize(static_cast<size_t>(cut.width) * cut.height * 4);
    for (uint32_t y = 0; y < cut.height; ++y)
        std::memcpy(&cut.rgba[static_cast<size_t>(y) * cut.width * 4],
                    &picture.rgba[(static_cast<size_t>(part[1] + y) * picture.width + part[0]) * 4], static_cast<size_t>(cut.width) * 4);
    imageWith(cut, to.after(Matrix::translate(static_cast<float>(part[0]), static_cast<float>(part[1]))), opacity, nullptr);
}

Matrix Painter::imageTo(const raster::Raster& picture, float x, float y, float w, float h) const {
    return states_.back().ctm.after(Matrix::translate(x, y).after(
        Matrix::scaling(w / static_cast<float>(picture.width), h / static_cast<float>(picture.height))));
}

void Painter::imageWith(const raster::Raster& picture, const Matrix& to, float opacity, const raster::Color* tint) {
    const State& st = states_.back();
    if (!st.mask) {
        target().drawRaster(picture, to, opacity, tint);
        return;
    }
    Canvas drawn(width_, height_);
    drawn.drawRaster(picture, to, opacity, tint);
    target().composite(drawn, 1.0f, st.mask.get());
}

void Painter::clear() {
    if (drawing_) {
        drawing_->ops_.push_back({.kind = Drawing::Op::Kind::Clear});
        return;
    }
    target().clearRect(0, 0, static_cast<int>(width_), static_cast<int>(height_));
}

// ── a drawing, by the processor ──

void Drawing::play(Canvas& canvas) const {
    Painter p(canvas, 1);
    for (const Op& op : ops_) switch (op.kind) {
        case Op::Kind::Fill: p.fillWith(op.contours, op.even_odd, op.paint); break;
        case Op::Kind::Pattern:
            if (op.picture) p.patternWith(op.contours, op.even_odd, *op.picture, op.matrix);
            break;
        case Op::Kind::Image:
            if (op.picture && op.part[2]) p.partWith(*op.picture, op.part, op.matrix, op.opacity);
            else if (op.picture) p.imageWith(*op.picture, op.matrix, op.opacity, op.tint ? &*op.tint : nullptr);
            break;
        case Op::Kind::Clip:
            p.states_.push_back(p.states_.back());
            p.narrow(op.contours, op.even_odd);
            break;
        case Op::Kind::Unclip:
            for (uint32_t i = 0; i < op.count && p.states_.size() > 1; ++i) p.states_.pop_back();
            break;
        case Op::Kind::BeginLayer: p.beginLayer(op.opacity); break;
        case Op::Kind::EndLayer: p.endLayer(); break;
        case Op::Kind::Clear: p.clear(); break;
    }
}

}  // namespace fbx::x2d
