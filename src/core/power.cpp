// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/power.hpp"

#include <windows.h>
#include <powrprof.h>
#include <setupapi.h>
#include <winioctl.h>
#include <batclass.h>

#include <cstring>

// powrprof.h documents these but the SDK in use only defines them for some
// target versions.
#ifndef ATTRIBUTE_HIDE
#define ATTRIBUTE_HIDE 0x00000001
#endif
#ifndef DEVICEPOWER_SETWAKEENABLED
#define DEVICEPOWER_SETWAKEENABLED 0x00000001
#endif
#ifndef DEVICEPOWER_CLEARWAKEENABLED
#define DEVICEPOWER_CLEARWAKEENABLED 0x00000002
#endif

namespace ring0::power {
namespace {

// Spelled out because winnt.h and devguid.h only declare these unless
// INITGUID is set, and no import library defines them.
constexpr GUID kNoSubgroupGuid = {0xfea3413e, 0x7e05, 0x4911, {0x9a, 0x71, 0x70, 0x03, 0x31, 0xf1, 0xc2, 0x94}};
constexpr GUID kBatteryClass   = {0x72631e54, 0x78a4, 0x11d0, {0xbc, 0xf7, 0x00, 0xaa, 0x00, 0xb7, 0xb3, 0x2a}};

GUID to_guid(const Guid& id)
{
    GUID g;
    std::memcpy(&g, id.data(), sizeof g);
    return g;
}

Guid to_id(const GUID& g)
{
    Guid id;
    std::memcpy(id.data(), &g, sizeof g);
    return id;
}

std::wstring message(DWORD code)
{
    wchar_t* buf = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, code, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::wstring s = n && buf ? trim(std::wstring_view(buf, n)) : L"error " + std::to_wstring(code);
    if (buf) LocalFree(buf);
    if (!s.empty() && s.back() == L'.') s.pop_back();
    return lower(s);
}

Result check(DWORD code)
{
    if (code == ERROR_SUCCESS) return {};
    return std::unexpected(message(code));
}

// The PowerRead* string calls all take a byte buffer and report the needed
// size the same way, so one wrapper serves names, descriptions and units.
template <class F>
std::wstring read_string(F&& call)
{
    DWORD size = 0;
    if (call(nullptr, &size) != ERROR_SUCCESS || size < sizeof(wchar_t)) return {};
    std::wstring s(size / sizeof(wchar_t), L'\0');
    if (call(reinterpret_cast<UCHAR*>(s.data()), &size) != ERROR_SUCCESS) return {};
    while (!s.empty() && s.back() == L'\0') s.pop_back();
    return s;
}

std::vector<GUID> enumerate(const GUID* scheme, const GUID* subgroup, POWER_DATA_ACCESSOR what)
{
    std::vector<GUID> out;
    for (ULONG i = 0;; ++i) {
        GUID g{};
        DWORD size = sizeof g;
        const DWORD r = PowerEnumerate(nullptr, scheme, subgroup, what, i, reinterpret_cast<UCHAR*>(&g), &size);
        if (r != ERROR_SUCCESS) break;
        out.push_back(g);
    }
    return out;
}

ValueShape shape_of(const GUID& sub, const GUID& set)
{
    ValueShape v;
    v.range = PowerIsSettingRangeDefined(&sub, &set) != FALSE;
    if (v.range) {
        DWORD x = 0;
        if (PowerReadValueMin(nullptr, &sub, &set, &x) == ERROR_SUCCESS) v.min = x;
        if (PowerReadValueMax(nullptr, &sub, &set, &x) == ERROR_SUCCESS) v.max = x;
        if (PowerReadValueIncrement(nullptr, &sub, &set, &x) == ERROR_SUCCESS) v.increment = x ? x : 1;
        v.units = read_string([&](UCHAR* b, DWORD* s) { return PowerReadValueUnitsSpecifier(nullptr, &sub, &set, b, s); });
        return v;
    }
    for (ULONG i = 0;; ++i) {
        ULONG type = 0;
        DWORD value = 0;
        DWORD size = sizeof value;
        if (PowerReadPossibleValue(nullptr, &sub, &set, &type, i, reinterpret_cast<UCHAR*>(&value), &size) != ERROR_SUCCESS)
            break;
        Option o;
        o.value = value;
        o.name = read_string([&](UCHAR* b, DWORD* s) { return PowerReadPossibleFriendlyName(nullptr, &sub, &set, i, b, s); });
        o.description = read_string([&](UCHAR* b, DWORD* s) { return PowerReadPossibleDescription(nullptr, &sub, &set, i, b, s); });
        v.options.push_back(std::move(o));
    }
    return v;
}

std::wstring name_or_known(std::wstring name, const GUID& g)
{
    if (!name.empty()) return name;
    const auto known = known_name(guid_text(to_id(g)));
    return known.empty() ? guid_text(to_id(g)) : std::wstring(known);
}

std::wstring system_exe(const wchar_t* exe)
{
    wchar_t dir[MAX_PATH];
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    return std::wstring(dir, n) + L"\\" + exe;
}

// Runs powercfg for the reports that have no API and returns its stdout. It
// writes in the OEM code page because it believes it has a console.
std::expected<std::wstring, std::wstring> powercfg(const std::wstring& args)
{
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return std::unexpected(message(GetLastError()));
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    const std::wstring exe = system_exe(L"powercfg.exe");
    std::wstring line = L"\"" + exe + L"\" " + args;
    const BOOL ok = CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    const DWORD launch_err = GetLastError();
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); return std::unexpected(message(launch_err)); }
    std::string bytes;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(rd, buf, sizeof buf, &got, nullptr) && got) bytes.append(buf, got);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, 15000);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    std::wstring text;
    if (!bytes.empty()) {
        const int n = MultiByteToWideChar(CP_OEMCP, 0, bytes.data(), int(bytes.size()), nullptr, 0);
        text.resize(std::size_t(n));
        MultiByteToWideChar(CP_OEMCP, 0, bytes.data(), int(bytes.size()), text.data(), n);
    }
    if (code != 0) return std::unexpected(lower(trim(text.empty() ? L"powercfg exited " + std::to_wstring(code) : text)));
    return text;
}

