// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Pure event logic: no Windows headers, no Qt, so the storm keys, crash stories
// and boot ledger can be tested against fixture records without a live log.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cwctype>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ring0::evt {

// Events the crash and boot logic care about. Classified once at ingest so the
// correlation passes over 200k records only compare a byte.
enum class Tag : std::uint8_t {
    None,
    AppCrash, AppHang, WerReport,
    KernelPower41, BugCheck,
    ScmCrash, ScmState,
    Whea, DisplayTdr, Disk, Ntfs,
    BootStart, BootStop, LogStart, LogStop, LogUnexpected,
    BootPerf, SlowApp, SlowDriver, SlowService,
};

struct Field {
    std::wstring_view name;   // interned; empty when the event carries positional data only
    std::wstring value;
};

struct Record {
    std::int64_t t_ms = 0;            // unix epoch ms
    std::uint64_t record_id = 0;
    std::uint64_t fold = 0;           // storm key
    std::uint32_t pid = 0;            // System/Execution ProcessID
    std::uint16_t id = 0;
    std::uint16_t source = 0;         // 0 live, otherwise an opened file
    std::uint8_t level = 4;           // 0 LogAlways, 1 critical .. 5 verbose
    std::uint8_t version = 0;
    Tag tag = Tag::None;
    std::wstring_view channel;        // interned
    std::wstring_view provider;       // interned
    std::wstring message;
    std::vector<Field> data;
};

// ---------------------------------------------------------------------------
// Small string helpers

inline wchar_t lower(wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); }

inline bool ieq(std::wstring_view a, std::wstring_view b)
{
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i])) return false;
    return true;
}

inline bool icontains(std::wstring_view hay, std::wstring_view needle)
{
    if (needle.empty()) return true;
    if (needle.size() > hay.size()) return false;
    const auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
                                [](wchar_t a, wchar_t b) { return lower(a) == lower(b); });
    return it != hay.end();
}

inline std::wstring_view trim(std::wstring_view s)
{
    while (!s.empty() && std::iswspace(s.front())) s.remove_prefix(1);
    while (!s.empty() && std::iswspace(s.back())) s.remove_suffix(1);
    return s;
}

inline std::wstring first_line(std::wstring_view s, std::size_t max = 200)
{
    s = trim(s);
    const auto nl = s.find_first_of(L"\r\n");
    if (nl != std::wstring_view::npos) s = s.substr(0, nl);
    std::wstring out(trim(s));
    if (out.size() > max) {
        out.resize(max);
        out += L"...";
    }
    return out;
}

inline bool is_hex(wchar_t c)
{
    return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
}
inline bool is_digit(wchar_t c) { return c >= L'0' && c <= L'9'; }

// Leading number in a field: "0x9f", "159", "0x0000009f (0x1, ...)". Event data
// mixes all three for the same kind of value depending on the provider.
inline std::optional<std::uint64_t> parse_number(std::wstring_view s)
{
    s = trim(s);
    if (s.empty()) return std::nullopt;
    std::uint64_t v = 0;
    if (s.size() > 2 && s[0] == L'0' && (s[1] == L'x' || s[1] == L'X')) {
        std::size_t i = 2;
        if (i >= s.size() || !is_hex(s[i])) return std::nullopt;
        for (; i < s.size() && is_hex(s[i]); ++i) {
            const wchar_t c = s[i];
            const unsigned d = is_digit(c) ? unsigned(c - L'0') : unsigned(lower(c) - L'a' + 10);
            v = (v << 4) | d;
        }
        return v;
    }
    if (!is_digit(s[0])) return std::nullopt;
    for (std::size_t i = 0; i < s.size() && is_digit(s[i]); ++i) v = v * 10 + unsigned(s[i] - L'0');
    return v;
}

inline std::wstring hex32(std::uint64_t v, int width = 8)
{
    static constexpr wchar_t digits[] = L"0123456789abcdef";
    std::wstring out;
    do {
        out.insert(out.begin(), digits[v & 0xf]);
        v >>= 4;
    } while (v);
    while (int(out.size()) < width) out.insert(out.begin(), L'0');
    return L"0x" + out;
}

inline std::wstring_view field(const Record& r, std::wstring_view name)
{
    for (const auto& f : r.data)
        if (ieq(f.name, name)) return f.value;
    return {};
}

inline std::wstring_view field_at(const Record& r, std::size_t i)
{
    return i < r.data.size() ? std::wstring_view(r.data[i].value) : std::wstring_view{};
}

// Named field, else the same value by position for providers that log it unnamed.
inline std::wstring_view field_or(const Record& r, std::wstring_view name, std::size_t pos)
{
    const auto v = field(r, name);
    return v.empty() ? field_at(r, pos) : v;
}

// ---------------------------------------------------------------------------
// Message templates

// Expands a FormatMessage-style template ("%1 failed with %2!x!") against the
// event's own values, so one cached template serves every instance of an event
// instead of calling EvtFormatMessage per record.
inline std::wstring expand_template(std::wstring_view t, std::span<const std::wstring> values)
{
    std::wstring out;
    out.reserve(t.size() + 64);
    std::size_t i = 0;
    while (i < t.size()) {
        const wchar_t c = t[i];
        if (c != L'%' || i + 1 >= t.size()) {
            out += c;
            ++i;
            continue;
        }
        const wchar_t d = t[i + 1];
        if (d >= L'1' && d <= L'9') {
            std::size_t j = i + 1;
            std::size_t n = 0;
            while (j < t.size() && is_digit(t[j]) && j < i + 3) n = n * 10 + std::size_t(t[j++] - L'0');
            // "%1!s!" carries a printf spec; the value is already text.
            if (j < t.size() && t[j] == L'!') {
                const auto close = t.find(L'!', j + 1);
                if (close != std::wstring_view::npos) j = close + 1;
            }
            if (n >= 1 && n <= values.size()) out += values[n - 1];
            else out.append(t.substr(i, j - i));
            i = j;
            continue;
        }
        switch (d) {
        case L'n': out += L'\n'; break;
        case L'r': out += L'\r'; break;
        case L't': out += L'\t'; break;
        case L'0': i = t.size(); continue;
        default: out += d; break;     // %% %. %! and "% "
        }
        i += 2;
    }
    while (!out.empty() && std::iswspace(out.back())) out.pop_back();
    return out;
}

