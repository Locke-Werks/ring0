// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstdint>
#include <cwctype>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Pure logic behind the power view: GUID text, well-known names, value
// formatting, battery arithmetic and parsers for the powercfg reports that have
// no Win32 equivalent. No Windows headers, so it tests headless.

namespace ring0::power {

using Guid = std::array<std::uint8_t, 16>;   // a GUID's in-memory bytes

// GUID memory layout: Data1 (4) and Data2, Data3 (2 each) are little-endian,
// Data4 is 8 bytes in order. Text is the registry form without braces.
inline std::wstring guid_text(const Guid& g)
{
    static constexpr wchar_t hex[] = L"0123456789abcdef";
    static constexpr int order[] = {3, 2, 1, 0, -1, 5, 4, -1, 7, 6, -1, 8, 9, -1, 10, 11, 12, 13, 14, 15};
    std::wstring s;
    s.reserve(36);
    for (int i : order) {
        if (i < 0) { s += L'-'; continue; }
        s += hex[g[std::size_t(i)] >> 4];
        s += hex[g[std::size_t(i)] & 15];
    }
    return s;
}

inline std::optional<Guid> parse_guid(std::wstring_view s)
{
    while (!s.empty() && (s.front() == L'{' || std::iswspace(s.front()))) s.remove_prefix(1);
    while (!s.empty() && (s.back() == L'}' || std::iswspace(s.back()))) s.remove_suffix(1);
    if (s.size() != 36 || s[8] != L'-' || s[13] != L'-' || s[18] != L'-' || s[23] != L'-') return std::nullopt;
    static constexpr int order[] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
    auto nib = [](wchar_t c) -> int {
        if (c >= L'0' && c <= L'9') return c - L'0';
        if (c >= L'a' && c <= L'f') return c - L'a' + 10;
        if (c >= L'A' && c <= L'F') return c - L'A' + 10;
        return -1;
    };
    Guid g{};
    int k = 0;
    for (std::size_t i = 0; i < s.size(); i += 2) {
        if (s[i] == L'-') { --i; continue; }
        const int hi = nib(s[i]), lo = nib(s[i + 1]);
        if (hi < 0 || lo < 0 || k >= 16) return std::nullopt;
        g[std::size_t(order[k++])] = std::uint8_t(hi << 4 | lo);
    }
    if (k != 16) return std::nullopt;
    return g;
}

// Settings that belong to no subgroup are filed under this pseudo subgroup.
inline constexpr std::wstring_view kNoSubgroup = L"fea3413e-7e05-4911-9a71-700331f1c294";

// Names for the GUIDs a fresh install ships, used when the friendly name cannot
// be read (a scheme imported from another machine can carry an empty one).
inline std::wstring_view known_name(std::wstring_view guid)
{
    struct Entry { std::wstring_view id, name; };
    static constexpr Entry kKnown[] = {
        {L"381b4222-f694-41f0-9685-ff5bb260df2e", L"balanced"},
        {L"8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c", L"high performance"},
        {L"a1841308-3541-4fab-bc81-f71556f20b4a", L"power saver"},
        {L"e9a42b02-d5df-448d-aa00-03f14749eb61", L"ultimate performance"},
        {L"961cc777-2547-4f9d-8174-7d86181b8a7a", L"best power efficiency"},
        {L"3af9b8d9-7c97-431d-ad78-34a8bfea439f", L"better battery"},
        {L"ded574b5-45a0-4f42-8737-46345c09c238", L"best performance"},
        {L"00000000-0000-0000-0000-000000000000", L"balanced"},
        {kNoSubgroup, L"settings outside any subgroup"},
    };
    for (const auto& e : kKnown)
        if (e.id == guid) return e.name;
    return {};
}

// Power mode overlays sit on top of the active plan. The all-zero GUID is the
// "balanced" slider position: no overlay at all.
enum class Overlay : std::uint8_t { Unknown, Efficiency, BetterBattery, Balanced, Performance };

inline Overlay overlay_from_guid(std::wstring_view g)
{
    if (g == L"961cc777-2547-4f9d-8174-7d86181b8a7a") return Overlay::Efficiency;
    if (g == L"3af9b8d9-7c97-431d-ad78-34a8bfea439f") return Overlay::BetterBattery;
    if (g == L"00000000-0000-0000-0000-000000000000") return Overlay::Balanced;
    if (g == L"ded574b5-45a0-4f42-8737-46345c09c238") return Overlay::Performance;
    return Overlay::Unknown;
}

inline std::wstring_view overlay_guid(Overlay o)
{
    switch (o) {
    case Overlay::Efficiency: return L"961cc777-2547-4f9d-8174-7d86181b8a7a";
    case Overlay::BetterBattery: return L"3af9b8d9-7c97-431d-ad78-34a8bfea439f";
    case Overlay::Balanced: return L"00000000-0000-0000-0000-000000000000";
    case Overlay::Performance: return L"ded574b5-45a0-4f42-8737-46345c09c238";
    case Overlay::Unknown: break;
    }
    return {};
}

inline std::wstring_view overlay_key(Overlay o)
{
    switch (o) {
    case Overlay::Efficiency: return L"efficiency";
    case Overlay::BetterBattery: return L"battery";
    case Overlay::Balanced: return L"balanced";
    case Overlay::Performance: return L"performance";
    case Overlay::Unknown: break;
    }
    return L"";
}

inline Overlay overlay_from_key(std::wstring_view k)
{
    if (k == L"efficiency") return Overlay::Efficiency;
    if (k == L"battery") return Overlay::BetterBattery;
    if (k == L"balanced") return Overlay::Balanced;
    if (k == L"performance") return Overlay::Performance;
    return Overlay::Unknown;
}

inline std::wstring lower(std::wstring_view s)
{
    std::wstring o(s);
    for (auto& c : o) c = wchar_t(std::towlower(c));
    return o;
}

inline std::wstring trim(std::wstring_view s)
{
    while (!s.empty() && std::iswspace(s.front())) s.remove_prefix(1);
    while (!s.empty() && std::iswspace(s.back())) s.remove_suffix(1);
    return std::wstring(s);
}

// "1 h 30 min", "45 s". Whole units only past a minute because the power UI
// steps in minutes and a stray second reads as noise.
inline std::wstring duration_text(std::uint64_t s)
{
    if (s < 60) return std::to_wstring(s) + L" s";
    std::wstring out;
    const std::uint64_t h = s / 3600, m = s % 3600 / 60, r = s % 60;
    if (h) out += std::to_wstring(h) + L" h";
    if (m) out += (out.empty() ? L"" : L" ") + std::to_wstring(m) + L" min";
    if (r) out += (out.empty() ? L"" : L" ") + std::to_wstring(r) + L" s";
    return out;
}

struct Option {
    std::uint32_t value = 0;
    std::wstring name;
    std::wstring description;
};

struct ValueShape {
    bool range = false;
    std::uint32_t min = 0, max = 0, increment = 1;
    std::wstring units;            // as the setting declares it, e.g. "Seconds", "%"
    std::vector<Option> options;   // when not a range
};

// A value the way a person reads it. Time settings whose range starts at zero
// use zero for "never" (display off, sleep, disk idle, hibernate after), which
// the stock panel shows the same way.
inline std::wstring format_value(const ValueShape& v, std::uint32_t value)
{
    if (!v.range) {
        for (const auto& o : v.options)
            if (o.value == value) return lower(o.name);
        return L"value " + std::to_wstring(value);
    }
    const std::wstring u = lower(trim(v.units));
    if (u == L"seconds" || u == L"second") {
        if (value == 0 && v.min == 0) return L"never";
        return duration_text(value);
    }
    if (u == L"minutes" || u == L"minute") {
        if (value == 0 && v.min == 0) return L"never";
        return duration_text(std::uint64_t(value) * 60);
    }
    if (u == L"milliseconds" || u == L"millisecond") return std::to_wstring(value) + L" ms";
    if (u == L"microseconds" || u == L"microsecond") return std::to_wstring(value) + L" µs";
    if (u == L"%" || u == L"percent" || u == L"percentage") return std::to_wstring(value) + L"%";
    if (u.empty()) return std::to_wstring(value);
    return std::to_wstring(value) + L" " + u;
}

// Snaps a requested value onto the range the setting accepts, so an edit can
// never be refused by PowerWrite*ValueIndex for being off-step.
inline std::uint32_t snap(const ValueShape& v, std::int64_t want)
{
    if (!v.range) {
        for (const auto& o : v.options)
            if (o.value == std::uint64_t(want)) return o.value;
        return v.options.empty() ? 0 : v.options.front().value;
    }
    if (want < std::int64_t(v.min)) want = v.min;
    if (want > std::int64_t(v.max)) want = v.max;
    const std::int64_t inc = v.increment ? v.increment : 1;
    const std::int64_t steps = (want - std::int64_t(v.min) + inc / 2) / inc;
    std::int64_t out = std::int64_t(v.min) + steps * inc;
    if (out > std::int64_t(v.max)) out -= inc;
    return std::uint32_t(out);
}

// Battery ---------------------------------------------------------------------

inline constexpr std::uint32_t kUnknownCapacity = 0xFFFFFFFFu;

struct BatteryHealth {
    double percent = -1;   // full charge over design, -1 when unknown
    double wear = -1;      // 100 - percent
    std::wstring verdict;  // "good", "worn", "replace", "unknown"
};

// Relative batteries report capacity in percent rather than mWh, which makes
// full-over-design meaningless, so those come back unknown.
inline BatteryHealth battery_health(std::uint32_t design, std::uint32_t full, bool relative)
{
    BatteryHealth h;
    if (relative || design == 0 || design == kUnknownCapacity || full == kUnknownCapacity) {
        h.verdict = L"unknown";
        return h;
    }
    h.percent = 100.0 * double(full) / double(design);
    h.wear = h.percent >= 100 ? 0 : 100 - h.percent;
    h.verdict = h.percent >= 80 ? L"good" : h.percent >= 60 ? L"worn" : L"replace";
    return h;
}

inline std::wstring energy_text(std::uint32_t mwh)
{
    if (mwh == kUnknownCapacity) return L"unknown";
    const std::uint32_t tenths = (mwh + 50) / 100;
    return std::to_wstring(tenths / 10) + L"." + std::to_wstring(tenths % 10) + L" Wh";
}

// Minutes left at the current rate; negative rate is discharge in mW. Zero or a
// charging rate has no "time left" to give.
inline std::optional<std::uint32_t> minutes_left(std::uint32_t remaining_mwh, std::int32_t rate_mw)
{
    if (rate_mw >= 0 || remaining_mwh == kUnknownCapacity) return std::nullopt;
    return std::uint32_t(std::uint64_t(remaining_mwh) * 60 / std::uint64_t(-std::int64_t(rate_mw)));
}

// powercfg reports ---------------------------------------------------------------

inline std::vector<std::wstring> lines(std::wstring_view text)
{
    std::vector<std::wstring> out;
    std::size_t at = 0;
    while (at <= text.size()) {
        std::size_t nl = text.find(L'\n', at);
        if (nl == std::wstring_view::npos) nl = text.size();
        std::wstring_view l = text.substr(at, nl - at);
        if (!l.empty() && l.back() == L'\r') l.remove_suffix(1);
        out.emplace_back(l);
        at = nl + 1;
    }
    return out;
}

// powercfg /requests: an upper-case category header ending in a colon, then
// "None." or one "[KIND] name" line per request, each optionally followed by a
// reason line.
struct Request {
    std::wstring category;   // display, system, awaymode, execution, perfboost, activelockscreen
    std::wstring kind;       // process, service, driver, ...
    std::wstring name;
    std::wstring reason;
};

inline std::vector<Request> parse_requests(std::wstring_view text)
{
    std::vector<Request> out;
    std::wstring category;
    bool in_entry = false;
    for (const auto& raw : lines(text)) {
        const std::wstring l = trim(raw);
        if (l.empty()) { in_entry = false; continue; }
        if (l.back() == L':' && l.find(L' ') == std::wstring::npos) {
            bool upper = true;
            for (wchar_t c : l) if (std::iswlower(c)) upper = false;
            if (upper) { category = lower(l.substr(0, l.size() - 1)); in_entry = false; continue; }
        }
        if (l == L"None.") { in_entry = false; continue; }
        if (l.front() == L'[') {
            const auto close = l.find(L']');
            if (close != std::wstring::npos) {
                out.push_back({category, lower(l.substr(1, close - 1)), trim(std::wstring_view(l).substr(close + 1)), {}});
                in_entry = true;
                continue;
            }
        }
        if (in_entry && !out.empty()) {
            auto& r = out.back().reason;
            if (!r.empty()) r += L' ';
            r += l;
        }
    }
    return out;
}

// powercfg /a: two lists, available and not, where each unavailable state is
// followed by more-indented reason lines.
struct SleepState {
    std::wstring name;
    bool available = false;
    std::wstring reason;
};

inline std::size_t indent(std::wstring_view l)
{
    // powercfg indents names with four spaces and reasons with a tab, so a tab
    // has to count for more than a space or reasons would read as names.
    std::size_t n = 0;
    for (wchar_t c : l) {
        if (c == L' ') n += 1;
        else if (c == L'\t') n += 8;
        else break;
    }
    return n;
}

inline std::vector<SleepState> parse_sleep_states(std::wstring_view text)
{
    std::vector<SleepState> out;
    int section = 0;   // 1 available, 2 not available
    std::size_t name_indent = 0;
    for (const auto& raw : lines(text)) {
        const std::wstring l = trim(raw);
        if (l.empty()) continue;
        const std::wstring lo = lower(l);
        if (lo.find(L"are not available") != std::wstring::npos) { section = 2; name_indent = 0; continue; }
        if (lo.find(L"are available") != std::wstring::npos) { section = 1; name_indent = 0; continue; }
        if (section == 0 || indent(raw) == 0) continue;
        if (name_indent == 0 || indent(raw) <= name_indent) {
            name_indent = indent(raw);
            out.push_back({l, section == 1, {}});
        } else if (!out.empty()) {
            auto& r = out.back().reason;
            if (!r.empty()) r += L' ';
            r += l;
        }
    }
    return out;
}

// powercfg /waketimers: "Timer set by <owner> expires at <when>." then an
// indented "Reason: ..." line.
struct WakeTimer {
    std::wstring owner;
    std::wstring expires;
    std::wstring reason;
};

inline std::vector<WakeTimer> parse_wake_timers(std::wstring_view text)
{
    std::vector<WakeTimer> out;
    constexpr std::wstring_view kSet = L"Timer set by ";
    constexpr std::wstring_view kAt = L" expires at ";
    constexpr std::wstring_view kReason = L"Reason:";
    for (const auto& raw : lines(text)) {
        const std::wstring l = trim(raw);
        if (l.starts_with(kSet)) {
            WakeTimer t;
            std::wstring rest = l.substr(kSet.size());
            if (const auto at = rest.find(kAt); at != std::wstring::npos) {
                t.owner = rest.substr(0, at);
                t.expires = rest.substr(at + kAt.size());
                if (!t.expires.empty() && t.expires.back() == L'.') t.expires.pop_back();
            } else {
                t.owner = rest;
            }
            out.push_back(std::move(t));
        } else if (l.starts_with(kReason) && !out.empty()) {
            out.back().reason = trim(std::wstring_view(l).substr(kReason.size()));
        }
    }
    return out;
}

// powercfg /lastwake: indented "Key: Value" lines. Only the wake source
// entries matter; the history counters are dropped.
struct KeyValue {
    std::wstring key;
    std::wstring value;
};

inline std::vector<KeyValue> parse_last_wake(std::wstring_view text)
{
    std::vector<KeyValue> out;
    for (const auto& raw : lines(text)) {
        const std::wstring l = trim(raw);
        const auto colon = l.find(L':');
        if (colon == std::wstring::npos || colon == 0) continue;
        std::wstring key = lower(trim(std::wstring_view(l).substr(0, colon)));
        std::wstring value = trim(std::wstring_view(l).substr(colon + 1));
        if (value.empty()) continue;
        out.push_back({std::move(key), std::move(value)});
    }
    return out;
}

} // namespace ring0::power
