// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/app.hpp"

#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>

#include "core/actions.hpp"
#include "tui/model.hpp"
#include "tui/model_proc.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef RGB  // wingdi macro shadows ftxui::Color::RGB

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace ring0::tui {

using namespace ftxui;

namespace {

constexpr int kPidW = 7, kCpuW = 7, kMemW = 11, kDiskW = 11, kNetW = 11, kGpuW = 7;

std::string rpad(const std::string& s, int w)
{
    const int n = static_cast<int>(s.size());
    return n >= w ? s : std::string(static_cast<std::size_t>(w - n), ' ') + s;
}

// The sample can be a second old. When the live creation time is readable it
// must still match; when it is not, the sample check alone decides.
bool still_live(const ProcRow& row)
{
    if (row.create_time == 0) return true;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, row.pid);
    if (!h) return GetLastError() != ERROR_INVALID_PARAMETER;  // no such pid
    FILETIME created{}, exited{}, kernel{}, user{};
    const BOOL ok = GetProcessTimes(h, &created, &exited, &kernel, &user);
    DWORD code = 0;
    const bool running = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    if (!ok) return running;
    const std::uint64_t ct = (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    return running && ct == row.create_time;
}

class Processes : public ComponentBase {
public:
    explicit Processes(AppState& st) : st_(st) {}

    Element OnRender() override
    {
        refresh();

        auto head = [&](const char* label, ProcSort col, int w, bool left) {
            std::string t = label;
            if (sort_ == col) t += (col == ProcSort::Name || col == ProcSort::Pid) ? "\xe2\x96\xb2" : "\xe2\x96\xbc";
            Element e = left ? text(std::move(t)) : text(rpad(t, w));
            if (!left) e = std::move(e) | size(WIDTH, EQUAL, w);
            else e = std::move(e) | flex_shrink;
            if (sort_ == col) e = std::move(e) | bold | color(accent(st_));
            return e;
        };

        Element header = hbox({
            head("name", ProcSort::Name, 0, true),
            filler(),
            head("pid", ProcSort::Pid, kPidW, false),
            head("cpu", ProcSort::Cpu, kCpuW, false),
            head("mem", ProcSort::Memory, kMemW, false),
            head("disk", ProcSort::Disk, kDiskW, false),
            head("net", ProcSort::Net, kNetW, false),
            head("gpu", ProcSort::Gpu, kGpuW, false),
        });

        Elements lines;
        lines.reserve(rows_.size());
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const ProcRow& r = rows_[i];
            Element line = hbox({
                text(fit(r.name, 48)) | flex_shrink,
                filler(),
                text(rpad(std::to_string(r.pid), kPidW)) | size(WIDTH, EQUAL, kPidW),
                text(rpad(pct(r.cpu), kCpuW)) | size(WIDTH, EQUAL, kCpuW),
                text(rpad(bytes(r.mem), kMemW)) | size(WIDTH, EQUAL, kMemW),
                text(rpad(rate(r.disk_bps), kDiskW)) | size(WIDTH, EQUAL, kDiskW),
                text(rpad(rate(r.net_bps), kNetW)) | size(WIDTH, EQUAL, kNetW),
                text(rpad(pct(r.gpu), kGpuW)) | size(WIDTH, EQUAL, kGpuW),
            });
            if (i == sel_) line = std::move(line) | inverted | focus;
            lines.push_back(std::move(line));
        }

        Element filter_line;
        if (filtering_) filter_line = text("/ " + filter_ + "_") | bold | color(accent(st_));
        else if (!filter_.empty()) filter_line = text("/ " + filter_) | color(accent(st_));
        else filter_line = text("/ filter   s sort   k end process") | dim;

        Element body = lines.empty() ? (text(filter_.empty() ? "no data" : "no matches") | dim | center | flex)
                                     : (vbox(std::move(lines)) | vscroll_indicator | yframe | flex);
        return vbox({
            std::move(filter_line),
            std::move(header),
            separator(),
            std::move(body) | reflect(box_),
        });
    }

    bool OnEvent(Event e) override
    {
        if (e == Event::Custom) return false;
        // Keys can arrive in a burst before the next render (a paste, or one SSH
        // read), so act on the rows the current filter and sort produce now.
        refresh();

        if (filtering_) {
            if (e == Event::Escape || e == Event::Return) { filtering_ = false; return true; }
            if (e == Event::Backspace) { pop_char(); return true; }
            if (e.is_character()) { filter_ += e.character(); sel_ = 0; have_pid_ = false; return true; }
            // Navigation keys still work while typing; everything else is swallowed.
        } else {
            if (e == Event::Character('/')) { filtering_ = true; return true; }
            if (e == Event::Character('s')) { sort_ = next(sort_); return true; }
            if (e == Event::Character('k')) { ask_end(); return true; }
        }

        const std::size_t n = rows_.size();
        const std::size_t page = static_cast<std::size_t>(std::max(1, box_.y_max - box_.y_min + 1));
        if (e == Event::ArrowDown) { sel_ = clamp_selection(sel_ + 1, n); remember(); return true; }
        if (e == Event::ArrowUp)   { sel_ = sel_ > 0 ? sel_ - 1 : 0; remember(); return true; }
        if (e == Event::PageDown)  { sel_ = clamp_selection(sel_ + page, n); remember(); return true; }
        if (e == Event::PageUp)    { sel_ = sel_ > page ? sel_ - page : 0; remember(); return true; }
        if (e == Event::Home)      { sel_ = 0; remember(); return true; }
        if (e == Event::End)       { sel_ = clamp_selection(n, n); remember(); return true; }
        return filtering_;
    }

    bool Focusable() const override { return true; }

private:
    // Drops the last code point, not the last byte.
    void pop_char()
    {
        while (!filter_.empty()) {
            const unsigned char c = static_cast<unsigned char>(filter_.back());
            filter_.pop_back();
            if ((c & 0xC0) != 0x80) break;
        }
        sel_ = 0;
        have_pid_ = false;
    }

    void refresh()
    {
        rows_.clear();
        if (const auto snap = st_.history.latest()) rows_ = proc_rows(*snap, sort_, filter_);
        // Rows re-sort every sample, so the highlight follows the pid.
        sel_ = have_pid_ ? index_of_pid(rows_, sel_pid_, sel_) : clamp_selection(sel_, rows_.size());
        remember();
    }

    void remember()
    {
        have_pid_ = !rows_.empty();
        if (have_pid_) sel_pid_ = rows_[sel_].pid;
    }

    void ask_end()
    {
        if (rows_.empty()) return;
        const ProcRow row = rows_[index_of_pid(rows_, sel_pid_, sel_)];
        AppState* st = &st_;
        st_.pending_prompt = end_prompt(row);
        st_.pending = [st, row] {
            // The prompt can sit open indefinitely. terminate_process takes only a
            // pid, so confirm right before the call that the pid still names the
            // process the user saw, both in the latest sample and live.
            const auto snap = st->history.latest();
            if (!snap || !same_process(*snap, row.pid, row.create_time) || !still_live(row)) {
                st->status = row.name + " already exited";
                return;
            }
            const auto r = terminate_process(row.pid);
            st->status = r ? "ended " + row.name : utf8(r.error());
        };
    }

    AppState& st_;
    ProcSort sort_ = ProcSort::Cpu;
    std::string filter_;
    bool filtering_ = false;
    std::size_t sel_ = 0;
    std::uint32_t sel_pid_ = 0;
    bool have_pid_ = false;
    std::vector<ProcRow> rows_;
    Box box_;
};

} // namespace

Component make_processes(AppState& st)
{
    return std::make_shared<Processes>(st);
}

} // namespace ring0::tui