Result powercfg_ok(const std::wstring& args)
{
    auto r = powercfg(args);
    if (!r) return std::unexpected(r.error());
    return {};
}

using GetOverlayFn = DWORD(WINAPI*)(GUID*);
using SetOverlayFn = DWORD(WINAPI*)(GUID);

template <class Fn>
Fn powrprof_export(const char* name)
{
    HMODULE m = GetModuleHandleW(L"powrprof.dll");
    if (!m) return nullptr;
    return reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(m, name)));
}

std::optional<DWORD> reg_dword(const wchar_t* key, const wchar_t* value)
{
    DWORD v = 0, size = sizeof v;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, value, RRF_RT_REG_DWORD, nullptr, &v, &size) != ERROR_SUCCESS)
        return std::nullopt;
    return v;
}

constexpr wchar_t kSessionPower[] = L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power";
constexpr wchar_t kPower[] = L"SYSTEM\\CurrentControlSet\\Control\\Power";

} // namespace

std::optional<Guid> active_scheme()
{
    GUID* g = nullptr;
    if (PowerGetActiveScheme(nullptr, &g) != ERROR_SUCCESS || !g) return std::nullopt;
    const Guid id = to_id(*g);
    LocalFree(g);
    return id;
}

std::vector<Scheme> schemes()
{
    const auto act = active_scheme();
    std::vector<Scheme> out;
    for (const GUID& g : enumerate(nullptr, nullptr, ACCESS_SCHEME)) {
        Scheme s;
        s.id = to_id(g);
        s.name = name_or_known(read_string([&](UCHAR* b, DWORD* n) { return PowerReadFriendlyName(nullptr, &g, nullptr, nullptr, b, n); }), g);
        s.description = read_string([&](UCHAR* b, DWORD* n) { return PowerReadDescription(nullptr, &g, nullptr, nullptr, b, n); });
        s.active = act && *act == s.id;
        out.push_back(std::move(s));
    }
    return out;
}