// ---------------------------------------------------------------------------
// Storm folding

// Masks what varies between otherwise identical events (GUIDs, paths, hex,
// numbers) so 4,000 DCOM 10016s with different CLSIDs and times fold to one row.
inline std::wstring normalize_message(std::wstring_view s)
{
    std::wstring out;
    out.reserve(s.size());
    const std::size_t n = s.size();

    const auto guid_at = [&](std::size_t p) -> std::size_t {
        std::size_t q = p;
        const bool brace = q < n && s[q] == L'{';
        if (brace) ++q;
        static constexpr int groups[] = {8, 4, 4, 4, 12};
        for (int g = 0; g < 5; ++g) {
            for (int k = 0; k < groups[g]; ++k) {
                if (q >= n || !is_hex(s[q])) return 0;
                ++q;
            }
            if (g < 4) {
                if (q >= n || s[q] != L'-') return 0;
                ++q;
            }
        }
        if (brace) {
            if (q < n && s[q] == L'}') ++q;
            else return 0;
        }
        return q - p;
    };
    const auto boundary = [&](std::size_t p) {
        if (p == 0) return true;
        const wchar_t b = s[p - 1];
        return std::iswspace(b) || b == L'"' || b == L'\'' || b == L'(' || b == L'=' || b == L':' || b == L'[' || b == L',';
    };
    const auto path_at = [&](std::size_t p) {
        if (!boundary(p)) return false;
        if (p + 2 < n && std::iswalpha(s[p]) && s[p + 1] == L':' && (s[p + 2] == L'\\' || s[p + 2] == L'/')) return true;
        return s[p] == L'\\' && p + 1 < n && (s[p + 1] == L'\\' || std::iswalpha(s[p + 1]) || s[p + 1] == L'?');
    };
    const auto path_end = [&](std::size_t p) {
        std::size_t q = p;
        for (;;) {
            while (q < n && !std::iswspace(s[q]) && s[q] != L'"' && s[q] != L'\'' && s[q] != L',' && s[q] != L';' && s[q] != L')')
                ++q;
            // "C:\Program Files\x.exe": carry on across a space when the next
            // word still looks like part of the path.
            if (q < n && s[q] == L' ') {
                std::size_t r = q + 1;
                while (r < n && !std::iswspace(s[r]) && s[r] != L'"' && s[r] != L'\'') ++r;
                if (std::wstring_view(s.substr(q + 1, r - q - 1)).find(L'\\') != std::wstring_view::npos) {
                    q = r;
                    continue;
                }
            }
            return q;
        }
    };

    std::size_t i = 0;
    bool space = false;
    while (i < n) {
        const wchar_t c = s[i];
        if (std::iswspace(c)) {
            space = true;
            ++i;
            continue;
        }
        if (space && !out.empty()) out += L' ';
        space = false;
        if (const std::size_t g = guid_at(i)) {
            out += L"{guid}";
            i += g;
            continue;
        }
        if (path_at(i)) {
            out += L"<path>";
            i = path_end(i);
            continue;
        }
        if (c == L'0' && i + 2 < n && (s[i + 1] == L'x' || s[i + 1] == L'X') && is_hex(s[i + 2])) {
            out += L"0x#";
            i += 2;
            while (i < n && is_hex(s[i])) ++i;
            continue;
        }
        // Bare hex runs (addresses, hashes) of eight or more with at least one digit.
        if (boundary(i) && is_hex(c)) {
            std::size_t j = i;
            bool digit = false;
            while (j < n && is_hex(s[j])) digit |= is_digit(s[j++]);
            const bool end_ok = j >= n || !std::iswalnum(s[j]);
            if (j - i >= 8 && digit && end_ok) {
                out += L'#';
                i = j;
                continue;
            }
        }
        if (is_digit(c)) {
            out += L'#';
            while (i < n && is_digit(s[i])) ++i;
            continue;
        }
        out += lower(c);
        ++i;
    }
    return out;
}

inline std::uint64_t fnv1a(std::uint64_t h, std::wstring_view s)
{
    for (wchar_t c : s) {
        h ^= std::uint64_t(lower(c));
        h *= 1099511628211ull;
    }
    return h;
}

inline std::uint64_t storm_key(std::wstring_view provider, std::uint16_t id, std::wstring_view message)
{
    std::uint64_t h = 1469598103934665603ull;
    h = fnv1a(h, provider);
    h = fnv1a(h, L"\x1f");
    h ^= id;
    h *= 1099511628211ull;
    h = fnv1a(h, L"\x1f");
    return fnv1a(h, normalize_message(message));
}

struct Fold {
    std::uint64_t key = 0;
    std::size_t newest = 0;          // index of the most recent member
    std::size_t count = 0;
    std::int64_t first = 0, last = 0;
    std::vector<std::uint32_t> spark; // members per bucket across [from, to]
};

// Folds the records at `idx` by storm key. Result is newest-first by last
// occurrence, so a storm that is still raging stays at the top.
inline std::vector<Fold> fold_events(std::span<const Record> ev, std::span<const std::size_t> idx,
                                     std::int64_t from, std::int64_t to, int buckets)
{
    std::vector<Fold> out;
    std::unordered_map<std::uint64_t, std::size_t> at;
    at.reserve(idx.size() / 4 + 16);
    const std::int64_t span = std::max<std::int64_t>(1, to - from);
    const int nb = std::max(1, buckets);
    for (const std::size_t i : idx) {
        const Record& r = ev[i];
        const auto [it, inserted] = at.try_emplace(r.fold, out.size());
        if (inserted) {
            Fold f;
            f.key = r.fold;
            f.newest = i;
            f.first = f.last = r.t_ms;
            f.spark.assign(std::size_t(nb), 0);
            out.push_back(std::move(f));
        }
        Fold& f = out[it->second];
        ++f.count;
        if (r.t_ms >= ev[f.newest].t_ms) f.newest = i;
        f.first = std::min(f.first, r.t_ms);
        f.last = std::max(f.last, r.t_ms);
        std::int64_t b = (r.t_ms - from) * nb / span;
        b = std::clamp<std::int64_t>(b, 0, nb - 1);
        ++f.spark[std::size_t(b)];
    }
    std::sort(out.begin(), out.end(), [](const Fold& a, const Fold& b) { return a.last > b.last; });
    return out;
}

