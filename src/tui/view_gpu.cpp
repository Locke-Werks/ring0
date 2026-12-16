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

Element bar(float pct_value, int cols, Color c)
{
    // Clamp in float before the cast: casting NaN or an out-of-range value to int is UB.
    float f = pct_value / 100.f * static_cast<float>(cols) + 0.5f;
    if (!(f > 0.f)) f = 0.f;
    if (f > static_cast<float>(cols)) f = static_cast<float>(cols);
    const int filled = static_cast<int>(f);
    std::string on, off;
    for (int i = 0; i < filled; ++i) on += "\xe2\x96\x88";
    for (int i = filled; i < cols; ++i) off += "\xe2\x96\x91";
    return hbox({text(on) | color(c), text(off) | dim});
}

Element mem_line(const char* label, std::uint64_t used, std::uint64_t total)
{
    return hbox({text(label) | dim, text(bytes(used) + " / " + bytes(total))});
}

Element proc_table(const char* title, const std::vector<GpuProcRow>& rows, bool by_vram)
{
    Elements r;
    r.push_back(text(title) | bold);
    if (rows.empty()) r.push_back(text("-") | dim);
    for (const GpuProcRow& p : rows) {
        const std::string val = by_vram ? bytes(p.vram) : pct(p.pct);
        r.push_back(hbox({text(fit(p.name, 24)) | size(WIDTH, GREATER_THAN, 24) | flex,
                          text(" " + val)}));
    }
    return vbox(std::move(r)) | flex;
}

} // namespace

Component make_gpu(AppState& st)
{
    return Renderer([&st] {
        SnapshotPtr snap = st.history.latest();
        if (!snap) return text("waiting for first sample") | center | flex;
        if (snap->gpus.empty()) return text("no GPU data") | center | flex;

        const int width = Terminal::Size().dimx;
        const int cols = std::clamp(width - 30, 8, 60);
        const Color c = accent(st);

        std::vector<GpuProcRow> top_util = gpu_top(*snap, false, 5);
        std::vector<GpuProcRow> top_vram = gpu_top(*snap, true, 5);
        const auto table_h = [](const std::vector<GpuProcRow>& r) { return 1 + std::max<int>(1, static_cast<int>(r.size())); };
        const int tables = width >= 100 ? std::max(table_h(top_util), table_h(top_vram))
                                        : table_h(top_util) + table_h(top_vram);
        // Tab bar, two separators and the status line belong to the app; two
        // more rows are this view's border.
        int needed = tables + 4 + 2;
        for (const Gpu& g : snap->gpus) needed += 5 + static_cast<int>(g.engines.size());
        // Too tall for the terminal: idle engines collapse to one line so the
        // VRAM lines and the top lists stay on screen, and the lists drop to
        // three rows each.
        const bool compact = needed > Terminal::Size().dimy;
        if (compact) {
            if (top_util.size() > 3) top_util.resize(3);
            if (top_vram.size() > 3) top_vram.resize(3);
        }

        Elements rows;
        for (std::size_t gi = 0; gi < snap->gpus.size(); ++gi) {
            const Gpu& g = snap->gpus[gi];
            Elements head{text(fit(utf8(g.name), 40)) | bold, filler()};
            if (g.temp_c >= 0) {
                char buf[16];
                std::snprintf(buf, sizeof buf, "%.0fC", static_cast<double>(g.temp_c));
                head.push_back(text(buf));
            }
            rows.push_back(hbox(std::move(head)));
            EngineView ev;
            if (compact) ev = busy_engines(g.engines);
            else ev.shown = g.engines;
            for (const GpuEngine& e : ev.shown) {
                rows.push_back(hbox({text(fit(utf8(e.name), 14)) | size(WIDTH, EQUAL, 15) | dim,
                                     bar(e.pct, cols, c), text(" " + pct(e.pct))}));
            }
            if (ev.idle > 0) rows.push_back(text("+" + std::to_string(ev.idle) + " idle engines") | dim);
            rows.push_back(mem_line("dedicated ", g.dedicated_used, g.dedicated_total));
            rows.push_back(mem_line("shared    ", g.shared_used, g.shared_total));

            // The sparkline follows the adapter's own history entry.
            const std::vector<float> util = series(st.history.tail(60), [gi](const Snapshot& s) {
                return gi < s.gpus.size() ? s.gpus[gi].total_pct : 0.f;
            });
            rows.push_back(hbox({text("util 60 s  ") | dim,
                                 text(sparkline(util, 100.f, static_cast<std::size_t>(cols))) | color(c),
                                 text(" " + pct(g.total_pct))}));
            rows.push_back(separator());
        }

        const Element by_util = proc_table("Top by utilisation", top_util, false);
        const Element by_vram = proc_table("Top by VRAM", top_vram, true);
        if (width >= 100)
            rows.push_back(hbox({by_util, text("  "), by_vram}));
        else {
            rows.push_back(by_util);
            rows.push_back(by_vram);
        }
        return vbox(std::move(rows)) | border | flex;
    });
}

} // namespace ring0::tui