std::vector<Subgroup> tree(const Guid& scheme)
{
    const GUID sg = to_guid(scheme);
    std::vector<GUID> subs = enumerate(&sg, nullptr, ACCESS_SUBGROUP);
    subs.push_back(kNoSubgroupGuid);
    std::vector<Subgroup> out;
    for (const GUID& sub : subs) {
        Subgroup grp;
        grp.id = to_id(sub);
        grp.name = name_or_known(read_string([&](UCHAR* b, DWORD* n) { return PowerReadFriendlyName(nullptr, &sg, &sub, nullptr, b, n); }), sub);
        grp.description = read_string([&](UCHAR* b, DWORD* n) { return PowerReadDescription(nullptr, &sg, &sub, nullptr, b, n); });
        grp.hidden = (PowerReadSettingAttributes(&sub, nullptr) & ATTRIBUTE_HIDE) != 0;
        for (const GUID& set : enumerate(&sg, &sub, ACCESS_INDIVIDUAL_SETTING)) {
            Setting s;
            s.subgroup = grp.id;
            s.id = to_id(set);
            s.name = name_or_known(read_string([&](UCHAR* b, DWORD* n) { return PowerReadFriendlyName(nullptr, &sg, &sub, &set, b, n); }), set);
            s.description = read_string([&](UCHAR* b, DWORD* n) { return PowerReadDescription(nullptr, &sg, &sub, &set, b, n); });
            s.hidden = (PowerReadSettingAttributes(&sub, &set) & ATTRIBUTE_HIDE) != 0;
            s.shape = shape_of(sub, set);
            DWORD v = 0;
            if (PowerReadACValueIndex(nullptr, &sg, &sub, &set, &v) == ERROR_SUCCESS) { s.ac = v; s.has_value = true; }
            if (PowerReadDCValueIndex(nullptr, &sg, &sub, &set, &v) == ERROR_SUCCESS) { s.dc = v; s.has_value = true; }
            grp.settings.push_back(std::move(s));
        }
        if (!grp.settings.empty()) out.push_back(std::move(grp));
    }
    return out;
}

Result write_value(const Guid& scheme, const Guid& subgroup, const Guid& setting, bool ac, std::uint32_t value)
{
    const GUID sg = to_guid(scheme), sub = to_guid(subgroup), set = to_guid(setting);
    const DWORD r = ac ? PowerWriteACValueIndex(nullptr, &sg, &sub, &set, value)
                       : PowerWriteDCValueIndex(nullptr, &sg, &sub, &set, value);
    if (r != ERROR_SUCCESS) return std::unexpected(message(r));
    if (active_scheme() == scheme) return check(PowerSetActiveScheme(nullptr, &sg));
    return {};
}

Result set_hidden(const Guid& subgroup, const Guid& setting, bool hidden)
{
    const GUID sub = to_guid(subgroup), set = to_guid(setting);
    const DWORD attrs = PowerReadSettingAttributes(&sub, &set);
    return check(PowerWriteSettingAttributes(&sub, &set, hidden ? attrs | ATTRIBUTE_HIDE : attrs & ~DWORD(ATTRIBUTE_HIDE)));
}

Result set_active(const Guid& scheme)
{
    const GUID g = to_guid(scheme);
    return check(PowerSetActiveScheme(nullptr, &g));
}

std::expected<Guid, std::wstring> duplicate(const Guid& source, const std::wstring& name)
{
    const GUID src = to_guid(source);
    GUID* dst = nullptr;
    if (const DWORD r = PowerDuplicateScheme(nullptr, &src, &dst); r != ERROR_SUCCESS || !dst)
        return std::unexpected(message(r));
    const Guid id = to_id(*dst);
    LocalFree(dst);
    if (!name.empty()) {
        if (auto r = rename(id, name); !r) return std::unexpected(r.error());
    }
    return id;
}

Result rename(const Guid& scheme, const std::wstring& name)
{
    const GUID g = to_guid(scheme);
    auto* bytes = reinterpret_cast<UCHAR*>(const_cast<wchar_t*>(name.c_str()));
    return check(PowerWriteFriendlyName(nullptr, &g, nullptr, nullptr, bytes, DWORD((name.size() + 1) * sizeof(wchar_t))));
}

Result remove(const Guid& scheme)
{
    if (active_scheme() == scheme) return std::unexpected(std::wstring(L"the active plan cannot be deleted; switch plans first"));
    const GUID g = to_guid(scheme);
    return check(PowerDeleteScheme(nullptr, &g));
}

