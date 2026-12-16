// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/snapshot.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ring0::tui {

// Fractions of phys_total. modified is carved out of in-use memory for display.
struct MemSegments {
    double in_use = 0, modified = 0, standby = 0, free = 0;
};

// in_use = phys_total - standby - modified - free_list, clamped at 0. All zero
// when phys_total is 0.
MemSegments mem_segments(const Memory& m);

struct GpuProcRow {
    std::string name;
    float pct = 0;
    std::uint64_t vram = 0;
};

// Top n processes by gpu_pct, or by gpu_dedicated when by_vram. Rows with
// nothing to show are kept only if they rank; an empty process list gives {}.
std::vector<GpuProcRow> gpu_top(const Snapshot& s, bool by_vram, std::size_t n);

// Engines worth a row when the screen is short: every engine at 0.5% or more,
// plus the 3D engine always. `idle` counts the rest, shown as one summary line.
struct EngineView {
    std::vector<GpuEngine> shown;
    std::size_t idle = 0;
};
EngineView busy_engines(const std::vector<GpuEngine>& engines);

// One float per snapshot, oldest first, for sparklines.
std::vector<float> series(const std::vector<SnapshotPtr>& h,
                          std::function<float(const Snapshot&)> f);

} // namespace ring0::tui
