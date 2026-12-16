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
    const int filled = std::clamp(static_cast<int>(pct_value / 100.f * static_cast<float>(cols) + 0.5f), 0, cols);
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
            for (const GpuEngine& e : g.engines) {
                rows.push_back(hbox({text(fit(utf8(e.name), 14)) | size(WIDTH, EQUAL, 15) | dim,
                                     bar(e.pct, cols, c), text(" " + pct(e.pct))}));
            }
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

        const Element by_util = proc_table("Top by utilisation", gpu_top(*snap, false, 5), false);
        const Element by_vram = proc_table("Top by VRAM", gpu_top(*snap, true, 5), true);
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
