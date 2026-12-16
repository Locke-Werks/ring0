// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/model_mem.hpp"

#include "tui/model.hpp"

#include <algorithm>

namespace ring0::tui {

MemSegments mem_segments(const Memory& m)
{
    MemSegments s;
    if (m.phys_total == 0) return s;
    const double total = static_cast<double>(m.phys_total);
    const std::uint64_t others = m.standby + m.modified + m.free_list;
    const std::uint64_t in_use = m.phys_total > others ? m.phys_total - others : 0;
    s.in_use = static_cast<double>(in_use) / total;
    s.modified = static_cast<double>(m.modified) / total;
    s.standby = static_cast<double>(m.standby) / total;
    s.free = static_cast<double>(m.free_list) / total;
    return s;
}

std::vector<GpuProcRow> gpu_top(const Snapshot& s, bool by_vram, std::size_t n)
{
    std::vector<GpuProcRow> rows;
    rows.reserve(s.processes.size());
    for (const Process& p : s.processes)
        rows.push_back({utf8(p.image_name), p.gpu_pct, p.gpu_dedicated});
    auto cmp = [by_vram](const GpuProcRow& a, const GpuProcRow& b) {
        return by_vram ? a.vram > b.vram : a.pct > b.pct;
    };
    const std::size_t k = std::min(n, rows.size());
    std::partial_sort(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(k), rows.end(), cmp);
    rows.resize(k);
    return rows;
}

std::vector<float> series(const std::vector<SnapshotPtr>& h,
                          std::function<float(const Snapshot&)> f)
{
    std::vector<float> out;
    out.reserve(h.size());
    for (const SnapshotPtr& s : h)
        if (s) out.push_back(f(*s));
    return out;
}

EngineView busy_engines(const std::vector<GpuEngine>& engines)
{
    EngineView v;
    for (const GpuEngine& e : engines) {
        // A NaN pct fails the comparison and counts as idle.
        if (e.name == L"3D" || e.pct >= 0.5f) v.shown.push_back(e);
        else ++v.idle;
    }
    return v;
}

} // namespace ring0::tui