// ---------------------------------------------------------------------------
// Classification and tables

inline Tag classify(std::wstring_view provider, std::uint16_t id)
{
    const auto is = [&](std::wstring_view p) { return ieq(provider, p); };
    if (is(L"Application Error")) return id == 1000 ? Tag::AppCrash : Tag::None;
    if (is(L"Application Hang")) return id == 1002 ? Tag::AppHang : Tag::None;
    if (is(L"Windows Error Reporting")) return id == 1001 ? Tag::WerReport : Tag::None;
    if (is(L"Microsoft-Windows-Kernel-Power")) return id == 41 ? Tag::KernelPower41 : Tag::None;
    if (is(L"Microsoft-Windows-WER-SystemErrorReporting") || is(L"BugCheck")) return id == 1001 ? Tag::BugCheck : Tag::None;
    if (is(L"Service Control Manager")) {
        if (id == 7031 || id == 7034) return Tag::ScmCrash;
        if (id == 7036) return Tag::ScmState;
        return Tag::None;
    }
    if (is(L"Microsoft-Windows-WHEA-Logger")) return Tag::Whea;
    if (is(L"Display")) return id == 4101 ? Tag::DisplayTdr : Tag::None;
    if (is(L"disk")) return (id == 7 || id == 11 || id == 51 || id == 153) ? Tag::Disk : Tag::None;
    if (is(L"Ntfs") || is(L"Microsoft-Windows-Ntfs"))
        return (id == 55 || id == 98 || id == 130 || id == 137 || id == 140) ? Tag::Ntfs : Tag::None;
    if (is(L"Microsoft-Windows-Kernel-General")) {
        if (id == 12) return Tag::BootStart;
        if (id == 13) return Tag::BootStop;
        return Tag::None;
    }
    if (is(L"EventLog")) {
        if (id == 6005) return Tag::LogStart;
        if (id == 6006) return Tag::LogStop;
        if (id == 6008) return Tag::LogUnexpected;
        return Tag::None;
    }
    if (is(L"Microsoft-Windows-Diagnostics-Performance")) {
        switch (id) {
        case 100: return Tag::BootPerf;
        case 101: return Tag::SlowApp;
        case 102: return Tag::SlowDriver;
        case 103: return Tag::SlowService;
        default: return Tag::None;
        }
    }
    return Tag::None;
}

struct Noise {
    std::wstring_view provider;
    std::uint16_t id;
    std::wstring_view reason;
};

// Famous harmless events. Each reason is the one line a person needs to stop
// worrying about it.
inline std::span<const Noise> builtin_noise()
{
    static constexpr Noise table[] = {
        {L"Microsoft-Windows-DistributedCOM", 10016, L"built-in com server permissions; microsoft documents this as safe to ignore"},
        {L"Microsoft-Windows-DistributedCOM", 10010, L"a background com server exited before registering; usually a suspended store app"},
        {L"ESENT", 455, L"search or store database log missing on boot; the database recreates it"},
        {L"ESENT", 490, L"esent could not open a log file during startup; recovers on its own"},
        {L"Microsoft-Windows-WMI-Activity", 5858, L"a wmi client query failed; noisy and almost never actionable"},
        {L"Microsoft-Windows-Kernel-EventTracing", 2, L"an etw autologger session failed to start; cosmetic"},
        {L"Microsoft-Windows-Kernel-EventTracing", 3, L"an etw session hit its buffer limit; cosmetic"},
        {L"Microsoft-Windows-User Device Registration", 360, L"windows hello for business not provisioned; expected on personal machines"},
        {L"Microsoft-Windows-DNS-Client", 1014, L"a name lookup timed out once; transient network noise"},
        {L"Microsoft-Windows-Security-SPP", 16384, L"license service rescheduled itself; routine"},
        {L"Microsoft-Windows-Kernel-PnP", 219, L"a driver did not load for a device that is not present"},
        {L"Microsoft-Windows-Winlogon", 6000, L"a winlogon notification subscriber was unavailable; common and harmless"},
        {L"Microsoft-Windows-Winlogon", 6003, L"a winlogon notification subscriber was unavailable; common and harmless"},
        {L"Microsoft-Windows-Perflib", 1008, L"a performance counter dll failed to load; cosmetic"},
        {L"Microsoft-Windows-Perflib", 1023, L"a performance counter dll failed to load; cosmetic"},
        {L"Microsoft-Windows-AppModel-Runtime", 65, L"packaged app runtime bookkeeping"},
        {L"Microsoft-Windows-AppModel-Runtime", 69, L"packaged app runtime bookkeeping"},
        {L"Microsoft-Windows-Time-Service", 129, L"time server unreachable for a moment; it retries"},
        {L"Microsoft-Windows-Time-Service", 134, L"time server name did not resolve yet, typically before the network is up"},
        {L"Microsoft-Windows-Store", 8002, L"store sign-in check failed; routine when signed out"},
    };
    return table;
}

inline std::optional<std::wstring_view> builtin_noise_reason(std::wstring_view provider, std::uint16_t id)
{
    for (const auto& n : builtin_noise())
        if (n.id == id && ieq(n.provider, provider)) return n.reason;
    return std::nullopt;
}

