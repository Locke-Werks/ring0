// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Pure decoding for the devices view: problem codes in plain words, DEVPROPERTY
// values as text, CfgMgr32 resource descriptors, driver image paths and the
// connection tree order. Header-only so the tests need nothing but this file.

#include <windows.h>
#include <cfgmgr32.h>
#include <devpropdef.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <format>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ring0::dev {

// The text Device Manager hides behind "code N", rewritten as what it means for
// the person looking at it.
inline std::wstring problem_text(std::uint32_t code)
{
    switch (code) {
    case 0: return {};
    case 1: return L"not configured: no driver has been set up for it";
    case 2: return L"windows could not load the driver for it";
    case 3: return L"the driver may be damaged, or the system ran short of memory";
    case 4: return L"a driver or the registry reported something wrong about it";
    case 5: return L"the driver asked for a resource windows does not know how to give out";
    case 6: return L"its firmware settings clash with another device";
    case 7: return L"a filter driver failed to load for it";
    case 8: return L"the driver loader for it is missing";
    case 9: return L"the firmware reports resources for it that make no sense";
    case 10: return L"it cannot start; the driver or the hardware refused";
    case 11: return L"it failed while being started";
    case 12: return L"not enough free resources; another device holds what it needs";
    case 13: return L"windows could not confirm its resources";
    case 14: return L"needs a restart to finish setting up";
    case 15: return L"stuck being re-enumerated";
    case 16: return L"windows cannot tell every resource it uses";
    case 17: return L"its driver asks for a resource type windows does not know";
    case 18: return L"its drivers need reinstalling";
    case 19: return L"its registry configuration is damaged or incomplete";
    case 20: return L"a legacy loader failed";
    case 21: return L"windows is removing it";
    case 22: return L"disabled";
    case 23: return L"its loader is not ready";
    case 24: return L"not present, not working, or missing its drivers";
    case 25:
    case 26: return L"still being set up; it will finish after a restart";
    case 27: return L"windows could not give it the resources it asks for";
    case 28: return L"no driver is installed for it";
    case 29: return L"disabled in firmware: the hardware did not give it resources";
    case 30: return L"it needs an interrupt that another device will not share";
    case 31: return L"windows could not load the drivers it needs";
    case 32: return L"its driver service is disabled";
    case 33: return L"windows could not work out which resources it needs";
    case 34: return L"its resources have to be set by hand";
    case 35: return L"the firmware lacks the information needed to set it up";
    case 36: return L"its interrupt could not be translated";
    case 37: return L"the driver failed while starting up (DriverEntry returned an error)";
    case 38: return L"an earlier copy of the driver is still loaded";
    case 39: return L"the driver is damaged or missing";
    case 40: return L"the driver's service key is damaged";
    case 41: return L"the driver loaded but found no hardware";
    case 42: return L"a duplicate of it already exists";
    case 43: return L"the driver or hardware reported a failure and was stopped";
    case 44: return L"an application or service shut it down";
    case 45: return L"not connected right now";
    case 46: return L"unavailable while windows shuts down";
    case 47: return L"prepared for safe removal; unplug it or restart";
    case 48: return L"the driver is blocked from loading because it is known to cause problems";
    case 49: return L"the system registry hive is too large to start more devices";
    case 50: return L"windows could not apply all of its properties";
    case 51: return L"waiting for another device to start first";
    case 52: return L"windows cannot verify the driver's signature";
    case 53: return L"reserved for the kernel debugger";
    case 54: return L"it failed and is being reset";
    case 55: return L"waiting for the console to be unlocked";
    case 56: return L"waiting on a network or class configuration";
    case 57: return L"could not be assigned to a guest";
    default: return std::format(L"problem code {}", code);
    }
}

// Words for the DN_* flags worth showing; the raw bits stay available as a property.
inline std::vector<std::wstring> status_words(std::uint32_t s)
{
    std::vector<std::wstring> out;
    if (s & DN_STARTED) out.push_back(L"started");
    if (s & DN_DRIVER_LOADED) out.push_back(L"driver loaded");
    if (s & DN_DISABLEABLE) out.push_back(L"can be disabled");
    if (s & DN_REMOVABLE) out.push_back(L"removable");
    if (s & DN_NO_SHOW_IN_DM) out.push_back(L"hidden");
    if (s & DN_ROOT_ENUMERATED) out.push_back(L"root enumerated");
    if (s & DN_HAS_PROBLEM) out.push_back(L"has a problem");
    if (s & DN_PRIVATE_PROBLEM) out.push_back(L"private problem");
    if (s & DN_NEED_RESTART) out.push_back(L"needs restart");
    if (s & DN_WILL_BE_REMOVED) out.push_back(L"being removed");
    return out;
}

