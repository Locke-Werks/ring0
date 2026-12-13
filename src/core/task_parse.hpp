// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cwctype>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Task Scheduler logic that needs no COM: result-code text, trigger wording,
// persistence heuristics and run correlation from Operational-log events. Kept
// free of Windows headers so it can be tested on plain fixtures.

namespace ring0::tasks {

// ---- strings ---------------------------------------------------------------

inline std::wstring lower(std::wstring_view s) {
    std::wstring r(s);
    for (auto& c : r) c = static_cast<wchar_t>(std::towlower(c));
    return r;
}

inline bool icontains(std::wstring_view hay, std::wstring_view needle) {
    return lower(hay).find(lower(needle)) != std::wstring::npos;
}

inline bool istarts_with(std::wstring_view s, std::wstring_view prefix) {
    return s.size() >= prefix.size() && lower(s.substr(0, prefix.size())) == lower(prefix);
}

inline std::wstring_view file_name(std::wstring_view p) {
    auto pos = p.find_last_of(L"\\/");
    return pos == std::wstring_view::npos ? p : p.substr(pos + 1);
}

// ---- result codes ----------------------------------------------------------

// Task-specific codes from schedule.h / winerror.h. FormatMessage knows none of
// these, and they are exactly the ones the last-result column shows most.
inline std::optional<std::wstring_view> sched_code_text(std::uint32_t code) {
    switch (code) {
    case 0x00041300: return L"task is ready to run";
    case 0x00041301: return L"task is running";
    case 0x00041302: return L"task is disabled";
    case 0x00041303: return L"task has not run yet";
    case 0x00041304: return L"no more runs scheduled";
    case 0x00041305: return L"task properties are incomplete";
    case 0x00041306: return L"task was terminated by the user";
    case 0x00041307: return L"no triggers, or existing triggers are disabled";
    case 0x00041308: return L"event triggers have no set run times";
    case 0x0004131B: return L"task registered, but not all triggers will start it";
    case 0x0004131C: return L"task registered, but some triggers are disabled";
    case 0x00041325: return L"task is queued";
    case 0x80041309: return L"trigger not found";
    case 0x8004130A: return L"required task properties are missing";
    case 0x8004130B: return L"no running instance of the task";
    case 0x8004130C: return L"task scheduler service is not installed";
    case 0x8004130D: return L"task object could not be opened";
    case 0x8004130E: return L"object is not a valid task";
    case 0x8004130F: return L"account information could not be set";
    case 0x80041310: return L"no account information for the task";
    case 0x80041311: return L"corrupt account information";
    case 0x80041312: return L"task scheduler service is not running";
    case 0x80041313: return L"task xml contains an unexpected node";
    case 0x80041314: return L"task xml namespace error";
    case 0x80041315: return L"task scheduler service is not available";
    case 0x80041316: return L"task xml contains a value in the wrong format";
    case 0x80041317: return L"task xml is missing a required element";
    case 0x80041318: return L"task xml is malformed";
    case 0x80041319: return L"task xml contains an element out of range";
    case 0x8004131A: return L"task xml contains a value that is too large";
    case 0x8004131D: return L"task image is corrupt or tampered with";
    case 0x8004131E: return L"task instance limit reached";
    case 0x8004131F: return L"an instance is already running";
    case 0x80041320: return L"task will not run on batteries";
    case 0x80041321: return L"task image is corrupt";
    case 0x80041322: return L"task scheduler service is disabled";
    case 0x80041323: return L"task scheduler service is too busy";
    case 0x80041324: return L"task attempted to run, but has no triggers that apply";
    case 0x80041326: return L"task is disabled";
    case 0x80041327: return L"task properties are not compatible with earlier windows";
    case 0x80041328: return L"task settings do not allow running on demand";
    case 0x8004132A: return L"the task was stopped because it ran too long";
    case 0x8004132B: return L"the task did not run because it was outside its time window";
    case 0x8004132C: return L"the task was deleted while running";
    case 0x800710E0: return L"operator or administrator refused the request";
    case 0xC000013A: return L"terminated with ctrl+c";
    case 0xC0000005: return L"access violation (crash)";
    case 0xC0000142: return L"dll initialization failed";
    case 0xC0000409: return L"stack buffer overrun (crash)";
    case 0x00000001: return L"exit code 1 (generic failure)";
    case 0x00000002: return L"exit code 2 (often file not found)";
    default: return std::nullopt;
    }
}

inline std::wstring hex_code(std::uint32_t code) { return std::format(L"0x{:08X}", code); }

// system_text is what FormatMessage produced, possibly empty. The table wins
// because FormatMessage gives misleading text for small exit codes ("incorrect
// function" for 1), which are program exit codes, not Win32 errors.
inline std::wstring result_text(std::uint32_t code, std::wstring_view system_text) {
    if (code == 0) return L"success";
    if (auto t = sched_code_text(code)) return std::wstring(*t);
    std::wstring s(system_text);
    while (!s.empty() && (s.back() == L'\r' || s.back() == L'\n' || s.back() == L' ' || s.back() == L'.'))
        s.pop_back();
    if (!s.empty()) {
        // The UI is lowercase; system text is a sentence.
        s[0] = static_cast<wchar_t>(std::towlower(s[0]));
        return s;
    }
    if (code < 0x10000) return std::format(L"exit code {}", code);
    return hex_code(code);
}

// A last result that is a status rather than a failure.
inline bool result_is_ok(std::uint32_t code) {
    return code == 0 || (code >= 0x00041300 && code <= 0x00041325) || code == 0x8004130B;
}

// ---- durations and triggers ------------------------------------------------

// ISO 8601 duration ("PT1H30M", "P1D", "PT5M") to seconds; nullopt if empty or bad.
inline std::optional<std::int64_t> parse_iso_duration(std::wstring_view s) {
    if (s.size() < 2 || (s[0] != L'P' && s[0] != L'p')) return std::nullopt;
    std::int64_t total = 0, num = 0;
    bool time = false, any = false, have_num = false;
    for (std::size_t i = 1; i < s.size(); ++i) {
        wchar_t c = static_cast<wchar_t>(std::towupper(s[i]));
        if (c >= L'0' && c <= L'9') { num = num * 10 + (c - L'0'); have_num = true; continue; }
        if (c == L'T') { time = true; continue; }
        if (c == L'.') {  // fractional seconds: skip digits
            while (i + 1 < s.size() && s[i + 1] >= L'0' && s[i + 1] <= L'9') ++i;
            continue;
        }
        if (!have_num) return std::nullopt;
        std::int64_t mul = 0;
        if (!time) {
            if (c == L'Y') mul = 365 * 86400; else if (c == L'M') mul = 30 * 86400;
            else if (c == L'W') mul = 7 * 86400; else if (c == L'D') mul = 86400;
        } else {
            if (c == L'H') mul = 3600; else if (c == L'M') mul = 60; else if (c == L'S') mul = 1;
        }
        if (!mul) return std::nullopt;
        total += num * mul;
        num = 0; have_num = false; any = true;
    }
    if (!any || have_num) return std::nullopt;
    return total;
}

inline std::wstring short_duration(std::int64_t sec) {
    if (sec <= 0) return L"0s";
    if (sec % 86400 == 0) return std::format(L"{}d", sec / 86400);
    if (sec % 3600 == 0) return std::format(L"{}h", sec / 3600);
    if (sec % 60 == 0) return std::format(L"{}m", sec / 60);
    if (sec < 60) return std::format(L"{}s", sec);
    return std::format(L"{}m {}s", sec / 60, sec % 60);
}

enum class TriggerKind { Event, Time, Daily, Weekly, Monthly, MonthlyDow, Idle, Registration, Boot, Logon, Session, Custom };

struct TriggerSpec {
    TriggerKind kind = TriggerKind::Time;
    bool enabled = true;
    std::wstring start;              // "YYYY-MM-DDTHH:MM:SS[...]" local
    int days_interval = 1;           // daily
    int weeks_interval = 1;          // weekly
    std::uint32_t days_of_week = 0;  // bit 0 sunday .. bit 6 saturday
    std::wstring user;               // logon
    std::wstring delay;              // ISO duration
    std::wstring repetition;         // ISO duration
    std::wstring repetition_span;    // ISO duration; empty = indefinitely
    int session_change = 0;          // TASK_SESSION_STATE_CHANGE_TYPE
};

// The lane a trigger belongs to on the week-ahead strip.
inline std::wstring_view trigger_lane(TriggerKind k) {
    switch (k) {
    case TriggerKind::Time: case TriggerKind::Daily: case TriggerKind::Weekly:
    case TriggerKind::Monthly: case TriggerKind::MonthlyDow: return L"time";
    case TriggerKind::Boot: return L"boot";
    case TriggerKind::Logon: return L"logon";
    case TriggerKind::Idle: return L"idle";
    case TriggerKind::Event: return L"event";
    case TriggerKind::Session: return L"session";
    case TriggerKind::Registration: return L"registration";
    case TriggerKind::Custom: return L"custom";
    }
    return L"custom";
}

inline std::wstring clock_of(std::wstring_view start) {
    return start.size() >= 16 ? std::wstring(start.substr(11, 5)) : std::wstring{};
}

inline std::wstring days_text(std::uint32_t mask) {
    static constexpr std::wstring_view names[] = {L"sun", L"mon", L"tue", L"wed", L"thu", L"fri", L"sat"};
    if ((mask & 0x7F) == 0x7F) return L"every day";
    if ((mask & 0x7F) == 0x3E) return L"weekdays";
    if ((mask & 0x7F) == 0x41) return L"weekends";
    std::wstring r;
    for (int i = 0; i < 7; ++i)
        if (mask & (1u << i)) { if (!r.empty()) r += L", "; r += names[i]; }
    return r;
}

inline std::wstring describe_trigger(const TriggerSpec& t) {
    std::wstring s;
    const std::wstring at = clock_of(t.start);
    switch (t.kind) {
    case TriggerKind::Time:
        s = t.start.size() >= 16 ? std::format(L"once at {} {}", t.start.substr(0, 10), at) : L"once";
        break;
    case TriggerKind::Daily:
        s = t.days_interval > 1 ? std::format(L"every {} days", t.days_interval) : L"daily";
        if (!at.empty()) s += L" at " + at;
        break;
    case TriggerKind::Weekly:
        s = t.weeks_interval > 1 ? std::format(L"every {} weeks", t.weeks_interval) : L"weekly";
        if (t.days_of_week) s += L" on " + days_text(t.days_of_week);
        if (!at.empty()) s += L" at " + at;
        break;
    case TriggerKind::Monthly: s = L"monthly"; if (!at.empty()) s += L" at " + at; break;
    case TriggerKind::MonthlyDow: s = L"monthly by weekday"; if (!at.empty()) s += L" at " + at; break;
    case TriggerKind::Idle: s = L"on idle"; break;
    case TriggerKind::Registration: s = L"when registered"; break;
    case TriggerKind::Boot: s = L"at boot"; break;
    case TriggerKind::Logon: s = t.user.empty() ? L"at logon of any user" : L"at logon of " + t.user; break;
    case TriggerKind::Session: {
        static constexpr std::wstring_view what[] = {L"", L"console connect", L"console disconnect",
            L"remote connect", L"remote disconnect", L"", L"", L"session lock", L"session unlock"};
        auto i = static_cast<std::size_t>(t.session_change);
        s = L"on " + std::wstring(i < std::size(what) && !what[i].empty() ? what[i] : L"session change");
        break;
    }
    case TriggerKind::Event: s = L"on event"; break;
    case TriggerKind::Custom: s = L"custom trigger"; break;
    }
    if (auto d = parse_iso_duration(t.delay); d && *d > 0) s += L", " + short_duration(*d) + L" delay";
    if (auto r = parse_iso_duration(t.repetition); r && *r > 0) {
        s += L", repeat every " + short_duration(*r);
        if (auto span = parse_iso_duration(t.repetition_span); span && *span > 0) s += L" for " + short_duration(*span);
    }
    if (!t.enabled) s += L" (disabled)";
    return s;
}

// ---- persistence lens -----------------------------------------------------

enum class Signature { Unknown, Signed, Unsigned, Invalid };

struct ActionFacts {
    bool com = false;
    std::wstring path;      // resolved binary (exe, or the COM server DLL)
    std::wstring args;
    bool exists = true;
    bool user_writable = false;
    std::wstring writable_root;
    Signature signature = Signature::Unknown;
};

struct TaskFacts {
    std::wstring path;      // "\Microsoft\Windows\..."
    std::wstring author;
    bool hidden = false;
    bool system_principal = false;
    std::vector<ActionFacts> actions;
};

struct Finding {
    int level = 0;          // 0 info .. 4 critical, the same scale as PulseStrip marks
    std::wstring text;
};

inline bool microsoft_author(std::wstring_view author) {
    // In-box tasks carry their author as a resource reference into a system DLL.
    return icontains(author, L"microsoft") || istarts_with(author, L"$(@");
}

inline bool is_builtin(std::wstring_view task_path, std::wstring_view author) {
    return istarts_with(task_path, L"\\Microsoft\\") && microsoft_author(author);
}

inline bool is_lolbin(std::wstring_view path) {
    static constexpr std::wstring_view bins[] = {L"mshta.exe", L"rundll32.exe", L"regsvr32.exe", L"certutil.exe",
                                                 L"bitsadmin.exe", L"wscript.exe", L"cscript.exe"};
    const std::wstring f = lower(file_name(path));
    for (auto b : bins)
        if (f == b || f + L".exe" == b) return true;
    return false;
}

inline std::vector<std::wstring> split_args(std::wstring_view s) {
    std::vector<std::wstring> out;
    std::wstring cur;
    bool q = false;
    for (wchar_t c : s) {
        if (c == L'"') { q = !q; continue; }
        if (!q && (c == L' ' || c == L'\t')) { if (!cur.empty()) out.push_back(std::move(cur)), cur.clear(); continue; }
        cur.push_back(c);
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

inline bool word_in(std::wstring_view hay_lower, std::wstring_view word) {
    auto isw = [](wchar_t c) { return std::iswalnum(c) || c == L'-' || c == L'_'; };
    for (std::size_t p = hay_lower.find(word); p != std::wstring_view::npos; p = hay_lower.find(word, p + 1)) {
        bool l = p == 0 || !isw(hay_lower[p - 1]);
        bool r = p + word.size() >= hay_lower.size() || !isw(hay_lower[p + word.size()]);
        if (l && r) return true;
    }
    return false;
}

// Returns what gave it away, or empty.
inline std::wstring obfuscated_powershell(std::wstring_view binary, std::wstring_view args) {
    const std::wstring all = lower(std::wstring(binary) + L" " + std::wstring(args));
    const bool ps = all.find(L"powershell") != std::wstring::npos || all.find(L"pwsh") != std::wstring::npos;
    if (ps) {
        // PowerShell accepts any unambiguous prefix of -EncodedCommand, down to -e.
        static constexpr std::wstring_view full = L"encodedcommand";
        for (const auto& a : split_args(args)) {
            if (a.size() < 2 || (a[0] != L'-' && a[0] != L'/')) continue;
            const std::wstring flag = lower(std::wstring_view(a).substr(1));
            if (!flag.empty() && flag.size() <= full.size() && full.substr(0, flag.size()) == flag)
                return L"-" + flag;
            if (flag == L"ec") return L"-ec";
        }
    }
    if (all.find(L"frombase64string") != std::wstring::npos) return L"FromBase64String";
    if (all.find(L"downloadstring") != std::wstring::npos) return L"DownloadString";
    if (all.find(L"downloadfile") != std::wstring::npos) return L"DownloadFile";
    if (all.find(L"invoke-expression") != std::wstring::npos) return L"Invoke-Expression";
    if (ps && word_in(all, L"iex")) return L"IEX";
    return {};
}

inline std::vector<Finding> persistence_findings(const TaskFacts& t) {
    std::vector<Finding> f;
    const bool builtin = is_builtin(t.path, t.author);
    for (const auto& a : t.actions) {
        if (a.path.empty()) continue;
        const std::wstring_view what = a.com ? L"com handler" : L"action binary";
        if (!a.exists) {
            f.push_back({2, std::format(L"{} is missing ({})", what, a.path)});
            continue;
        }
        if (a.signature == Signature::Unsigned) f.push_back({3, std::format(L"{} is unsigned ({})", what, file_name(a.path))});
        if (a.signature == Signature::Invalid) f.push_back({4, std::format(L"{} has an invalid signature ({})", what, file_name(a.path))});
        // Per-user installs (PowerToys, Teams, browsers) live in the profile and
        // are signed; the folder alone only matters when the signature does not
        // vouch for the file.
        if (a.user_writable)
            f.push_back({a.signature == Signature::Signed ? 1 : a.signature == Signature::Unknown ? 2 : 3, std::format(L"{} runs from a user-writable folder ({})", what,
                                        a.writable_root.empty() ? a.path : a.writable_root)});
        if (!a.com) {
            if (auto why = obfuscated_powershell(a.path, a.args); !why.empty())
                f.push_back({4, std::format(L"encoded or obfuscated powershell ({})", why)});
            if (is_lolbin(a.path))
                f.push_back({builtin ? 1 : 3, std::format(L"runs a living-off-the-land binary ({})", lower(file_name(a.path)))});
        }
    }
    if (t.hidden) f.push_back({builtin ? 0 : 2, L"hidden task"});
    if (t.system_principal && !microsoft_author(t.author))
        // Vendor updaters routinely register with no author at all, so that alone
        // is a note, not a warning.
        f.push_back(t.author.empty() ? Finding{1, L"runs as system with no author"}
                                     : Finding{2, std::format(L"runs as system, authored by {}", t.author)});
    std::stable_sort(f.begin(), f.end(), [](const Finding& a, const Finding& b) { return a.level > b.level; });
    return f;
}

// ---- run history -----------------------------------------------------------

// One Microsoft-Windows-TaskScheduler/Operational record, already rendered.
struct HistEvent {
    std::uint32_t id = 0;
    std::int64_t t_ms = 0;
    std::wstring task;
    std::wstring instance;           // InstanceId or TaskInstanceId, lowercased braces kept
    std::optional<std::uint32_t> result;
    std::uint32_t pid = 0;
    std::wstring action;
};

enum class RunState { Running, Succeeded, Failed, Terminated, Skipped };

struct TaskRun {
    std::wstring task;
    std::wstring instance;
    std::int64_t start_ms = 0;
    std::int64_t end_ms = 0;         // 0 while running
    std::optional<std::uint32_t> result;
    std::uint32_t pid = 0;
    RunState state = RunState::Running;
    std::wstring trigger;            // "time", "user", "boot", "logon", "idle", "event", "registration"
    std::wstring action;
};

inline std::wstring_view run_state_name(RunState s) {
    switch (s) {
    case RunState::Running: return L"running";
    case RunState::Succeeded: return L"ok";
    case RunState::Failed: return L"failed";
    case RunState::Terminated: return L"terminated";
    case RunState::Skipped: return L"skipped";
    }
    return L"";
}

// Groups events by task instance into runs. Event 129 (process created) carries
// no instance id, so it attaches to the nearest run of the same task that has no
// pid yet, within ten seconds of that run's start.
inline std::vector<TaskRun> correlate_runs(std::vector<HistEvent> events) {
    std::stable_sort(events.begin(), events.end(), [](const HistEvent& a, const HistEvent& b) { return a.t_ms < b.t_ms; });
    std::vector<TaskRun> runs;
    std::map<std::wstring, std::size_t> by_instance;
    auto run_for = [&](const HistEvent& e) -> TaskRun& {
        const std::wstring key = lower(e.instance);
        if (auto it = by_instance.find(key); it != by_instance.end()) return runs[it->second];
        TaskRun r;
        r.task = e.task;
        r.instance = e.instance;
        r.start_ms = e.t_ms;
        runs.push_back(std::move(r));
        by_instance[key] = runs.size() - 1;
        return runs.back();
    };
    auto fail = [](TaskRun& r, const HistEvent& e) {
        if (e.result) r.result = e.result;
        r.state = RunState::Failed;
        if (!r.end_ms) r.end_ms = e.t_ms;
    };
    std::vector<const HistEvent*> spawns;
    for (const auto& e : events) {
        if (e.id == 129) { spawns.push_back(&e); continue; }
        if (e.id == 101 && e.instance.empty()) {  // start failed before an instance existed
            TaskRun r{e.task, {}, e.t_ms, e.t_ms, e.result, 0, RunState::Failed, {}, {}};
            runs.push_back(std::move(r));
            continue;
        }
        if (e.id == 322 && e.instance.empty()) {
            runs.push_back(TaskRun{e.task, {}, e.t_ms, e.t_ms, std::nullopt, 0, RunState::Skipped, {}, {}});
            continue;
        }
        if (e.instance.empty()) continue;
        TaskRun& r = run_for(e);
        if (r.task.empty()) r.task = e.task;
        switch (e.id) {
        case 107: r.trigger = L"time"; break;
        case 108: r.trigger = L"event"; break;
        case 109: r.trigger = L"registration"; break;
        case 110: r.trigger = L"user"; break;
        case 117: r.trigger = L"idle"; break;
        case 118: r.trigger = L"boot"; break;
        case 119: r.trigger = L"logon"; break;
        case 100: r.start_ms = std::min(r.start_ms, e.t_ms); break;
        case 200: if (r.action.empty()) r.action = e.action; break;
        case 201:
            if (e.result) r.result = e.result;
            if (e.result && *e.result != 0) r.state = RunState::Failed;
            break;
        case 101: case 103: case 203: fail(r, e); break;
        case 111: r.state = RunState::Terminated; r.end_ms = e.t_ms; break;
        case 322: r.state = RunState::Skipped; r.end_ms = e.t_ms; break;
        case 102:
            r.end_ms = e.t_ms;
            if (r.state == RunState::Running) r.state = RunState::Succeeded;
            break;
        default: break;
        }
    }
    // Process creation is matched last: it can be logged before the start
    // event that creates its run.
    // A week of a per-minute task is tens of thousands of events, so runs are
    // indexed by task rather than scanned per spawn.
    std::map<std::wstring, std::vector<std::size_t>> by_task;
    for (std::size_t i = 0; i < runs.size(); ++i) by_task[lower(runs[i].task)].push_back(i);
    for (const HistEvent* sp : spawns) {
        const HistEvent& e = *sp;
        constexpr std::int64_t window = 10'000;
        TaskRun* best = nullptr;
        auto it = by_task.find(lower(e.task));
        if (it == by_task.end()) continue;
        for (std::size_t i : it->second) {
            TaskRun& r = runs[i];
            if (r.pid) continue;
            const auto d = e.t_ms - r.start_ms;
            if (d < -window || d > window) continue;
            if (!best || std::llabs(d) < std::llabs(e.t_ms - best->start_ms)) best = &r;
        }
        if (best) best->pid = e.pid;
    }
    return runs;
}

} // namespace ring0::tasks
