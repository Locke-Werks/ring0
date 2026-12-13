// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/pulse_item.hpp"

#include <QSGGeometryNode>
#include <QSGVertexColorMaterial>

#include <algorithm>
#include <cmath>

namespace {

struct Rgba { float r, g, b, a; };

// info dim, notice, warning amber, error red, critical bright red
constexpr Rgba kLevel[5] = {
    {0.55f, 0.55f, 0.55f, 0.55f},
    {0.80f, 0.80f, 0.80f, 0.85f},
    {0.94f, 0.66f, 0.19f, 1.0f},
    {0.84f, 0.15f, 0.16f, 1.0f},
    {1.00f, 0.25f, 0.25f, 1.0f},
};

class Builder {
public:
    explicit Builder(std::vector<QSGGeometry::ColoredPoint2D>& v) : v_(v) {}
    void rect(float x0, float y0, float x1, float y1, Rgba c)
    {
        // Vertex color material expects premultiplied alpha.
        const auto ub = [](float f) { return uchar(std::clamp(f, 0.0f, 1.0f) * 255.0f + 0.5f); };
        const uchar r = ub(c.r * c.a), g = ub(c.g * c.a), b = ub(c.b * c.a), a = ub(c.a);
        const auto put = [&](float x, float y) {
            QSGGeometry::ColoredPoint2D p;
            p.set(x, y, r, g, b, a);
            v_.push_back(p);
        };
        put(x0, y0); put(x1, y0); put(x1, y1);
        put(x0, y0); put(x1, y1); put(x0, y1);
    }

private:
    std::vector<QSGGeometry::ColoredPoint2D>& v_;
};

} // namespace

PulseItem::PulseItem(QQuickItem* parent) : QQuickItem(parent)
{
    setFlag(ItemHasContents, true);
    setClip(true);
}

void PulseItem::setHue(const QColor& c) { if (c != hue_) { hue_ = c; emit hueChanged(); update(); } }
void PulseItem::setFrom(double v) { if (v != from_) { from_ = v; emit fromChanged(); update(); } }
void PulseItem::setTo(double v) { if (v != to_) { to_ = v; emit toChanged(); update(); } }
void PulseItem::setLaneCount(int n)
{
    n = std::max(1, n);
    if (n != lane_count_) { lane_count_ = n; emit laneCountChanged(); update(); }
}

void PulseItem::setMarks(const QVariantList& m)
{
    source_ = m;
    marks_.clear();
    marks_.reserve(std::size_t(m.size()));
    max_dur_ = 0;
    const QString kT = QStringLiteral("t"), kLane = QStringLiteral("lane"),
                  kLevelKey = QStringLiteral("level"), kDur = QStringLiteral("dur");
    for (qsizetype i = 0; i < m.size(); ++i) {
        const QVariantMap o = m[i].toMap();
        Mark k;
        k.t = o.value(kT).toDouble();
        k.lane = o.value(kLane).toInt();
        k.level = std::clamp(o.value(kLevelKey).toInt(), 0, 4);
        k.dur = std::max(0.0, o.value(kDur).toDouble());
        k.index = int(i);
        max_dur_ = std::max(max_dur_, k.dur);
        marks_.push_back(k);
    }
    std::stable_sort(marks_.begin(), marks_.end(), [](const Mark& a, const Mark& b) { return a.t < b.t; });
    emit marksChanged();
    update();
}

QVariant PulseItem::nearest(double x, double y, double maxPx) const
{
    const double w = width(), h = height();
    if (marks_.empty() || w <= 0 || h <= 0 || to_ <= from_) return {};
    const double ms_per_px = (to_ - from_) / w;
    const int lane = std::clamp(int(y / (h / lane_count_)), 0, lane_count_ - 1);
    const double t = from_ + x * ms_per_px;
    const double lo = t - maxPx * ms_per_px - max_dur_, hi = t + maxPx * ms_per_px;
    auto it = std::lower_bound(marks_.begin(), marks_.end(), lo, [](const Mark& m, double v) { return m.t < v; });
    const Mark* best = nullptr;
    double best_d = 1e300;
    int best_level = -1;
    for (; it != marks_.end() && it->t <= hi; ++it) {
        if (it->lane != lane) continue;
        // Distance to the bar for marks with a duration, to the tick otherwise.
        double dist = 0;
        if (t < it->t) dist = it->t - t;
        else if (t > it->t + it->dur) dist = t - (it->t + it->dur);
        dist /= ms_per_px;
        if (dist > maxPx) continue;
        // Within a pixel, prefer the more severe mark: that is what the column shows.
        if (dist < best_d - 1 || (std::abs(dist - best_d) <= 1 && it->level > best_level)) {
            best = &*it; best_d = dist; best_level = it->level;
        }
    }
    return best ? source_[best->index] : QVariant{};
}