inline std::wstring guid_text(const GUID& g)
{
    return std::format(L"{{{:08X}-{:04X}-{:04X}-{:02X}{:02X}-{:02X}{:02X}{:02X}{:02X}{:02X}{:02X}}}",
                       g.Data1, g.Data2, g.Data3, g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
                       g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
}

// FILETIME (100 ns since 1601) to a local-independent "yyyy-mm-dd hh:mm" in UTC.
// Driver dates are stored as midnight UTC, so the time part is dropped when zero.
inline std::wstring filetime_text(std::uint64_t ft)
{
    if (!ft) return {};
    FILETIME f{DWORD(ft & 0xffffffffu), DWORD(ft >> 32)};
    SYSTEMTIME st{};
    if (!FileTimeToSystemTime(&f, &st)) return {};
    if (st.wHour == 0 && st.wMinute == 0 && st.wSecond == 0)
        return std::format(L"{:04}-{:02}-{:02}", st.wYear, st.wMonth, st.wDay);
    return std::format(L"{:04}-{:02}-{:02} {:02}:{:02} utc", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
}

// Splits a REG_MULTI_SZ style buffer. Stops at the empty string that ends the list.
inline std::vector<std::wstring> split_multi(const wchar_t* p, std::size_t chars)
{
    std::vector<std::wstring> out;
    std::size_t i = 0;
    while (i < chars && p[i]) {
        std::size_t j = i;
        while (j < chars && p[j]) ++j;
        out.emplace_back(p + i, j - i);
        i = j + 1;
    }
    return out;
}

template <class T>
inline bool read_pod(const std::uint8_t* data, std::size_t size, T& out)
{
    if (size < sizeof(T)) return false;
    std::memcpy(&out, data, sizeof(T));
    return true;
}

// One DEVPROPERTY value as display text. Arrays of fixed-size types are joined
// with commas; unknown types fall back to hex so nothing is silently dropped.
inline std::wstring format_property(DEVPROPTYPE type, const std::uint8_t* data, std::size_t size)
{
    const DEVPROPTYPE base = type & DEVPROP_MASK_TYPE;
    const DEVPROPTYPE mod = type & DEVPROP_MASK_TYPEMOD;
    auto hex = [&] {
        std::wstring s;
        const std::size_t n = std::min<std::size_t>(size, 256);
        for (std::size_t i = 0; i < n; ++i) s += std::format(L"{}{:02x}", i ? L" " : L"", data[i]);
        if (n < size) s += std::format(L" ... ({} bytes)", size);
        return s;
    };
    if (mod == DEVPROP_TYPEMOD_LIST && (base == DEVPROP_TYPE_STRING || base == DEVPROP_TYPE_STRING_INDIRECT)) {
        const auto parts = split_multi(reinterpret_cast<const wchar_t*>(data), size / sizeof(wchar_t));
        std::wstring s;
        for (const auto& p : parts) s += (s.empty() ? L"" : L"\n") + p;
        return s;
    }
    if (mod == DEVPROP_TYPEMOD_ARRAY && base == DEVPROP_TYPE_BYTE) return hex();

    auto one = [&](const std::uint8_t* p, std::size_t n, std::size_t& used) -> std::wstring {
        used = n;
        switch (base) {
        case DEVPROP_TYPE_EMPTY:
        case DEVPROP_TYPE_NULL: used = n; return {};
        case DEVPROP_TYPE_SBYTE: { std::int8_t v; used = 1; return read_pod(p, n, v) ? std::to_wstring(v) : L""; }
        case DEVPROP_TYPE_BYTE: { std::uint8_t v; used = 1; return read_pod(p, n, v) ? std::to_wstring(v) : L""; }
        case DEVPROP_TYPE_INT16: { std::int16_t v; used = 2; return read_pod(p, n, v) ? std::to_wstring(v) : L""; }
        case DEVPROP_TYPE_UINT16: { std::uint16_t v; used = 2; return read_pod(p, n, v) ? std::to_wstring(v) : L""; }
        case DEVPROP_TYPE_INT32: { std::int32_t v; used = 4; return read_pod(p, n, v) ? std::to_wstring(v) : L""; }
        case DEVPROP_TYPE_UINT32: {
            std::uint32_t v; used = 4;
            return read_pod(p, n, v) ? std::format(L"{} (0x{:08x})", v, v) : L"";
        }
        case DEVPROP_TYPE_INT64: { std::int64_t v; used = 8; return read_pod(p, n, v) ? std::to_wstring(v) : L""; }
        case DEVPROP_TYPE_UINT64: { std::uint64_t v; used = 8; return read_pod(p, n, v) ? std::format(L"{} (0x{:x})", v, v) : L""; }
        case DEVPROP_TYPE_FLOAT: { float v; used = 4; return read_pod(p, n, v) ? std::format(L"{}", v) : L""; }
        case DEVPROP_TYPE_DOUBLE: { double v; used = 8; return read_pod(p, n, v) ? std::format(L"{}", v) : L""; }
        case DEVPROP_TYPE_BOOLEAN: { std::uint8_t v; used = 1; return read_pod(p, n, v) ? (v ? L"true" : L"false") : L""; }
        case DEVPROP_TYPE_GUID: { GUID g; used = sizeof(GUID); return read_pod(p, n, g) ? guid_text(g) : L""; }
        case DEVPROP_TYPE_FILETIME: { std::uint64_t v; used = 8; return read_pod(p, n, v) ? filetime_text(v) : L""; }
        case DEVPROP_TYPE_DEVPROPKEY: {
            DEVPROPKEY k; used = sizeof(DEVPROPKEY);
            return read_pod(p, n, k) ? std::format(L"{} {}", guid_text(k.fmtid), k.pid) : L"";
        }
        case DEVPROP_TYPE_DEVPROPTYPE: { std::uint32_t v; used = 4; return read_pod(p, n, v) ? std::format(L"type 0x{:x}", v) : L""; }
        case DEVPROP_TYPE_ERROR: { std::uint32_t v; used = 4; return read_pod(p, n, v) ? std::format(L"win32 error {}", v) : L""; }
        case DEVPROP_TYPE_NTSTATUS: { std::uint32_t v; used = 4; return read_pod(p, n, v) ? std::format(L"ntstatus 0x{:08x}", v) : L""; }
        case DEVPROP_TYPE_STRING:
        case DEVPROP_TYPE_SECURITY_DESCRIPTOR_STRING:
        case DEVPROP_TYPE_STRING_INDIRECT: {
            std::wstring s(reinterpret_cast<const wchar_t*>(p), n / sizeof(wchar_t));
            while (!s.empty() && s.back() == L'\0') s.pop_back();
            used = n;
            return s;
        }
        default: used = n; return hex();
        }
    };

    if (mod == DEVPROP_TYPEMOD_ARRAY) {
        std::wstring s;
        std::size_t off = 0;
        while (off < size) {
            std::size_t used = 0;
            const auto t = one(data + off, size - off, used);
            if (used == 0 || used > size - off) break;
            s += (s.empty() ? L"" : L", ") + t;
            off += used;
        }
        return s;
    }
    std::size_t used = 0;
    return one(data, size, used);
}

struct ResourceText {
    std::wstring kind;      // "irq", "dma", "io", "memory", "bus"
    std::wstring text;
    std::uint64_t start = 0;
    std::uint64_t end = 0;
};

// The fixed header of one CM_Get_Res_Des_Data buffer as a range. Interrupts with
// values that read negative as 32-bit signed are message-signaled vectors, shown
// the way Device Manager shows them.
inline bool decode_resource(RESOURCEID type, const std::uint8_t* data, std::size_t size, ResourceText& out)
{
    switch (type) {
    case ResType_Mem: {
        MEM_DES d{};
        if (!read_pod(data, size, d)) return false;
        out = {L"memory", std::format(L"0x{:016X} - 0x{:016X}", d.MD_Alloc_Base, d.MD_Alloc_End),
               d.MD_Alloc_Base, d.MD_Alloc_End};
        return true;
    }
    case ResType_MemLarge: {
        MEM_LARGE_DES d{};
        if (!read_pod(data, size, d)) return false;
        out = {L"memory", std::format(L"0x{:016X} - 0x{:016X}", d.MLD_Alloc_Base, d.MLD_Alloc_End),
               d.MLD_Alloc_Base, d.MLD_Alloc_End};
        return true;
    }
    case ResType_IO: {
        IO_DES d{};
        if (!read_pod(data, size, d)) return false;
        out = {L"io", std::format(L"0x{:04X} - 0x{:04X}", d.IOD_Alloc_Base, d.IOD_Alloc_End),
               d.IOD_Alloc_Base, d.IOD_Alloc_End};
        return true;
    }
    case ResType_DMA: {
        DMA_DES d{};
        if (!read_pod(data, size, d)) return false;
        out = {L"dma", std::format(L"channel {}", d.DD_Alloc_Chan), d.DD_Alloc_Chan, d.DD_Alloc_Chan};
        return true;
    }
    case ResType_IRQ: {
        IRQ_DES d{};
        if (!read_pod(data, size, d)) return false;
        const auto signed_num = static_cast<std::int32_t>(d.IRQD_Alloc_Num);
        out = {L"irq",
               signed_num < 0 ? std::format(L"{} (message signaled)", signed_num) : std::format(L"{}", d.IRQD_Alloc_Num),
               d.IRQD_Alloc_Num, d.IRQD_Alloc_Num};
        return true;
    }
    case ResType_BusNumber: {
        BUSNUMBER_DES d{};
        if (!read_pod(data, size, d)) return false;
        out = {L"bus", std::format(L"{} - {}", d.BUSD_Alloc_Base, d.BUSD_Alloc_End), d.BUSD_Alloc_Base, d.BUSD_Alloc_End};
        return true;
    }
    default: return false;
    }
}

inline std::wstring lower(std::wstring_view s)
{
    std::wstring out(s);
    for (auto& c : out) c = static_cast<wchar_t>(std::towlower(c));
    return out;
}

// Only third-party packages ("oemN.inf") may be removed from the driver store.
// A bare name is required so a path can never reach SetupUninstallOEMInf.
inline bool is_oem_inf(std::wstring_view name)
{
    const auto l = lower(name);
    if (l.size() < 8 || !l.starts_with(L"oem") || !l.ends_with(L".inf")) return false;
    const auto digits = std::wstring_view(l).substr(3, l.size() - 7);
    return !digits.empty() && std::all_of(digits.begin(), digits.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
}

// A driver service ImagePath as a file path. Kernel drivers use NT-style forms the
// shell cannot open: "\SystemRoot\...", "System32\..." relative to the Windows
// folder, "\??\C:\..." and an empty value meaning System32\drivers\<service>.sys.
inline std::wstring driver_image_path(std::wstring_view image, std::wstring_view service, std::wstring_view windir)
{
    std::wstring p(image);
    while (!p.empty() && p.front() == L' ') p.erase(p.begin());
    if (!p.empty() && p.front() == L'"') {
        const auto q = p.find(L'"', 1);
        p = p.substr(1, q == std::wstring::npos ? std::wstring::npos : q - 1);
    }
    std::wstring win(windir);
    while (!win.empty() && (win.back() == L'\\' || win.back() == L'/')) win.pop_back();
    if (p.empty()) return std::format(L"{}\\System32\\drivers\\{}.sys", win, service);
    const auto l = lower(p);
    if (l.starts_with(L"\\systemroot\\")) return win + p.substr(11);
    if (l.starts_with(L"%systemroot%\\")) return win + p.substr(12);
    if (l.starts_with(L"\\??\\")) return p.substr(4);
    if (l.starts_with(L"system32\\") || l.starts_with(L"syswow64\\")) return win + L"\\" + p;
    return p;
}

struct TreeInput {
    std::wstring id;
    std::wstring parent;
    std::wstring sort_key;
};

struct TreeSlot {
    int index = 0;   // into the input
    int depth = 0;
    int children = 0;
};

// Depth-first order of a forest given parent links, siblings sorted by key.
// Nodes whose parent is absent become roots. Each node is placed once, so a
// parent cycle (never valid, but the data comes from the registry) cannot loop.
inline std::vector<TreeSlot> tree_order(const std::vector<TreeInput>& in)
{
    std::unordered_map<std::wstring, int> idx;
    idx.reserve(in.size());
    for (int i = 0; i < int(in.size()); ++i) idx.emplace(lower(in[std::size_t(i)].id), i);
    std::vector<std::vector<int>> kids(in.size());
    std::vector<int> roots;
    for (int i = 0; i < int(in.size()); ++i) {
        const auto& n = in[std::size_t(i)];
        const auto it = n.parent.empty() ? idx.end() : idx.find(lower(n.parent));
        if (it == idx.end() || it->second == i) roots.push_back(i);
        else kids[std::size_t(it->second)].push_back(i);
    }
    auto by_key = [&](int a, int b) {
        const auto& ka = in[std::size_t(a)].sort_key;
        const auto& kb = in[std::size_t(b)].sort_key;
        return ka != kb ? lower(ka) < lower(kb) : a < b;
    };
    std::sort(roots.begin(), roots.end(), by_key);
    for (auto& k : kids) std::sort(k.begin(), k.end(), by_key);

    std::vector<TreeSlot> out;
    out.reserve(in.size());
    std::vector<char> placed(in.size(), 0);
    std::vector<std::pair<int, int>> stack;
    auto run = [&](int root) {
        stack.push_back({root, 0});
        while (!stack.empty()) {
            const auto [n, d] = stack.back();
            stack.pop_back();
            if (placed[std::size_t(n)]) continue;
            placed[std::size_t(n)] = 1;
            out.push_back({n, d, int(kids[std::size_t(n)].size())});
            const auto& k = kids[std::size_t(n)];
            for (auto it = k.rbegin(); it != k.rend(); ++it) stack.push_back({*it, d + 1});
        }
    };
    for (int r : roots) run(r);
    // Anything left sits on a cycle; surface it at the top level rather than lose it.
    for (int i = 0; i < int(in.size()); ++i) if (!placed[std::size_t(i)]) run(i);
    return out;
}

} // namespace ring0::dev