std::expected<Guid, std::wstring> import_scheme(const std::wstring& path)
{
    GUID* dst = nullptr;
    if (const DWORD r = PowerImportPowerScheme(nullptr, path.c_str(), &dst); r != ERROR_SUCCESS || !dst)
        return std::unexpected(message(r));
    const Guid id = to_id(*dst);
    LocalFree(dst);
    return id;
}

Result export_scheme(const Guid& scheme, const std::wstring& path)
{
    return powercfg_ok(L"/export \"" + path + L"\" " + guid_text(scheme));
}

bool overlay_supported()
{
    return powrprof_export<GetOverlayFn>("PowerGetEffectiveOverlayScheme") &&
           powrprof_export<SetOverlayFn>("PowerSetActiveOverlayScheme");
}

Overlay overlay()
{
    auto get = powrprof_export<GetOverlayFn>("PowerGetEffectiveOverlayScheme");
    if (!get) return Overlay::Unknown;
    GUID g{};
    if (get(&g) != ERROR_SUCCESS) return Overlay::Unknown;
    return overlay_from_guid(guid_text(to_id(g)));
}

Result set_overlay(Overlay o)
{
    auto set = powrprof_export<SetOverlayFn>("PowerSetActiveOverlayScheme");
    const auto id = parse_guid(overlay_guid(o));
    if (!set || !id) return std::unexpected(std::wstring(L"power modes are not available on this system"));
    return check(set(to_guid(*id)));
}

System system_state()
{
    System s;
    SYSTEM_POWER_CAPABILITIES caps{};
    if (CallNtPowerInformation(SystemPowerCapabilities, nullptr, 0, &caps, sizeof caps) == 0) {
        s.hibernate_enabled = caps.HiberFilePresent != FALSE;
        s.modern_standby = caps.AoAc != FALSE;
        s.lid_present = caps.LidPresent != FALSE;
    }
    SYSTEM_POWER_STATUS ps{};
    if (GetSystemPowerStatus(&ps)) s.on_ac = ps.ACLineStatus != 0;
    if (const auto t = reg_dword(kPower, L"HiberFileType")) s.hiberfile_type = *t == 1 ? L"reduced" : *t == 2 ? L"full" : L"";
    s.fast_startup = reg_dword(kSessionPower, L"HiberbootEnabled").value_or(0) != 0;
    if (auto a = powercfg(L"/a")) s.sleep_states = parse_sleep_states(*a);
    return s;
}

Result set_hibernate(bool on)
{
    return powercfg_ok(on ? L"/hibernate on" : L"/hibernate off");
}

Result set_hiberfile_type(bool full)
{
    return powercfg_ok(full ? L"/hibernate /type full" : L"/hibernate /type reduced");
}

Result set_fast_startup(bool on)
{
    const DWORD v = on ? 1 : 0;
    return check(DWORD(RegSetKeyValueW(HKEY_LOCAL_MACHINE, kSessionPower, L"HiberbootEnabled", REG_DWORD, &v, sizeof v)));
}

std::vector<WakeDevice> wake_devices()
{
    std::vector<WakeDevice> out;
    if (!DevicePowerOpen(0)) return out;
    auto list = [](ULONG filter) {
        std::vector<std::wstring> names;
        for (ULONG i = 0;; ++i) {
            wchar_t buf[512] = {};
            ULONG size = sizeof buf;
            if (!DevicePowerEnumDevices(i, filter, 0, reinterpret_cast<BYTE*>(buf), &size)) break;
            if (buf[0]) names.emplace_back(buf);
        }
        return names;
    };
    const auto programmable = list(DEVICEPOWER_FILTER_DEVICES_PRESENT | DEVICEPOWER_FILTER_WAKEPROGRAMMABLE);
    const auto armed = list(DEVICEPOWER_FILTER_DEVICES_PRESENT | DEVICEPOWER_FILTER_WAKEENABLED);
    DevicePowerClose();
    for (const auto& n : programmable) {
        bool a = false;
        for (const auto& m : armed) if (m == n) a = true;
        out.push_back({n, a});
    }
    for (const auto& m : armed) {
        bool seen = false;
        for (const auto& d : out) if (d.name == m) seen = true;
        if (!seen) out.push_back({m, true});
    }
    return out;
}