int PulseItem::countBetween(double t0, double t1) const
{
    if (t1 < t0) std::swap(t0, t1);
    const auto cmp = [](const Mark& m, double v) { return m.t < v; };
    auto a = std::lower_bound(marks_.begin(), marks_.end(), t0, cmp);
    auto b = std::upper_bound(marks_.begin(), marks_.end(), t1, [](double v, const Mark& m) { return v < m.t; });
    return int(b - a);
}

void PulseItem::geometryChange(const QRectF& now, const QRectF& before)
{
    QQuickItem::geometryChange(now, before);
    if (now.size() != before.size()) update();
}

QSGNode* PulseItem::updatePaintNode(QSGNode* old, UpdatePaintNodeData*)
{
    auto* node = static_cast<QSGGeometryNode*>(old);
    if (!node) {
        node = new QSGGeometryNode;
        auto* geo = new QSGGeometry(QSGGeometry::defaultAttributes_ColoredPoint2D(), 0);
        geo->setDrawingMode(QSGGeometry::DrawTriangles);
        node->setGeometry(geo);
        node->setFlag(QSGNode::OwnsGeometry);
        node->setMaterial(new QSGVertexColorMaterial);
        node->setFlag(QSGNode::OwnsMaterial);
    }

    const int W = int(std::ceil(width()));
    const float h = float(height());
    std::vector<QSGGeometry::ColoredPoint2D> verts;
    if (W > 0 && h > 0 && to_ > from_) {
        const int L = lane_count_;
        const float lane_h = h / float(L);
        const double px_per_ms = double(W) / (to_ - from_);
        Builder b(verts);
        const Rgba hue{hue_.redF(), hue_.greenF(), hue_.blueF(), 1.0f};

        // Lane separators.
        for (int l = 1; l < L; ++l)
            b.rect(0, l * lane_h - 0.5f, float(W), l * lane_h + 0.5f, {0.15f, 0.15f, 0.15f, 1.0f});

        // Column bins: count and worst level per lane per pixel.
        std::vector<int> count(std::size_t(W) * L, 0);
        std::vector<signed char> worst(std::size_t(W) * L, -1);
        const double lo = from_ - max_dur_;
        auto it = std::lower_bound(marks_.begin(), marks_.end(), lo, [](const Mark& m, double v) { return m.t < v; });
        for (; it != marks_.end() && it->t <= to_; ++it) {
            if (it->lane < 0 || it->lane >= L) continue;
            const double x0 = (it->t - from_) * px_per_ms;
            const double x1 = (it->t + it->dur - from_) * px_per_ms;
            if (x1 < 0) continue;
            const float top = it->lane * lane_h;
            if (x1 - x0 >= 2.0) {
                // Long enough to read as a duration: draw the bar itself, thin and centred.
                Rgba c = kLevel[it->level];
                c.a *= 0.55f;
                b.rect(float(std::max(0.0, x0)), top + lane_h * 0.35f,
                       float(std::min(double(W), x1)), top + lane_h * 0.65f, c);
            }
            const int col = int(std::floor(x0));
            if (col < 0 || col >= W) continue;
            const std::size_t k = std::size_t(it->lane) * W + std::size_t(col);
            ++count[k];
            worst[k] = std::max(worst[k], static_cast<signed char>(it->level));
        }

        // Heat first so ticks draw over it. Log scale: 1 mark barely tints, a
        // thousand in a pixel glows fully.
        for (int l = 0; l < L; ++l) {
            const float top = l * lane_h;
            for (int x = 0; x < W; ++x) {
                const int n = count[std::size_t(l) * W + x];
                if (n < 2) continue;
                const float a = std::min(1.0f, float(std::log10(double(n))) / 3.0f) * 0.45f;
                b.rect(float(x), top + 1, float(x + 1), top + lane_h - 1, {hue.r, hue.g, hue.b, a});
            }
        }
        for (int l = 0; l < L; ++l) {
            const float top = l * lane_h;
            for (int x = 0; x < W; ++x) {
                const std::size_t k = std::size_t(l) * W + x;
                const int lv = worst[k];
                if (lv < 0) continue;
                // Busier columns stand taller, so density reads even in grey.
                const float frac = std::min(1.0f, 0.45f + float(std::log10(double(count[k]))) * 0.25f);
                const float th = (lane_h - 4) * frac;
                const float y0 = top + (lane_h - th) * 0.5f;
                if (lv == 4) {
                    Rgba g = kLevel[4];
                    g.a = 0.18f;
                    b.rect(float(x) - 3, top + 1, float(x) + 4, top + lane_h - 1, g);
                    g.a = 0.30f;
                    b.rect(float(x) - 1, top + 1, float(x) + 2, top + lane_h - 1, g);
                }
                b.rect(float(x), y0, float(x + 1), y0 + th, kLevel[lv]);
            }
        }
    }

    auto* geo = node->geometry();
    geo->allocate(int(verts.size()));
    if (!verts.empty())
        std::copy(verts.begin(), verts.end(), geo->vertexDataAsColoredPoint2D());
    node->markDirty(QSGNode::DirtyGeometry);
    return node;
}
