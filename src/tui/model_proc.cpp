// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/model_proc.hpp"

#include "tui/model.hpp"

#include <algorithm>
#include <cctype>

namespace ring0::tui {

namespace {

std::string lower(std::string_view s)
{
    std::string o(s);
    for (char& c : o) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

// Descending on `key`, then ascending pid.
template <class K>
bool by_desc(const ProcRow& a, const ProcRow& b, K key)
{
    const auto ka = key(a), kb = key(b);
    if (ka != kb) return ka > kb;
    return a.pid < b.pid;
}

} // namespace

ProcSort next(ProcSort s)
{
    return s == ProcSort::Pid ? ProcSort::Cpu : static_cast<ProcSort>(static_cast<int>(s) + 1);
}

std::vector<ProcRow> proc_rows(const Snapshot& s, ProcSort sort, std::string_view filter)
{
    const std::string needle = lower(filter);
    std::vector<ProcRow> rows;
    rows.reserve(s.processes.size());
    for (const Process& p : s.processes) {
        ProcRow r;
        r.pid = p.pid;
        r.create_time = p.create_time;
        r.name = utf8(p.image_name);
        if (!needle.empty() && lower(r.name).find(needle) == std::string::npos) continue;
        r.cpu = p.cpu_pct;
        r.gpu = p.gpu_pct;
        r.disk_bps = p.disk_bps;
        r.net_bps = p.net_bps;
        r.mem = p.private_bytes;
        rows.push_back(std::move(r));
    }

    std::sort(rows.begin(), rows.end(), [sort](const ProcRow& a, const ProcRow& b) {
        switch (sort) {
        case ProcSort::Cpu:    return by_desc(a, b, [](const ProcRow& r) { return r.cpu; });
        case ProcSort::Memory: return by_desc(a, b, [](const ProcRow& r) { return r.mem; });
        case ProcSort::Disk:   return by_desc(a, b, [](const ProcRow& r) { return r.disk_bps; });
        case ProcSort::Net:    return by_desc(a, b, [](const ProcRow& r) { return r.net_bps; });
        case ProcSort::Gpu:    return by_desc(a, b, [](const ProcRow& r) { return r.gpu; });
        case ProcSort::Name: {
            const std::string la = lower(a.name), lb = lower(b.name);
            if (la != lb) return la < lb;
            return a.pid < b.pid;
        }
        case ProcSort::Pid:    return a.pid < b.pid;
        }
        return a.pid < b.pid;
    });
    return rows;
}

std::size_t clamp_selection(std::size_t sel, std::size_t rows)
{
    if (rows == 0) return 0;
    return std::min(sel, rows - 1);
}

std::size_t index_of_pid(const std::vector<ProcRow>& rows, std::uint32_t pid, std::size_t fallback)
{
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (rows[i].pid == pid) return i;
    return clamp_selection(fallback, rows.size());
}

std::string end_prompt(const ProcRow& r)
{
    return "End " + r.name + " (pid " + std::to_string(r.pid) + ")? y/n";
}

bool same_process(const Snapshot& s, std::uint32_t pid, std::uint64_t create_time)
{
    for (const Process& p : s.processes)
        if (p.pid == pid) return p.create_time == create_time;
    return false;
}

} // namespace ring0::tui