inline std::wstring_view bugcheck_name(std::uint64_t code)
{
    // 0x1000007E and friends are the same check with parameters in a newer layout.
    if ((code & 0xFFFF0000ull) == 0x10000000ull) code &= 0xFFFFull;
    switch (code) {
    case 0x0A: return L"IRQL_NOT_LESS_OR_EQUAL";
    case 0x19: return L"BAD_POOL_HEADER";
    case 0x1A: return L"MEMORY_MANAGEMENT";
    case 0x1E: return L"KMODE_EXCEPTION_NOT_HANDLED";
    case 0x3B: return L"SYSTEM_SERVICE_EXCEPTION";
    case 0x50: return L"PAGE_FAULT_IN_NONPAGED_AREA";
    case 0x77: return L"KERNEL_STACK_INPAGE_ERROR";
    case 0x7A: return L"KERNEL_DATA_INPAGE_ERROR";
    case 0x7E: return L"SYSTEM_THREAD_EXCEPTION_NOT_HANDLED";
    case 0x7F: return L"UNEXPECTED_KERNEL_MODE_TRAP";
    case 0x9C: return L"MACHINE_CHECK_EXCEPTION";
    case 0x9F: return L"DRIVER_POWER_STATE_FAILURE";
    case 0xA0: return L"INTERNAL_POWER_ERROR";
    case 0xBE: return L"ATTEMPTED_WRITE_TO_READONLY_MEMORY";
    case 0xC2: return L"BAD_POOL_CALLER";
    case 0xC4: return L"DRIVER_VERIFIER_DETECTED_VIOLATION";
    case 0xC5: return L"DRIVER_CORRUPTED_EXPOOL";
    case 0xD1: return L"DRIVER_IRQL_NOT_LESS_OR_EQUAL";
    case 0xE2: return L"MANUALLY_INITIATED_CRASH";
    case 0xEF: return L"CRITICAL_PROCESS_DIED";
    case 0xF4: return L"CRITICAL_OBJECT_TERMINATION";
    case 0xF7: return L"DRIVER_OVERRAN_STACK_BUFFER";
    case 0xFC: return L"ATTEMPTED_EXECUTE_OF_NOEXECUTE_MEMORY";
    case 0x101: return L"CLOCK_WATCHDOG_TIMEOUT";
    case 0x109: return L"CRITICAL_STRUCTURE_CORRUPTION";
    case 0x116: return L"VIDEO_TDR_FAILURE";
    case 0x117: return L"VIDEO_TDR_TIMEOUT_DETECTED";
    case 0x119: return L"VIDEO_SCHEDULER_INTERNAL_ERROR";
    case 0x124: return L"WHEA_UNCORRECTABLE_ERROR";
    case 0x133: return L"DPC_WATCHDOG_VIOLATION";
    case 0x139: return L"KERNEL_SECURITY_CHECK_FAILURE";
    case 0x13A: return L"KERNEL_MODE_HEAP_CORRUPTION";
    case 0x141: return L"VIDEO_ENGINE_TIMEOUT_DETECTED";
    case 0x154: return L"UNEXPECTED_STORE_EXCEPTION";
    case 0x15F: return L"CONNECTED_STANDBY_WATCHDOG_TIMEOUT_LIVEDUMP";
    case 0x18B: return L"SECURE_KERNEL_ERROR";
    case 0x1CA: return L"SYNTHETIC_WATCHDOG_TIMEOUT";
    case 0xDEADDEAD: return L"MANUALLY_INITIATED_CRASH1";
    default: return L"";
    }
}

// ---------------------------------------------------------------------------
// Event XML

struct XmlFields {
    std::vector<std::pair<std::wstring, std::wstring>> system;
    std::vector<std::pair<std::wstring, std::wstring>> data;   // name empty for positional <Data>
};

inline std::wstring xml_unescape(std::wstring_view s)
{
    std::wstring out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != L'&') {
            out += s[i];
            continue;
        }
        const auto semi = s.find(L';', i);
        if (semi == std::wstring_view::npos || semi - i > 10) {
            out += s[i];
            continue;
        }
        const auto ent = s.substr(i + 1, semi - i - 1);
        if (ent == L"lt") out += L'<';
        else if (ent == L"gt") out += L'>';
        else if (ent == L"amp") out += L'&';
        else if (ent == L"quot") out += L'"';
        else if (ent == L"apos") out += L'\'';
        else if (!ent.empty() && ent[0] == L'#') {
            const bool hex = ent.size() > 1 && (ent[1] == L'x' || ent[1] == L'X');
            unsigned long v = 0;
            for (std::size_t k = hex ? 2 : 1; k < ent.size(); ++k) {
                const wchar_t c = ent[k];
                if (hex && is_hex(c)) v = v * 16 + (is_digit(c) ? unsigned(c - L'0') : unsigned(lower(c) - L'a' + 10));
                else if (!hex && is_digit(c)) v = v * 10 + unsigned(c - L'0');
            }
            if (v > 0 && v < 0x10000) out += wchar_t(v);
        } else {
            out.append(s.substr(i, semi - i + 1));
        }
        i = semi;
    }
    return out;
}

inline std::wstring xml_escape(std::wstring_view s)
{
    std::wstring out;
    out.reserve(s.size() + 16);
    for (wchar_t c : s) {
        switch (c) {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': out += L"&quot;"; break;
        case L'\'': out += L"&apos;"; break;
        default: out += c; break;
        }
    }
    return out;
}

