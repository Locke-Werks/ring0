// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/model_svc.hpp"

#include "tui/model.hpp"

#include <algorithm>
#include <cctype>
#include <unordered_map>

namespace ring0::tui {

namespace {

std::string lower(std::string_view s)
{
    std::string o(s);
    for (auto& c : o) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

} // namespace

std::string state_name(std::uint32_t state)
{
    switch (state) {
    case 1: return "stopped";
    case 2: return "starting";
    case 3: return "stopping";
    case 4: return "running";
    case 5: return "resuming";
    case 6: return "pausing";
    case 7: return "paused";
    default: return "?";
    }
}

std::string start_name(svc::Start s)
{
    switch (s) {
    case svc::Start::Boot: return "boot";
    case svc::Start::System: return "system";
    case svc::Start::Auto: return "auto";
    case svc::Start::AutoDelayed: return "auto (delayed)";
    case svc::Start::Manual: return "manual";
    case svc::Start::Disabled: return "disabled";
    }
    return "?";
}

std::vector<SvcRow> svc_rows(const std::vector<svc::Info>& cfg, const std::vector<svc::Status>& live,
                             std::string_view filter)
{
    std::unordered_map<std::wstring, const svc::Status*> by_name;
    by_name.reserve(live.size());
    for (const auto& s : live) by_name[s.name] = &s;

    const std::string needle = lower(filter);
    std::vector<SvcRow> rows;
    rows.reserve(cfg.size());
    for (const auto& i : cfg) {
        SvcRow r;
        r.key = i.name;
        r.name = utf8(i.name);
        r.display = utf8(i.display);
        std::uint32_t state = i.state;
        r.pid = i.pid;
        if (const auto it = by_name.find(i.name); it != by_name.end()) {
            state = it->second->state;
            r.pid = it->second->pid;
        }
        r.state = state_name(state);
        r.start = start_name(i.start);
        if (!needle.empty() && lower(r.name).find(needle) == std::string::npos &&
            lower(r.display).find(needle) == std::string::npos)
            continue;
        rows.push_back(std::move(r));
    }
    std::sort(rows.begin(), rows.end(), [](const SvcRow& a, const SvcRow& b) {
        const std::string la = lower(a.display), lb = lower(b.display);
        if (la != lb) return la < lb;
        return a.name < b.name;
    });
    return rows;
}

std::string svc_prompt(SvcOp op, const SvcRow& row, const std::vector<std::wstring>& running_dependents)
{
    const char* verb = op == SvcOp::Start ? "Start" : op == SvcOp::Stop ? "Stop" : "Restart";
    std::string p = std::string(verb) + " " + row.display;
    if (!running_dependents.empty()) {
        p += " and its running dependents: ";
        for (std::size_t i = 0; i < running_dependents.size(); ++i) {
            if (i) p += ", ";
            p += utf8(running_dependents[i]);
        }
    }
    return p + "? y/n";
}

} // namespace ring0::tui
