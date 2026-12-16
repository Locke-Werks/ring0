// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/app.hpp"
#include "tui/model.hpp"
#include "tui/model_mem.hpp"

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/terminal.hpp>

#include <algorithm>
#include <cstdio>
#include <string>

namespace ring0::tui {

using namespace ftxui;

namespace {

struct Seg {
    double frac;
    Color color;
};

// Stacked bar of `cols` cells; rounding leftovers go to the last segment so the
// bar is always exactly full width.
Element stacked_bar(const std::vector<Seg>& segs, int cols)
{
    Elements parts;
    int used = 0;
    for (std::size_t i = 0; i < segs.size(); ++i) {
        int n = (i + 1 == segs.size()) ? cols - used
                                       : static_cast<int>(segs[i].frac * cols + 0.5);
        n = std::clamp(n, 0, cols - used);
        used += n;
        if (n == 0) continue;
        std::string s;
        for (int k = 0; k < n; ++k) s += "\xe2\x96\x88"; // full block
        parts.push_back(text(s) | color(segs[i].color));
    }
    return hbox(std::move(parts));
}

Element legend(const char* label, Color c, std::uint64_t b)
{
    return hbox({text("\xe2\x96\xa0 ") | color(c), text(label) | dim,
                 text(" " + bytes(b))});
}

std::string pct_of(std::uint64_t part, std::uint64_t whole)
{
    if (whole == 0) return "0%";
    char buf[16];
    std::snprintf(buf, sizeof buf, "%.0f%%", 100.0 * static_cast<double>(part) / static_cast<double>(whole));
    return buf;
}

} // namespace

Component make_memory(AppState& st)
{
    return Renderer([&st] {
        SnapshotPtr snap = st.history.latest();
        if (!snap) return text("waiting for first sample") | center | flex;
        const Memory& m = snap->memory;
        if (m.phys_total == 0) return text("no memory data") | center | flex;

        const int cols = std::clamp(Terminal::Size().dimx - 4, 10, 120);
        const MemSegments seg = mem_segments(m);
        const Color in_use_c = accent(st);

        const std::uint64_t modified = m.modified, standby = m.standby, free_b = m.free_list;
        const std::uint64_t others = modified + standby + free_b;
        const std::uint64_t in_use = m.phys_total > others ? m.phys_total - others : 0;

        Elements rows;
        rows.push_back(hbox({text("Physical memory ") | bold,
                             text(bytes(m.phys_total - m.phys_avail) + " / " + bytes(m.phys_total)
                                  + "  (" + pct_of(m.phys_total - m.phys_avail, m.phys_total) + ")")}));
        rows.push_back(stacked_bar({{seg.in_use, in_use_c},
                                    {seg.modified, Color::Yellow},
                                    {seg.standby, Color::Blue},
                                    {seg.free, Color::GrayDark}}, cols));
        rows.push_back(hbox({legend("in use", in_use_c, in_use), text("   "),
                             legend("modified", Color::Yellow, modified), text("   "),
                             legend("standby", Color::Blue, standby), text("   "),
                             legend("free", Color::GrayDark, free_b)}));
        rows.push_back(separator());
        rows.push_back(hbox({text("Commit        ") | dim,
                             text(bytes(m.commit_used) + " / " + bytes(m.commit_limit) + "  ("
                                  + pct_of(m.commit_used, m.commit_limit) + ")")}));
        rows.push_back(hbox({text("Cached        ") | dim, text(bytes(m.cached))}));
        rows.push_back(hbox({text("Paged pool    ") | dim, text(bytes(m.paged_pool))}));
        rows.push_back(hbox({text("Nonpaged pool ") | dim, text(bytes(m.nonpaged_pool))}));

        // In-use history over the last minute, scaled to total RAM.
        const std::vector<float> in_use_series = series(st.history.tail(60), [](const Snapshot& s) {
            const Memory& mm = s.memory;
            const std::uint64_t o = mm.standby + mm.modified + mm.free_list;
            return static_cast<float>(mm.phys_total > o ? mm.phys_total - o : 0);
        });
        const std::size_t spark_cols = static_cast<std::size_t>(std::clamp(cols - 16, 8, 60));
        rows.push_back(separator());
        rows.push_back(hbox({text("in use, 60 s  ") | dim,
                             text(sparkline(in_use_series, static_cast<float>(m.phys_total), spark_cols))
                                 | color(in_use_c)}));

        if (!m.dimm_temps_c.empty()) {
            std::string t = "DIMM temp     ";
            Elements temps;
            for (float c : m.dimm_temps_c) {
                char buf[16];
                std::snprintf(buf, sizeof buf, " %.0fC", static_cast<double>(c));
                temps.push_back(text(buf));
            }
            rows.push_back(hbox({text(t) | dim, hbox(std::move(temps))}));
        }
        return vbox(std::move(rows)) | border | flex;
    });
}

} // namespace ring0::tui