// Flattens event XML into System fields and EventData/UserData fields. Enough
// of a parser for what wevtapi emits (no DTDs, no CDATA in practice).
inline XmlFields parse_event_xml(std::wstring_view xml)
{
    XmlFields out;
    struct Open {
        std::wstring name;
        std::wstring data_name;
        bool child = false;
        bool has_name = false;
    };
    std::vector<Open> stack;
    std::wstring text;
    std::size_t i = 0;
    const std::size_t n = xml.size();

    const auto section = [&]() -> std::wstring_view {
        return stack.size() >= 2 ? std::wstring_view(stack[1].name) : std::wstring_view{};
    };
    const auto emit_leaf = [&](const Open& o, std::wstring value) {
        const auto sec = section();
        if (sec == L"System") {
            if (stack.size() == 3) out.system.emplace_back(o.name, std::move(value));
        } else if (sec == L"EventData") {
            if (stack.size() == 3) out.data.emplace_back(o.has_name ? o.data_name : (o.name == L"Data" ? std::wstring() : o.name), std::move(value));
        } else if (sec == L"UserData") {
            if (stack.size() >= 4) out.data.emplace_back(o.name, std::move(value));
        }
    };

    while (i < n) {
        if (xml[i] != L'<') {
            const auto lt = xml.find(L'<', i);
            const auto end = lt == std::wstring_view::npos ? n : lt;
            text.append(xml.substr(i, end - i));
            i = end;
            continue;
        }
        if (xml.compare(i, 4, L"<!--") == 0) {
            const auto e = xml.find(L"-->", i);
            i = e == std::wstring_view::npos ? n : e + 3;
            continue;
        }
        if (i + 1 < n && (xml[i + 1] == L'?' || xml[i + 1] == L'!')) {
            const auto e = xml.find(L'>', i);
            i = e == std::wstring_view::npos ? n : e + 1;
            continue;
        }
        const auto gt = xml.find(L'>', i);
        if (gt == std::wstring_view::npos) break;
        std::wstring_view tag = xml.substr(i + 1, gt - i - 1);
        i = gt + 1;
        if (!tag.empty() && tag[0] == L'/') {
            if (stack.empty()) continue;
            Open o = std::move(stack.back());
            if (!o.child) emit_leaf(o, xml_unescape(trim(text)));
            stack.pop_back();
            text.clear();
            continue;
        }
        const bool self = !tag.empty() && tag.back() == L'/';
        if (self) tag.remove_suffix(1);
        std::size_t k = 0;
        while (k < tag.size() && !std::iswspace(tag[k])) ++k;
        Open o;
        o.name = std::wstring(tag.substr(0, k));
        if (!stack.empty()) stack.back().child = true;
        text.clear();
        // Attributes.
        std::vector<std::pair<std::wstring, std::wstring>> attrs;
        while (k < tag.size()) {
            while (k < tag.size() && std::iswspace(tag[k])) ++k;
            const auto eq = tag.find(L'=', k);
            if (eq == std::wstring_view::npos) break;
            std::wstring name(trim(tag.substr(k, eq - k)));
            std::size_t v = eq + 1;
            while (v < tag.size() && std::iswspace(tag[v])) ++v;
            if (v >= tag.size()) break;
            const wchar_t q = tag[v];
            if (q != L'\'' && q != L'"') break;
            const auto close = tag.find(q, v + 1);
            if (close == std::wstring_view::npos) break;
            attrs.emplace_back(std::move(name), xml_unescape(tag.substr(v + 1, close - v - 1)));
            k = close + 1;
        }
        stack.push_back(std::move(o));
        Open& top = stack.back();
        for (auto& [an, av] : attrs) {
            if (top.name == L"Data" && an == L"Name") {
                top.data_name = av;
                top.has_name = true;
            } else if (section() == L"System" && stack.size() == 3) {
                out.system.emplace_back((an == L"Name" || an == L"SystemTime") ? top.name : an, av);
                top.child = true;   // attribute-carrying System elements have no useful text
            }
        }
        if (self) {
            if (!top.child) emit_leaf(top, std::wstring());
            stack.pop_back();
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// XPath for export

struct XFilter {
    std::vector<int> levels;      // 1..5; 4 also matches 0 (LogAlways)
    std::wstring provider;
    std::vector<int> ids;
    std::int64_t from_ms = 0, to_ms = 0;
    std::uint32_t pid = 0;
};

inline std::wstring iso_utc(std::int64_t ms)
{
    // Howard Hinnant's civil_from_days, so this stays free of platform calls.
    std::int64_t secs = ms / 1000;
    std::int64_t milli = ms % 1000;
    if (milli < 0) { milli += 1000; --secs; }
    std::int64_t days = secs / 86400;
    std::int64_t rem = secs % 86400;
    if (rem < 0) { rem += 86400; --days; }
    days += 719468;
    const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const std::int64_t doe = days - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    std::int64_t y = yoe + era * 400;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp = (5 * doy + 2) / 153;
    const std::int64_t d = doy - (153 * mp + 2) / 5 + 1;
    const std::int64_t m = mp + (mp < 10 ? 3 : -9);
    if (m <= 2) ++y;
    const auto two = [](std::int64_t v) { return (v < 10 ? L"0" : L"") + std::to_wstring(v); };
    std::wstring ms3 = std::to_wstring(milli);
    while (ms3.size() < 3) ms3.insert(ms3.begin(), L'0');
    return std::to_wstring(y) + L"-" + two(m) + L"-" + two(d) + L"T" + two(rem / 3600) + L":" + two(rem / 60 % 60) + L":" +
           two(rem % 60) + L"." + ms3 + L"Z";
}

inline std::wstring build_xpath(const XFilter& f)
{
    std::vector<std::wstring> parts;
    const auto any_of = [](std::wstring_view field_name, const std::vector<int>& vals) {
        std::wstring s = L"(";
        for (std::size_t i = 0; i < vals.size(); ++i) {
            if (i) s += L" or ";
            s += std::wstring(field_name) + L"=" + std::to_wstring(vals[i]);
        }
        return s + L")";
    };
    if (!f.levels.empty()) {
        std::vector<int> lv = f.levels;
        if (std::find(lv.begin(), lv.end(), 4) != lv.end() && std::find(lv.begin(), lv.end(), 0) == lv.end()) lv.push_back(0);
        parts.push_back(any_of(L"Level", lv));
    }
    if (!f.provider.empty()) {
        std::wstring p;
        for (wchar_t c : f.provider)
            if (c != L'\'' && c != L'"') p += c;
        parts.push_back(L"Provider[@Name='" + p + L"']");
    }
    if (!f.ids.empty()) parts.push_back(any_of(L"EventID", f.ids));
    if (f.from_ms > 0 || f.to_ms > 0) {
        std::wstring t = L"TimeCreated[";
        if (f.from_ms > 0) t += L"@SystemTime>='" + iso_utc(f.from_ms) + L"'";
        if (f.from_ms > 0 && f.to_ms > 0) t += L" and ";
        if (f.to_ms > 0) t += L"@SystemTime<='" + iso_utc(f.to_ms) + L"'";
        parts.push_back(t + L"]");
    }
    if (f.pid) parts.push_back(L"Execution[@ProcessID=" + std::to_wstring(f.pid) + L"]");
    if (parts.empty()) return L"*";
    std::wstring s = L"*[System[";
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i) s += L" and ";
        s += parts[i];
    }
    return s + L"]]";
}

inline std::wstring build_query_list(std::span<const std::wstring> channels, std::wstring_view xpath)
{
    std::wstring s = L"<QueryList><Query Id=\"0\">";
    for (const auto& c : channels)
        s += L"<Select Path=\"" + xml_escape(c) + L"\">" + xml_escape(xpath) + L"</Select>";
    return s + L"</Query></QueryList>";
}

// ---------------------------------------------------------------------------
// Crash stories

enum class Kind : std::uint8_t { App, Service, System, Hardware, Display, Disk };
enum class Back : std::uint8_t { Unknown, Yes, No, Again };

struct Story {
    std::int64_t t = 0;               // first occurrence
    std::int64_t last = 0;
    Kind kind = Kind::App;
    Back back = Back::Unknown;
    std::wstring what, how, detail, back_text;
    std::size_t count = 1;
    std::uint32_t pid = 0;
    std::uint64_t stop_code = 0;
    std::size_t trigger = 0;
    std::vector<std::size_t> before;  // context events, ascending
};

namespace detail {

inline std::size_t lower_index(std::span<const Record> ev, std::int64_t t)
{
    const auto it = std::lower_bound(ev.begin(), ev.end(), t, [](const Record& r, std::int64_t v) { return r.t_ms < v; });
    return std::size_t(it - ev.begin());
}

inline std::wstring seconds_text(std::int64_t ms)
{
    const std::int64_t s = std::max<std::int64_t>(0, ms / 1000);
    if (s < 120) return std::to_wstring(s) + L"s";
    if (s < 7200) return std::to_wstring(s / 60) + L"m";
    return std::to_wstring(s / 3600) + L"h";
}

} // namespace detail

inline std::vector<Story> build_crash_stories(std::span<const Record> ev, std::int64_t before_ms = 60000, std::size_t max_before = 8)
{
    constexpr std::int64_t fold_window = 10 * 60000;
    std::vector<Story> out;
    std::vector<bool> consumed(ev.size(), false);
    std::vector<std::int64_t> anchors;   // per story: when "before" ends

    const auto find_open = [&](Kind k, std::wstring_view what, std::int64_t t) -> Story* {
        for (auto it = out.rbegin(); it != out.rend(); ++it) {
            if (t - it->last > fold_window) break;
            if (it->kind == k && ieq(it->what, what)) return &*it;
        }
        return nullptr;
    };
    const auto push = [&](Story s, std::int64_t anchor) -> Story& {
        out.push_back(std::move(s));
        anchors.push_back(anchor);
        return out.back();
    };
    // Bugcheck code and dump from a WER-SystemErrorReporting 1001 near t.
    const auto bugcheck_near = [&](std::size_t from_i, std::int64_t t0, std::int64_t t1, std::uint64_t& code, std::wstring& dump) {
        for (std::size_t j = from_i; j < ev.size() && ev[j].t_ms <= t1; ++j) {
            if (ev[j].t_ms < t0 || ev[j].tag != Tag::BugCheck || consumed[j]) continue;
            if (const auto c = parse_number(field_or(ev[j], L"param1", 0))) code = *c;
            dump = std::wstring(trim(field_or(ev[j], L"param2", 1)));
            consumed[j] = true;
            return true;
        }
        return false;
    };
    const auto system_anchor = [&](std::size_t i) {
        // A Kernel-Power 41 is written during the next boot. The crash happened
        // at the last thing the previous session logged, before the boot marker.
        std::int64_t boot_t = ev[i].t_ms;
        for (std::size_t j = i; j-- > 0;) {
            if (ev[i].t_ms - ev[j].t_ms > 10 * 60000) break;
            if (ev[j].tag == Tag::BootStart || ev[j].tag == Tag::LogStart) {
                boot_t = ev[j].t_ms;
                break;
            }
        }
        const std::size_t b = detail::lower_index(ev, boot_t);
        return b > 0 ? ev[b - 1].t_ms : boot_t;
    };

    for (std::size_t i = 0; i < ev.size(); ++i) {
        const Record& r = ev[i];
        switch (r.tag) {
        case Tag::AppCrash:
        case Tag::AppHang: {
            const std::wstring app(trim(field_or(r, L"AppName", 0)));
            const std::wstring what = app.empty() ? std::wstring(L"application") : app;
            if (Story* s = find_open(Kind::App, what, r.t_ms)) {
                ++s->count;
                s->last = r.t_ms;
                continue;
            }
            Story s;
            s.t = s.last = r.t_ms;
            s.kind = Kind::App;
            s.what = what;
            s.trigger = i;
            if (r.tag == Tag::AppCrash) {
                const auto module = trim(field_or(r, L"ModuleName", 3));
                const auto code = trim(field_or(r, L"ExceptionCode", 6));
                s.how = L"crashed";
                if (!code.empty()) s.how += L": exception " + std::wstring(code);
                if (!module.empty()) s.how += L" in " + std::wstring(module);
                if (const auto p = parse_number(field_or(r, L"ProcessId", 8))) s.pid = std::uint32_t(*p);
                const auto path = trim(field(r, L"AppPath"));
                if (!path.empty()) s.detail = std::wstring(path);
            } else {
                s.how = L"stopped responding (hang)";
                if (const auto p = parse_number(field_or(r, L"ProcessId", 2))) s.pid = std::uint32_t(*p);
            }
            push(std::move(s), r.t_ms);
            break;
        }
        case Tag::WerReport: {
            const auto name = trim(field_at(r, 2));
            const std::wstring app(trim(field_at(r, 5)));
            bool merged = false;
            for (auto it = out.rbegin(); it != out.rend(); ++it) {
                if (r.t_ms - it->last > 120000) break;
                if (it->kind == Kind::App && !app.empty() && ieq(it->what, app)) {
                    if (it->detail.empty()) it->detail = L"wer bucket " + std::wstring(trim(field_at(r, 0)));
                    merged = true;
                    break;
                }
            }
            if (merged) break;
            // WER 1001 covers every report type (crashpad logs, update failures);
            // only real crash and hang buckets make a story.
            const bool bex = name.size() >= 3 && ieq(name.substr(0, 3), L"BEX");
            if (!(icontains(name, L"appcrash") || icontains(name, L"apphang") || bex)) break;
            const std::wstring what = app.empty() ? std::wstring(L"application") : app;
            if (Story* s = find_open(Kind::App, what, r.t_ms)) {
                ++s->count;
                s->last = r.t_ms;
                break;
            }
            Story s;
            s.t = s.last = r.t_ms;
            s.kind = Kind::App;
            s.what = what;
            s.how = L"reported by windows error reporting: " + std::wstring(name);
            s.trigger = i;
            push(std::move(s), r.t_ms);
            break;
        }
        case Tag::KernelPower41: {
            std::uint64_t code = parse_number(field_or(r, L"BugcheckCode", 0)).value_or(0);
            std::wstring dump;
            std::uint64_t wer_code = 0;
            if (bugcheck_near(i, r.t_ms - 5 * 60000, r.t_ms + 30 * 60000, wer_code, dump) && wer_code) code = wer_code;
            Story s;
            s.t = s.last = r.t_ms;
            s.kind = Kind::System;
            s.what = L"system";
            s.trigger = i;
            s.stop_code = code;
            if (code) {
                const auto nm = bugcheck_name(code);
                s.how = L"blue screen: stop " + hex32(code) + (nm.empty() ? L"" : L" " + std::wstring(nm));
                s.detail = dump;
            } else {
                s.how = L"power loss or hard reset (no bugcheck recorded)";
            }
            s.back = Back::Yes;
            s.back_text = L"rebooted";
            const std::int64_t anchor = system_anchor(i);
            if (anchor < r.t_ms) s.back_text += L" after " + detail::seconds_text(r.t_ms - anchor) + L" down";
            push(std::move(s), anchor);
            break;
        }
        case Tag::BugCheck: {
            if (consumed[i]) break;
            const std::uint64_t code = parse_number(field_or(r, L"param1", 0)).value_or(0);
            const std::wstring dump(trim(field_or(r, L"param2", 1)));
            bool merged = false;
            for (auto it = out.rbegin(); it != out.rend(); ++it) {
                if (r.t_ms - it->last > 30 * 60000) break;
                if (it->kind == Kind::System) {
                    if (!it->stop_code && code) {
                        it->stop_code = code;
                        const auto nm = bugcheck_name(code);
                        it->how = L"blue screen: stop " + hex32(code) + (nm.empty() ? L"" : L" " + std::wstring(nm));
                    }
                    if (it->detail.empty()) it->detail = dump;
                    merged = true;
                    break;
                }
            }
            if (merged) break;
            Story s;
            s.t = s.last = r.t_ms;
            s.kind = Kind::System;
            s.what = L"system";
            s.stop_code = code;
            const auto nm = bugcheck_name(code);
            s.how = L"blue screen: stop " + hex32(code) + (nm.empty() ? L"" : L" " + std::wstring(nm));
            s.detail = dump;
            s.back = Back::Yes;
            s.back_text = L"rebooted";
            s.trigger = i;
            push(std::move(s), system_anchor(i));
            break;
        }
        case Tag::ScmCrash: {
            const std::wstring svc(trim(field_or(r, L"param1", 0)));
            if (Story* s = find_open(Kind::Service, svc, r.t_ms)) {
                ++s->count;
                s->last = r.t_ms;
                s->trigger = i;
                break;
            }
            Story s;
            s.t = s.last = r.t_ms;
            s.kind = Kind::Service;
            s.what = svc.empty() ? std::wstring(L"service") : svc;
            s.trigger = i;
            if (r.id == 7031) {
                const auto action = trim(field_or(r, L"param5", 4));
                s.how = L"terminated unexpectedly";
                if (!action.empty()) s.detail = L"recovery: " + std::wstring(action);
            } else {
                s.how = L"terminated unexpectedly (no recovery action)";
            }
            push(std::move(s), r.t_ms);
            break;
        }
        case Tag::Whea: {
            if (r.level == 0 || r.level > 2) break;   // corrected errors are warnings and arrive in floods
            const std::wstring what = L"hardware";
            if (Story* s = find_open(Kind::Hardware, what, r.t_ms)) {
                ++s->count;
                s->last = r.t_ms;
                break;
            }
            Story s;
            s.t = s.last = r.t_ms;
            s.kind = Kind::Hardware;
            s.what = what;
            s.how = r.message.empty() ? std::wstring(L"hardware error reported by whea") : first_line(r.message, 160);
            s.trigger = i;
            push(std::move(s), r.t_ms);
            break;
        }
        case Tag::DisplayTdr: {
            const std::wstring drv(trim(field_at(r, 0)));
            const std::wstring what = drv.empty() ? std::wstring(L"display driver") : drv;
            if (Story* s = find_open(Kind::Display, what, r.t_ms)) {
                ++s->count;
                s->last = r.t_ms;
                break;
            }
            Story s;
            s.t = s.last = r.t_ms;
            s.kind = Kind::Display;
            s.what = what;
            s.how = L"display driver stopped responding";
            s.back = Back::Yes;
            s.back_text = L"recovered";
            s.trigger = i;
            push(std::move(s), r.t_ms);
            break;
        }
        case Tag::Disk:
        case Tag::Ntfs: {
            std::wstring what = r.tag == Tag::Disk ? L"disk" : L"ntfs";
            const auto dev = trim(field_at(r, 0));
            if (!dev.empty() && dev.size() < 80) what += L" " + std::wstring(dev);
            if (Story* s = find_open(Kind::Disk, what, r.t_ms)) {
                ++s->count;
                s->last = r.t_ms;
                break;
            }
            Story s;
            s.t = s.last = r.t_ms;
            s.kind = Kind::Disk;
            s.what = what;
            s.how = r.message.empty() ? (L"event " + std::to_wstring(r.id)) : first_line(r.message, 160);
            s.trigger = i;
            push(std::move(s), r.t_ms);
            break;
        }
        default:
            break;
        }
    }

    for (std::size_t k = 0; k < out.size(); ++k) {
        Story& s = out[k];
        // Did it come back.
        if (s.kind == Kind::Service) {
            for (std::size_t j = s.trigger + 1; j < ev.size() && ev[j].t_ms - s.last <= fold_window; ++j) {
                if (ev[j].tag == Tag::ScmState && ieq(trim(field_or(ev[j], L"param1", 0)), s.what) &&
                    icontains(field_or(ev[j], L"param2", 1), L"running")) {
                    s.back = Back::Yes;
                    s.back_text = L"running again after " + detail::seconds_text(ev[j].t_ms - s.last);
                    break;
                }
            }
            if (s.back == Back::Unknown) {
                s.back = s.count > 1 ? Back::Again : Back::No;
                s.back_text = s.count > 1 ? (L"died " + std::to_wstring(s.count) + L" times") : L"not seen running again";
            }
        } else if (s.kind == Kind::App || s.kind == Kind::Disk || s.kind == Kind::Hardware) {
            if (s.count > 1) {
                s.back = Back::Again;
                s.back_text = L"happened " + std::to_wstring(s.count) + L" times";
            } else if (s.back == Back::Unknown) {
                s.back_text = s.kind == Kind::App ? L"no repeat crash" : L"once";
            }
        } else if (s.kind == Kind::Display && s.count > 1) {
            s.back = Back::Again;
            s.back_text = L"recovered, " + std::to_wstring(s.count) + L" times";
        }

        // What came right before. Warnings and errors are the useful context;
        // fall back to anything when the window holds none.
        const std::int64_t anchor = anchors[k];
        const std::size_t lo = detail::lower_index(ev, anchor - before_ms);
        const std::size_t hi = std::min(ev.size(), detail::lower_index(ev, anchor + 1));
        std::vector<std::size_t> loud, any;
        for (std::size_t j = lo; j < hi; ++j) {
            if (j == s.trigger) continue;
            any.push_back(j);
            if (ev[j].level >= 1 && ev[j].level <= 3) loud.push_back(j);
        }
        auto& pick = loud.empty() ? any : loud;
        if (pick.size() > max_before) pick.erase(pick.begin(), pick.end() - std::ptrdiff_t(max_before));
        s.before = std::move(pick);
    }

    std::sort(out.begin(), out.end(), [](const Story& a, const Story& b) { return a.t > b.t; });
    return out;
}

// ---------------------------------------------------------------------------
// Boot ledger

enum class Ending : std::uint8_t { Running, Clean, Unexpected, PowerLoss, Crash, Unknown };

struct SlowItem {
    Tag kind = Tag::SlowApp;
    std::wstring name;
    std::uint32_t ms = 0;
};

struct Boot {
    std::int64_t start = 0, end = 0;
    bool partial = false;            // started before the loaded window
    Ending ending = Ending::Unknown;
    std::uint32_t boot_ms = 0;
    std::uint64_t stop_code = 0;
    std::vector<SlowItem> slow;
};

inline std::wstring_view ending_text(Ending e)
{
    switch (e) {
    case Ending::Running: return L"running";
    case Ending::Clean: return L"clean shutdown";
    case Ending::Unexpected: return L"unexpected shutdown";
    case Ending::PowerLoss: return L"power loss or hard reset";
    case Ending::Crash: return L"crash";
    case Ending::Unknown: break;
    }
    return L"unknown";
}

inline std::vector<Boot> build_boot_ledger(std::span<const Record> ev)
{
    std::vector<Boot> out;
    if (ev.empty()) return out;

    std::vector<std::int64_t> starts;
    for (const auto& r : ev)
        if (r.tag == Tag::BootStart) starts.push_back(r.t_ms);
    // EventLog 6005 stands in where Kernel-General 12 is missing (older logs, trimmed System channel).
    for (const auto& r : ev) {
        if (r.tag != Tag::LogStart) continue;
        const bool covered = std::any_of(starts.begin(), starts.end(), [&](std::int64_t s) { return std::llabs(s - r.t_ms) <= 3 * 60000; });
        if (!covered) starts.push_back(r.t_ms);
    }
    std::sort(starts.begin(), starts.end());

    if (starts.empty() || ev.front().t_ms < starts.front() - 60000) {
        Boot b;
        b.start = ev.front().t_ms;
        b.partial = true;
        out.push_back(b);
    }
    for (const auto s : starts) {
        Boot b;
        b.start = s;
        out.push_back(b);
    }

    for (std::size_t k = 0; k < out.size(); ++k) {
        Boot& b = out[k];
        const bool has_next = k + 1 < out.size();
        const std::int64_t next = has_next ? out[k + 1].start : std::numeric_limits<std::int64_t>::max();
        const std::size_t lo = detail::lower_index(ev, b.start);
        const std::size_t hi = has_next ? detail::lower_index(ev, next) : ev.size();
        bool clean = false;
        for (std::size_t j = lo; j < hi; ++j) {
            const Record& r = ev[j];
            switch (r.tag) {
            case Tag::BootStop:
            case Tag::LogStop:
                if (!clean) {
                    clean = true;
                    b.end = r.t_ms;
                }
                break;
            case Tag::BootPerf:
                if (!b.boot_ms) {
                    const auto v = parse_number(field(r, L"BootTime"));
                    const auto m = parse_number(field(r, L"MainPathBootTime"));
                    b.boot_ms = std::uint32_t(v ? *v : m.value_or(0));
                }
                break;
            case Tag::SlowApp:
            case Tag::SlowDriver:
            case Tag::SlowService: {
                SlowItem it;
                it.kind = r.tag;
                auto nm = trim(field(r, L"FriendlyName"));
                if (nm.empty()) nm = trim(field(r, L"Name"));
                if (nm.empty()) nm = trim(field(r, L"FileName"));
                it.name = std::wstring(nm);
                const auto total = parse_number(field(r, L"TotalTime"));
                it.ms = std::uint32_t(total ? *total : parse_number(field(r, L"DegradationTime")).value_or(0));
                b.slow.push_back(std::move(it));
                break;
            }
            default:
                break;
            }
        }
        std::sort(b.slow.begin(), b.slow.end(), [](const SlowItem& a, const SlowItem& c) { return a.ms > c.ms; });
        if (b.slow.size() > 8) b.slow.resize(8);

        if (clean) {
            b.ending = Ending::Clean;
            continue;
        }
        if (!has_next) {
            b.ending = Ending::Running;
            b.end = ev.back().t_ms;
            continue;
        }
        b.end = hi > lo ? ev[hi - 1].t_ms : b.start;
        // How this boot ended is written at the start of the next one.
        const std::size_t nlo = hi;
        bool kp41 = false, unexpected = false;
        std::uint64_t code = 0;
        for (std::size_t j = nlo; j < ev.size() && ev[j].t_ms <= next + 30 * 60000; ++j) {
            const Record& r = ev[j];
            if (r.tag == Tag::KernelPower41 && r.t_ms <= next + 10 * 60000) {
                kp41 = true;
                if (const auto c = parse_number(field_or(r, L"BugcheckCode", 0)); c && *c) code = *c;
            } else if (r.tag == Tag::LogUnexpected && r.t_ms <= next + 10 * 60000) {
                unexpected = true;
            } else if (r.tag == Tag::BugCheck && !code) {
                if (const auto c = parse_number(field_or(r, L"param1", 0))) code = *c;
            }
        }
        if (code) {
            b.ending = Ending::Crash;
            b.stop_code = code;
        } else if (kp41) {
            b.ending = Ending::PowerLoss;
        } else if (unexpected) {
            b.ending = Ending::Unexpected;
        } else {
            b.ending = Ending::Unknown;
        }
    }

    std::reverse(out.begin(), out.end());
    return out;
}

} // namespace ring0::evt