Result set_wake_armed(const std::wstring& device, bool armed)
{
    if (!DevicePowerOpen(0)) return std::unexpected(message(GetLastError()));
    const DWORD r = DevicePowerSetDeviceState(device.c_str(), armed ? DEVICEPOWER_SETWAKEENABLED : DEVICEPOWER_CLEARWAKEENABLED, nullptr);
    DevicePowerClose();
    return check(r);
}

std::expected<std::vector<WakeTimer>, std::wstring> wake_timers()
{
    auto t = powercfg(L"/waketimers");
    if (!t) return std::unexpected(t.error());
    return parse_wake_timers(*t);
}

std::expected<std::vector<KeyValue>, std::wstring> last_wake()
{
    auto t = powercfg(L"/lastwake");
    if (!t) return std::unexpected(t.error());
    return parse_last_wake(*t);
}

std::expected<std::vector<Request>, std::wstring> requests()
{
    auto t = powercfg(L"/requests");
    if (!t) return std::unexpected(t.error());
    return parse_requests(*t);
}

std::vector<Battery> batteries()
{
    std::vector<Battery> out;
    HDEVINFO set = SetupDiGetClassDevsW(&kBatteryClass, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return out;
    for (DWORD i = 0; i < 8; ++i) {
        SP_DEVICE_INTERFACE_DATA did{};
        did.cbSize = sizeof did;
        if (!SetupDiEnumDeviceInterfaces(set, nullptr, &kBatteryClass, i, &did)) break;
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &did, nullptr, 0, &need, nullptr);
        if (!need) continue;
        std::vector<std::uint8_t> mem(need);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(mem.data());
        detail->cbSize = sizeof *detail;
        if (!SetupDiGetDeviceInterfaceDetailW(set, &did, detail, need, nullptr, nullptr)) continue;
        HANDLE h = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        DWORD got = 0;
        ULONG wait = 0, tag = 0;
        if (DeviceIoControl(h, IOCTL_BATTERY_QUERY_TAG, &wait, sizeof wait, &tag, sizeof tag, &got, nullptr) && tag) {
            Battery b;
            BATTERY_QUERY_INFORMATION q{};
            q.BatteryTag = tag;
            q.InformationLevel = BatteryInformation;
            BATTERY_INFORMATION bi{};
            if (DeviceIoControl(h, IOCTL_BATTERY_QUERY_INFORMATION, &q, sizeof q, &bi, sizeof bi, &got, nullptr)) {
                b.relative = (bi.Capabilities & BATTERY_CAPACITY_RELATIVE) != 0;
                b.design_mwh = bi.DesignedCapacity;
                b.full_mwh = bi.FullChargedCapacity;
                b.cycles = bi.CycleCount;
                for (UCHAR c : bi.Chemistry) if (c) b.chemistry += wchar_t(c);
            }
            auto text = [&](BATTERY_QUERY_INFORMATION_LEVEL level) {
                wchar_t buf[128] = {};
                q.InformationLevel = level;
                if (!DeviceIoControl(h, IOCTL_BATTERY_QUERY_INFORMATION, &q, sizeof q, buf, sizeof buf - sizeof(wchar_t), &got, nullptr))
                    return std::wstring();
                return std::wstring(buf);
            };
            b.name = text(BatteryDeviceName);
            b.manufacturer = text(BatteryManufactureName);
            BATTERY_WAIT_STATUS ws{};
            ws.BatteryTag = tag;
            BATTERY_STATUS st{};
            if (DeviceIoControl(h, IOCTL_BATTERY_QUERY_STATUS, &ws, sizeof ws, &st, sizeof st, &got, nullptr)) {
                b.remaining_mwh = st.Capacity;
                b.voltage_mv = st.Voltage == BATTERY_UNKNOWN_VOLTAGE ? 0 : st.Voltage;
                b.rate_mw = st.Rate == LONG(BATTERY_UNKNOWN_RATE) ? 0 : st.Rate;
                b.charging = (st.PowerState & BATTERY_CHARGING) != 0;
                b.on_line = (st.PowerState & BATTERY_POWER_ON_LINE) != 0;
            }
            out.push_back(std::move(b));
        }
        CloseHandle(h);
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
}

} // namespace ring0::power
