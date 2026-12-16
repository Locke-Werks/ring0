// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/disks.hpp"

#include <windows.h>
#include <initguid.h>
#include <oleauto.h>
#include <virtdisk.h>
#include <wbemidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cwchar>
#include <cwctype>
#include <memory>
#include <map>
#include <thread>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace ring0::disks {
namespace {

// ---- COM plumbing -----------------------------------------------------------

class ComScope {
public:
    ComScope()
    {
        const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        // A pool thread already in an STA still works for these calls; only
        // balance what this scope did.
        owns_ = SUCCEEDED(hr);
    }
    ~ComScope() { if (owns_) ::CoUninitialize(); }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

private:
    bool owns_ = false;
};

class Variant {
public:
    Variant() { VariantInit(&v); }
    ~Variant() { VariantClear(&v); }
    Variant(const Variant&) = delete;
    Variant& operator=(const Variant&) = delete;
    VARIANT v;
};

std::wstring win32_text(DWORD code)
{
    wchar_t* buf = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, code, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::wstring s = n ? std::wstring(buf, n) : L"error " + std::to_wstring(code);
    if (buf) LocalFree(buf);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.')) s.pop_back();
    return s;
}

std::wstring hr_text(const wchar_t* what, HRESULT hr)
{
    std::wstring s = what;
    s += L": ";
    if (hr == WBEM_E_ACCESS_DENIED || hr == E_ACCESSDENIED) return s + L"access denied (needs administrator)";
    if (hr == WBEM_E_INVALID_NAMESPACE) return s + L"storage namespace unavailable";
    if (HRESULT_FACILITY(hr) == FACILITY_WIN32) return s + win32_text(DWORD(HRESULT_CODE(hr)));
    wchar_t hex[16];
    std::swprintf(hex, 16, L"0x%08lx", static_cast<unsigned long>(hr));
    return s + hex;
}

std::expected<ComPtr<IWbemServices>, std::wstring> connect(const wchar_t* ns)
{
    ComPtr<IWbemLocator> loc;
    HRESULT hr = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&loc));
    if (FAILED(hr)) return std::unexpected(hr_text(L"wmi locator", hr));
    ComPtr<IWbemServices> svc;
    BSTR name = SysAllocString(ns);
    hr = loc->ConnectServer(name, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc);
    SysFreeString(name);
    if (FAILED(hr)) return std::unexpected(hr_text(ns, hr));
    // Impersonate so the provider acts with our token; the default identify
    // level gets access denied on every write.
    hr = CoSetProxyBlanket(svc.Get(), RPC_C_AUTHN_DEFAULT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL,
                           RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
    if (FAILED(hr)) return std::unexpected(hr_text(L"wmi proxy blanket", hr));
    return svc;
}

constexpr wchar_t kStorageNs[] = L"ROOT\\Microsoft\\Windows\\Storage";

using Rows = std::vector<ComPtr<IWbemClassObject>>;

std::expected<Rows, std::wstring> query(IWbemServices* svc, const std::wstring& wql)
{
    ComPtr<IEnumWbemClassObject> e;
    BSTR lang = SysAllocString(L"WQL");
    BSTR q = SysAllocString(wql.c_str());
    const HRESULT hr = svc->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &e);
    SysFreeString(lang);
    SysFreeString(q);
    if (FAILED(hr)) return std::unexpected(hr_text(L"query", hr));
    Rows rows;
    for (;;) {
        ComPtr<IWbemClassObject> o;
        ULONG got = 0;
        const HRESULT n = e->Next(WBEM_INFINITE, 1, &o, &got);
        if (FAILED(n)) return std::unexpected(hr_text(L"query", n));
        if (got == 0) break;
        rows.push_back(std::move(o));
    }
    return rows;
}

// ---- property access --------------------------------------------------------

// uint64 arrives as a decimal BSTR; the smaller integers as VT_I4 or VT_I2.
std::optional<long long> num(IWbemClassObject* o, const wchar_t* name)
{
    Variant v;
    if (FAILED(o->Get(name, 0, &v.v, nullptr, nullptr))) return std::nullopt;
    switch (v.v.vt) {
    case VT_BSTR: return v.v.bstrVal ? std::optional<long long>(_wcstoui64(v.v.bstrVal, nullptr, 10)) : std::nullopt;
    case VT_I4: return v.v.lVal;
    case VT_UI4: return v.v.ulVal;
    case VT_I2: return static_cast<unsigned short>(v.v.iVal);
    case VT_UI2: return v.v.uiVal;
    case VT_UI1: return v.v.bVal;
    case VT_I8: return v.v.llVal;
    case VT_UI8: return static_cast<long long>(v.v.ullVal);
    case VT_BOOL: return v.v.boolVal != VARIANT_FALSE ? 1 : 0;
    default: return std::nullopt;
    }
}

std::uint64_t u64(IWbemClassObject* o, const wchar_t* n) { return std::uint64_t(num(o, n).value_or(0)); }
std::uint32_t u32(IWbemClassObject* o, const wchar_t* n) { return std::uint32_t(num(o, n).value_or(0)); }
std::uint16_t u16(IWbemClassObject* o, const wchar_t* n) { return std::uint16_t(num(o, n).value_or(0)); }
bool flag(IWbemClassObject* o, const wchar_t* n) { return num(o, n).value_or(0) != 0; }
std::int64_t opt64(IWbemClassObject* o, const wchar_t* n) { return num(o, n).value_or(-1); }

std::wstring str(IWbemClassObject* o, const wchar_t* name)
{
    Variant v;
    if (FAILED(o->Get(name, 0, &v.v, nullptr, nullptr)) || v.v.vt != VT_BSTR || !v.v.bstrVal) return {};
    std::wstring s(v.v.bstrVal, SysStringLen(v.v.bstrVal));
    while (!s.empty() && s.back() == L' ') s.pop_back();
    return s;
}

std::vector<std::wstring> strs(IWbemClassObject* o, const wchar_t* name)
{
    std::vector<std::wstring> out;
    Variant v;
    if (FAILED(o->Get(name, 0, &v.v, nullptr, nullptr)) || v.v.vt != (VT_ARRAY | VT_BSTR) || !v.v.parray) return out;
    LONG lo = 0, hi = -1;
    SafeArrayGetLBound(v.v.parray, 1, &lo);
    SafeArrayGetUBound(v.v.parray, 1, &hi);
    for (LONG i = lo; i <= hi; ++i) {
        BSTR b = nullptr;
        if (SUCCEEDED(SafeArrayGetElement(v.v.parray, &i, &b)) && b) {
            out.emplace_back(b, SysStringLen(b));
            SysFreeString(b);
        }
    }
    return out;
}

std::vector<std::uint16_t> u16s(IWbemClassObject* o, const wchar_t* name)
{
    std::vector<std::uint16_t> out;
    Variant v;
    if (FAILED(o->Get(name, 0, &v.v, nullptr, nullptr)) || !(v.v.vt & VT_ARRAY) || !v.v.parray) return out;
    LONG lo = 0, hi = -1;
    SafeArrayGetLBound(v.v.parray, 1, &lo);
    SafeArrayGetUBound(v.v.parray, 1, &hi);
    const VARTYPE et = VARTYPE(v.v.vt & ~VT_ARRAY);
    for (LONG i = lo; i <= hi; ++i) {
        if (et == VT_I4) { LONG x = 0; SafeArrayGetElement(v.v.parray, &i, &x); out.push_back(std::uint16_t(x)); }
        else if (et == VT_I2 || et == VT_UI2) { SHORT x = 0; SafeArrayGetElement(v.v.parray, &i, &x); out.push_back(std::uint16_t(x)); }
    }
    return out;
}

std::wstring path_of(IWbemClassObject* o) { return str(o, L"__PATH"); }

// ---- method calls -----------------------------------------------------------

class Call {
public:
    Call(IWbemServices* svc, const wchar_t* cls, const wchar_t* method) : svc_(svc), method_(method)
    {
        ComPtr<IWbemClassObject> def;
        BSTR c = SysAllocString(cls);
        HRESULT hr = svc->GetObject(c, 0, nullptr, &def, nullptr);
        SysFreeString(c);
        if (FAILED(hr)) { err_ = hr_text(cls, hr); return; }
        ComPtr<IWbemClassObject> in_def;
        hr = def->GetMethod(method, 0, &in_def, nullptr);
        if (FAILED(hr)) { err_ = hr_text(method, hr); return; }
        if (in_def) in_def->SpawnInstance(0, &in_);
    }

    void u64(const wchar_t* n, std::uint64_t value)
    {
        const std::wstring s = std::to_wstring(value);
        Variant v;
        v.v.vt = VT_BSTR;
        v.v.bstrVal = SysAllocString(s.c_str());
        put(n, v.v);
    }
    void u32(const wchar_t* n, std::uint32_t value) { Variant v; v.v.vt = VT_I4; v.v.lVal = LONG(value); put(n, v.v); }
    void u16(const wchar_t* n, std::uint16_t value) { Variant v; v.v.vt = VT_I4; v.v.lVal = value; put(n, v.v); }
    void ch(const wchar_t* n, wchar_t value) { Variant v; v.v.vt = VT_I2; v.v.iVal = SHORT(value); put(n, v.v); }
    void b(const wchar_t* n, bool value) { Variant v; v.v.vt = VT_BOOL; v.v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE; put(n, v.v); }
    void s(const wchar_t* n, const std::wstring& value)
    {
        Variant v;
        v.v.vt = VT_BSTR;
        v.v.bstrVal = SysAllocString(value.c_str());
        put(n, v.v);
    }

    // Runs against one instance. Storage methods return 0, or 1 / 4096 when a
    // job was started; anything else is a failure with an ExtendedStatus message.
    std::expected<ComPtr<IWbemClassObject>, std::wstring> run(const std::wstring& instance_path)
    {
        if (!err_.empty()) return std::unexpected(err_);
        ComPtr<IWbemClassObject> out;
        BSTR p = SysAllocString(instance_path.c_str());
        BSTR m = SysAllocString(method_);
        const HRESULT hr = svc_->ExecMethod(p, m, 0, nullptr, in_.Get(), &out, nullptr);
        SysFreeString(p);
        SysFreeString(m);
        if (FAILED(hr)) return std::unexpected(hr_text(method_, hr));
        if (!out) return out;
        const auto rv = num(out.Get(), L"ReturnValue").value_or(0);
        if (rv == 0 || rv == 1 || rv == 4096) return out;
        return std::unexpected(status_text(out.Get(), std::uint32_t(rv)));
    }

private:
    void put(const wchar_t* n, VARIANT& v)
    {
        if (!in_) return;
        const HRESULT hr = in_->Put(n, 0, &v, 0);
        if (FAILED(hr) && err_.empty()) err_ = hr_text(n, hr);
    }

    std::wstring status_text(IWbemClassObject* out, std::uint32_t rv) const
    {
        std::wstring msg;
        Variant v;
        if (SUCCEEDED(out->Get(L"ExtendedStatus", 0, &v.v, nullptr, nullptr))) {
            if (v.v.vt == VT_UNKNOWN && v.v.punkVal) {
                ComPtr<IWbemClassObject> st;
                if (SUCCEEDED(v.v.punkVal->QueryInterface(IID_PPV_ARGS(&st)))) msg = str(st.Get(), L"Message");
            }
        }
        if (msg.empty()) {
            switch (rv) {
            case 2: msg = L"unspecified error"; break;
            case 3: msg = L"timed out"; break;
            case 4: msg = L"failed"; break;
            case 5: msg = L"invalid parameter"; break;
            case 40000: msg = L"not supported"; break;
            case 40001: msg = L"access denied"; break;
            case 40002: msg = L"not enough resources"; break;
            case 41000: msg = L"the disk has not been initialized"; break;
            default: msg = L"storage error " + std::to_wstring(rv); break;
            }
        }
        return std::wstring(method_) + L": " + msg;
    }

    IWbemServices* svc_;
    const wchar_t* method_;
    ComPtr<IWbemClassObject> in_;
    std::wstring err_;
};

// Follows an MSFT_StorageJob to its end, reporting percent as it goes.
Result follow_job(IWbemServices* svc, IWbemClassObject* out, const Progress& progress)
{
    Variant v;
    if (FAILED(out->Get(L"CreatedStorageJob", 0, &v.v, nullptr, nullptr))) return {};
    // Declared as a REF, so it usually arrives as an object path; some
    // providers hand back the embedded instance instead.
    std::wstring job_path;
    if (v.v.vt == VT_BSTR && v.v.bstrVal) {
        job_path.assign(v.v.bstrVal, SysStringLen(v.v.bstrVal));
    } else if (v.v.vt == VT_UNKNOWN && v.v.punkVal) {
        ComPtr<IWbemClassObject> job;
        if (FAILED(v.v.punkVal->QueryInterface(IID_PPV_ARGS(&job)))) return {};
        job_path = path_of(job.Get());
        if (job_path.empty()) {
            const std::wstring id = str(job.Get(), L"InstanceId");
            if (id.empty()) return {};
            auto rows = query(svc, L"SELECT * FROM MSFT_StorageJob WHERE InstanceId='" + wql_escape(id) + L"'");
            if (!rows || rows->empty()) return {};
            job_path = path_of((*rows)[0].Get());
        }
    }
    if (job_path.empty()) return {};
    int last = -1;
    for (;;) {
        ComPtr<IWbemClassObject> current;
        BSTR p = SysAllocString(job_path.c_str());
        const HRESULT hr = svc->GetObject(p, 0, nullptr, &current, nullptr);
        SysFreeString(p);
        // The provider drops a finished job shortly after it ends.
        if (FAILED(hr) || !current) break;
        IWbemClassObject* j = current.Get();
        const int pct = int(u16(j, L"PercentComplete"));
        if (progress && pct != last) { progress(pct); last = pct; }
        const auto state = u16(j, L"JobState");
        if (state == 7) break;
        if (state >= 8) {
            std::wstring why = str(j, L"ErrorDescription");
            if (why.empty()) why = L"job ended in state " + std::to_wstring(state);
            return std::unexpected(why);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
    }
    if (progress) progress(100);
    return {};
}

// ---- targets ----------------------------------------------------------------

struct Session {
    ComScope com;
    ComPtr<IWbemServices> svc;
};

std::expected<std::unique_ptr<Session>, std::wstring> open()
{
    auto s = std::make_unique<Session>();
    auto c = connect(kStorageNs);
    if (!c) return std::unexpected(c.error());
    s->svc = std::move(*c);
    return s;
}

bool is_ldm(IWbemClassObject* p)
{
    const std::wstring g = lower(str(p, L"GptType"));
    return g == gpt::ldm_data || g == gpt::ldm_meta || u16(p, L"MbrType") == 0x42;
}

// Re-reads the disk now at the number and proves it is the one the caller saw.
std::expected<ComPtr<IWbemClassObject>, std::wstring> find_disk(IWbemServices* svc, const Target& t)
{
    if (t.unique_id.empty()) return std::unexpected(std::wstring(L"disk identity missing; refresh and try again"));
    auto rows = query(svc, L"SELECT * FROM MSFT_Disk WHERE Number=" + std::to_wstring(t.disk));
    if (!rows) return std::unexpected(rows.error());
    if (rows->empty()) return std::unexpected(L"disk " + std::to_wstring(t.disk) + L" is gone");
    auto d = (*rows)[0];
    if (str(d.Get(), L"UniqueId") != t.unique_id)
        return std::unexpected(L"disk " + std::to_wstring(t.disk) + L" is not the disk that was shown; refresh and try again");
    auto parts = query(svc, L"SELECT * FROM MSFT_Partition WHERE DiskNumber=" + std::to_wstring(t.disk));
    if (parts) {
        for (const auto& p : *parts)
            if (is_ldm(p.Get())) return std::unexpected(std::wstring(L"dynamic disk: managed read-only here"));
    }
    return d;
}

std::expected<ComPtr<IWbemClassObject>, std::wstring> find_partition(IWbemServices* svc, const Target& t, std::uint64_t offset)
{
    if (auto d = find_disk(svc, t); !d) return std::unexpected(d.error());
    auto rows = query(svc, L"SELECT * FROM MSFT_Partition WHERE DiskNumber=" + std::to_wstring(t.disk) +
                               L" AND Offset=" + std::to_wstring(offset));
    if (!rows) return std::unexpected(rows.error());
    if (rows->empty()) return std::unexpected(std::wstring(L"partition not found at that offset; refresh and try again"));
    return (*rows)[0];
}

std::expected<ComPtr<IWbemClassObject>, std::wstring> volume_of(IWbemServices* svc, IWbemClassObject* part)
{
    for (const auto& ap : strs(part, L"AccessPaths")) {
        if (!is_volume_guid_path(ap)) continue;
        auto rows = query(svc, L"SELECT * FROM MSFT_Volume WHERE Path='" + wql_escape(ap) + L"'");
        if (rows && !rows->empty()) return (*rows)[0];
    }
    auto rows = query(svc, L"ASSOCIATORS OF {" + path_of(part) + L"} WHERE AssocClass=MSFT_PartitionToVolume");
    if (rows && !rows->empty()) return (*rows)[0];
    return std::unexpected(std::wstring(L"partition has no volume"));
}

Result simple(const std::expected<ComPtr<IWbemClassObject>, std::wstring>& r)
{
    if (!r) return std::unexpected(r.error());
    return {};
}

std::wstring braced(std::wstring_view guid)
{
    const std::wstring g = lower(guid);
    return g.empty() ? g : L"{" + g + L"}";
}

Result do_format(IWbemServices* svc, IWbemClassObject* vol, const FormatSpec& spec, const Progress& progress)
{
    Call c(svc, L"MSFT_Volume", L"Format");
    c.s(L"FileSystem", spec.fs);
    c.s(L"FileSystemLabel", spec.label);
    if (spec.cluster) c.u32(L"AllocationUnitSize", spec.cluster);
    c.b(L"Full", spec.full);
    c.b(L"RunAsJob", true);
    auto out = c.run(path_of(vol));
    if (!out) return std::unexpected(out.error());
    if (!*out) return {};
    return follow_job(svc, out->Get(), progress);
}

} // namespace

std::wstring bus_word(std::uint16_t bus)
{
    static constexpr const wchar_t* names[] = {
        L"unknown", L"scsi", L"atapi", L"ata", L"1394", L"ssa", L"fibre channel", L"usb", L"raid", L"iscsi",
        L"sas", L"sata", L"sd", L"mmc", L"virtual", L"vhd", L"storage spaces", L"nvme", L"scm", L"ufs"};
    return bus < std::size(names) ? names[bus] : L"bus " + std::to_wstring(bus);
}

// ---- enumerate --------------------------------------------------------------

std::expected<std::vector<Disk>, std::wstring> enumerate()
{
    ComScope com;
    auto svc = connect(kStorageNs);
    if (!svc) return std::unexpected(svc.error());
    IWbemServices* s = svc->Get();

    auto disk_rows = query(s, L"SELECT * FROM MSFT_Disk");
    if (!disk_rows) return std::unexpected(disk_rows.error());

    struct Vol {
        std::wstring label, fs;
        std::uint64_t size = 0, free = 0;
        std::uint32_t cluster = 0;
        std::uint16_t health = 0;
    };
    std::map<std::wstring, Vol> vols;
    if (auto rows = query(s, L"SELECT * FROM MSFT_Volume")) {
        for (const auto& r : *rows) {
            Vol v{str(r.Get(), L"FileSystemLabel"), str(r.Get(), L"FileSystem"), u64(r.Get(), L"Size"),
                  u64(r.Get(), L"SizeRemaining"), u32(r.Get(), L"AllocationUnitSize"), u16(r.Get(), L"HealthStatus")};
            vols[lower(str(r.Get(), L"Path"))] = std::move(v);
        }
    }

    struct Phys {
        std::uint16_t media = 0;
        std::uint32_t spindle = 0;
        std::wstring firmware;
    };
    std::map<std::wstring, Phys> phys;
    // Counters need administrator and a driver that reports them; absent is normal.
    // The class does not enumerate on its own, only through its association.
    std::map<std::wstring, Reliability> rel;
    if (auto rows = query(s, L"SELECT * FROM MSFT_PhysicalDisk")) {
        for (const auto& r : *rows) {
            const std::wstring dev = str(r.Get(), L"DeviceId");
            phys[dev] = {u16(r.Get(), L"MediaType"), u32(r.Get(), L"SpindleSpeed"), str(r.Get(), L"FirmwareVersion")};
            auto counters = query(s, L"ASSOCIATORS OF {" + path_of(r.Get()) +
                                         L"} WHERE AssocClass=MSFT_PhysicalDiskToStorageReliabilityCounter");
            if (!counters || counters->empty()) continue;
            ComPtr<IWbemClassObject> counter = (*counters)[0];
            Reliability x;
            x.valid = true;
            IWbemClassObject* o = counter.Get();
            x.temperature = int(opt64(o, L"Temperature"));
            x.temperature_max = int(opt64(o, L"TemperatureMax"));
            x.wear = int(opt64(o, L"Wear"));
            x.power_on_hours = opt64(o, L"PowerOnHours");
            x.read_errors = opt64(o, L"ReadErrorsTotal");
            x.read_errors_uncorrected = opt64(o, L"ReadErrorsUncorrected");
            x.write_errors = opt64(o, L"WriteErrorsTotal");
            x.write_errors_uncorrected = opt64(o, L"WriteErrorsUncorrected");
            x.start_stop = opt64(o, L"StartStopCycleCount");
            x.read_latency_max_ms = opt64(o, L"ReadLatencyMax");
            x.write_latency_max_ms = opt64(o, L"WriteLatencyMax");
            rel[dev] = x;
        }
    }

    std::map<std::wstring, std::pair<int, int>> bitlocker;
    if (auto bl = connect(L"ROOT\\CIMV2\\Security\\MicrosoftVolumeEncryption")) {
        if (auto rows = query(bl->Get(), L"SELECT * FROM Win32_EncryptableVolume")) {
            for (const auto& r : *rows)
                bitlocker[lower(str(r.Get(), L"DeviceID"))] = {int(opt64(r.Get(), L"ProtectionStatus")),
                                                               int(opt64(r.Get(), L"ConversionStatus"))};
        }
    }

    std::vector<wchar_t> pagefile_letters;
    if (auto cim = connect(L"ROOT\\CIMV2")) {
        if (auto rows = query(cim->Get(), L"SELECT Name FROM Win32_PageFileUsage")) {
            for (const auto& r : *rows) {
                const auto n = str(r.Get(), L"Name");
                if (n.size() >= 2 && n[1] == L':') pagefile_letters.push_back(wchar_t(std::towupper(n[0])));
            }
        }
    }

    std::map<std::uint32_t, std::vector<Partition>> parts;
    if (auto rows = query(s, L"SELECT * FROM MSFT_Partition")) {
        for (const auto& r : *rows) {
            IWbemClassObject* o = r.Get();
            Partition p;
            p.number = u32(o, L"PartitionNumber");
            p.offset = u64(o, L"Offset");
            p.size = u64(o, L"Size");
            p.gpt_type = lower(str(o, L"GptType"));
            p.mbr_type = u16(o, L"MbrType");
            p.guid = lower(str(o, L"Guid"));
            p.letter = wchar_t(u16(o, L"DriveLetter"));
            p.access_paths = strs(o, L"AccessPaths");
            p.is_system = flag(o, L"IsSystem");
            p.is_boot = flag(o, L"IsBoot");
            p.is_hidden = flag(o, L"IsHidden");
            p.is_active = flag(o, L"IsActive");
            p.is_read_only = flag(o, L"IsReadOnly");
            p.is_offline = flag(o, L"IsOffline");
            p.no_default_letter = flag(o, L"NoDefaultDriveLetter");
            for (const auto& ap : p.access_paths) {
                if (!is_volume_guid_path(ap)) continue;
                const auto key = lower(ap);
                if (auto it = vols.find(key); it != vols.end()) {
                    p.has_volume = true;
                    p.volume_path = ap;
                    p.label = it->second.label;
                    p.fs = it->second.fs;
                    p.volume_size = it->second.size;
                    p.volume_free = it->second.free;
                    p.cluster = it->second.cluster;
                    p.volume_health = it->second.health;
                }
                if (auto it = bitlocker.find(key); it != bitlocker.end()) {
                    p.bitlocker = it->second.first;
                    p.bitlocker_conversion = it->second.second;
                }
            }
            if (p.letter && std::find(pagefile_letters.begin(), pagefile_letters.end(), wchar_t(std::towupper(p.letter))) !=
                                pagefile_letters.end())
                p.pagefile = true;
            parts[u32(o, L"DiskNumber")].push_back(std::move(p));
        }
    }

    std::vector<Disk> out;
    for (const auto& r : *disk_rows) {
        IWbemClassObject* o = r.Get();
        Disk d;
        d.number = u32(o, L"Number");
        d.friendly = str(o, L"FriendlyName");
        d.model = str(o, L"Model");
        d.serial = str(o, L"SerialNumber");
        d.unique_id = str(o, L"UniqueId");
        d.location = str(o, L"Location");
        d.firmware = str(o, L"FirmwareVersion");
        d.size = u64(o, L"Size");
        d.allocated = u64(o, L"AllocatedSize");
        d.largest_free = u64(o, L"LargestFreeExtent");
        d.style = Style(u16(o, L"PartitionStyle"));
        d.bus_type = u16(o, L"BusType");
        d.health = u16(o, L"HealthStatus");
        d.offline_reason = u16(o, L"OfflineReason");
        d.logical_sector = u32(o, L"LogicalSectorSize");
        d.physical_sector = u32(o, L"PhysicalSectorSize");
        if (!d.logical_sector) d.logical_sector = 512;
        if (!d.physical_sector) d.physical_sector = d.logical_sector;
        d.offline = flag(o, L"IsOffline");
        d.read_only = flag(o, L"IsReadOnly");
        d.is_system = flag(o, L"IsSystem");
        d.is_boot = flag(o, L"IsBoot");
        d.boot_from_disk = flag(o, L"BootFromDisk");
        d.virtual_disk = d.bus_type == 15;
        for (auto st : u16s(o, L"OperationalStatus")) {
            static const std::map<std::uint16_t, const wchar_t*> words = {
                {1, L"other"}, {2, L"online"}, {3, L"degraded"}, {6, L"error"}, {7, L"non-recoverable error"},
                {8, L"starting"}, {9, L"stopping"}, {10, L"stopped"}, {11, L"in service"}, {13, L"lost communication"},
                {15, L"dormant"}, {0xD010, L"online"}, {0xD012, L"no media"}, {0xD013, L"not ready"},
                {0xD014, L"offline"}, {0xD015, L"failed"}};
            auto it = words.find(st);
            d.operational.push_back(it != words.end() ? it->second : L"status " + std::to_wstring(st));
        }
        const std::wstring dev = std::to_wstring(d.number);
        if (auto it = phys.find(dev); it != phys.end()) {
            d.media_type = it->second.media;
            d.spindle = it->second.spindle;
            if (d.firmware.empty()) d.firmware = it->second.firmware;
        }
        if (auto it = rel.find(dev); it != rel.end()) d.reliability = it->second;
        if (auto it = parts.find(d.number); it != parts.end()) d.partitions = std::move(it->second);
        std::sort(d.partitions.begin(), d.partitions.end(), [](const Partition& a, const Partition& b) { return a.offset < b.offset; });
        for (const auto& p : d.partitions) {
            if (partition_role(d.style, p.gpt_type, p.mbr_type) == Role::Dynamic) d.dynamic = true;
            if (p.pagefile) d.holds_pagefile = true;
        }
        out.push_back(std::move(d));
    }
    std::sort(out.begin(), out.end(), [](const Disk& a, const Disk& b) { return a.number < b.number; });
    return out;
}

// ---- disk writes ------------------------------------------------------------

Result initialize(const Target& t, Style style)
{
    if (style != Style::Mbr && style != Style::Gpt) return std::unexpected(std::wstring(L"initialize takes MBR or GPT"));
    auto s = open();
    if (!s) return std::unexpected(s.error());
    auto d = find_disk((*s)->svc.Get(), t);
    if (!d) return std::unexpected(d.error());
    Call c((*s)->svc.Get(), L"MSFT_Disk", L"Initialize");
    c.u16(L"PartitionStyle", std::uint16_t(style));
    return simple(c.run(path_of(d->Get())));
}

Result convert(const Target& t, Style style)
{
    auto s = open();
    if (!s) return std::unexpected(s.error());
    auto d = find_disk((*s)->svc.Get(), t);
    if (!d) return std::unexpected(d.error());
    IWbemClassObject* o = d->Get();
    const auto parts = query((*s)->svc.Get(), L"SELECT * FROM MSFT_Partition WHERE DiskNumber=" + std::to_wstring(t.disk));
    const std::size_t n = parts ? parts->size() : 0;
    if (auto why = check_convert(Style(u16(o, L"PartitionStyle")), style, n, u64(o, L"Size"), u32(o, L"LogicalSectorSize"));
        !why.empty())
        return std::unexpected(why);
    Call c((*s)->svc.Get(), L"MSFT_Disk", L"ConvertStyle");
    c.u16(L"PartitionStyle", std::uint16_t(style));
    return simple(c.run(path_of(o)));
}

Result clean(const Target& t, bool remove_oem)
{
    auto s = open();
    if (!s) return std::unexpected(s.error());
    auto d = find_disk((*s)->svc.Get(), t);
    if (!d) return std::unexpected(d.error());
    Call c((*s)->svc.Get(), L"MSFT_Disk", L"Clear");
    c.b(L"RemoveData", true);
    c.b(L"RemoveOEM", remove_oem);
    c.b(L"ZeroOutEntireDisk", false);
    return simple(c.run(path_of(d->Get())));
}

Result set_online(const Target& t, bool online)
{
    auto s = open();
    if (!s) return std::unexpected(s.error());
    auto d = find_disk((*s)->svc.Get(), t);
    if (!d) return std::unexpected(d.error());
    Call c((*s)->svc.Get(), L"MSFT_Disk", online ? L"Online" : L"Offline");
    return simple(c.run(path_of(d->Get())));
}

Result set_read_only(const Target& t, bool read_only)
{
    auto s = open();
    if (!s) return std::unexpected(s.error());
    auto d = find_disk((*s)->svc.Get(), t);
    if (!d) return std::unexpected(d.error());
    Call c((*s)->svc.Get(), L"MSFT_Disk", L"SetAttributes");
    c.b(L"IsReadOnly", read_only);
    return simple(c.run(path_of(d->Get())));
}

// ---- partition writes -------------------------------------------------------

Result create_partition(const Target& t, const CreateSpec& spec, const Progress& progress, std::uint64_t* created_offset)
{
    if (spec.letter && !valid_letter(spec.letter)) return std::unexpected(std::wstring(L"drive letter must be C to Z"));
    // Unknown size (use the maximum) is checked again by format() once it exists.
    if (spec.format && spec.size) {
        if (auto why = check_format(parse_fs(spec.format->fs), spec.size, spec.format->cluster, spec.format->label);
            !why.empty())
            return std::unexpected(why);
    }
    auto s = open();
    if (!s) return std::unexpected(s.error());
    IWbemServices* svc = (*s)->svc.Get();
    auto d = find_disk(svc, t);
    if (!d) return std::unexpected(d.error());
    const Style style = Style(u16(d->Get(), L"PartitionStyle"));

    Call c(svc, L"MSFT_Disk", L"CreatePartition");
    if (spec.size) c.u64(L"Size", spec.size);
    else c.b(L"UseMaximumSize", true);
    if (spec.offset) c.u64(L"Offset", spec.offset);
    if (spec.letter) c.ch(L"DriveLetter", wchar_t(std::towupper(spec.letter)));
    else if (spec.assign_letter) c.b(L"AssignDriveLetter", true);
    if (style == Style::Gpt && !spec.gpt_type.empty()) c.s(L"GptType", braced(spec.gpt_type));
    if (style == Style::Mbr && spec.mbr_type) c.u16(L"MbrType", spec.mbr_type);
    if (spec.hidden) c.b(L"IsHidden", true);
    if (spec.active && style == Style::Mbr) c.b(L"IsActive", true);
    auto out = c.run(path_of(d->Get()));
    if (!out) return std::unexpected(out.error());

    std::uint64_t offset = 0;
    Variant v;
    if (*out && SUCCEEDED((*out)->Get(L"CreatedPartition", 0, &v.v, nullptr, nullptr)) && v.v.vt == VT_UNKNOWN && v.v.punkVal) {
        ComPtr<IWbemClassObject> p;
        if (SUCCEEDED(v.v.punkVal->QueryInterface(IID_PPV_ARGS(&p)))) offset = u64(p.Get(), L"Offset");
    }
    if (created_offset) *created_offset = offset;
    if (!spec.format) return {};
    if (!offset) return std::unexpected(std::wstring(L"partition created, but its offset was not reported; format it separately"));

    // The volume shows up a moment after the partition; mountmgr has to see it first.
    for (int tries = 0; tries < 40; ++tries) {
        auto p = find_partition(svc, t, offset);
        if (!p) return std::unexpected(p.error());
        if (auto vol = volume_of(svc, p->Get())) return do_format(svc, vol->Get(), *spec.format, progress);
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    return std::unexpected(std::wstring(L"partition created, but no volume appeared to format"));
}

Result format(const Target& t, std::uint64_t offset, const FormatSpec& spec, const Progress& progress)
{
    auto s = open();
    if (!s) return std::unexpected(s.error());
    IWbemServices* svc = (*s)->svc.Get();
    auto p = find_partition(svc, t, offset);
    if (!p) return std::unexpected(p.error());
    if (auto why = check_format(parse_fs(spec.fs), u64(p->Get(), L"Size"), spec.cluster, spec.label); !why.empty())
        return std::unexpected(why);
    auto vol = volume_of(svc, p->Get());
    if (!vol) return std::unexpected(vol.error());
    return do_format(svc, vol->Get(), spec, progress);
}

Result delete_partition(const Target& t, std::uint64_t offset)
{
    auto s = open();
    if (!s) return std::unexpected(s.error());
    auto p = find_partition((*s)->svc.Get(), t, offset);
    if (!p) return std::unexpected(p.error());
    Call c((*s)->svc.Get(), L"MSFT_Partition", L"DeleteObject");
    return simple(c.run(path_of(p->Get())));
}

std::expected<SizeRange, std::wstring> supported_size(const Target& t, std::uint64_t offset)
{
    auto s = open();
    if (!s) return std::unexpected(s.error());
    auto p = find_partition((*s)->svc.Get(), t, offset);
    if (!p) return std::unexpected(p.error());
    Call c((*s)->svc.Get(), L"MSFT_Partition", L"GetSupportedSize");
    auto out = c.run(path_of(p->Get()));
    if (!out) return std::unexpected(out.error());
    if (!*out) return std::unexpected(std::wstring(L"GetSupportedSize returned nothing"));
    return SizeRange{u64(out->Get(), L"SizeMin"), u64(out->Get(), L"SizeMax")};
}

Result resize(const Target& t, std::uint64_t offset, std::uint64_t new_size)
{
    auto s = open();
    if (!s) return std::unexpected(s.error());
    auto p = find_partition((*s)->svc.Get(), t, offset);
    if (!p) return std::unexpected(p.error());
    Call g((*s)->svc.Get(), L"MSFT_Partition", L"GetSupportedSize");
    auto range = g.run(path_of(p->Get()));
    if (!range) return std::unexpected(range.error());
    if (*range) {
        const SizeRange r{u64(range->Get(), L"SizeMin"), u64(range->Get(), L"SizeMax")};
        if (new_size < r.min || new_size > r.max)
            return std::unexpected(std::wstring(L"size is outside what the volume supports right now"));
    }
    Call c((*s)->svc.Get(), L"MSFT_Partition", L"Resize");
    c.u64(L"Size", new_size);
    return simple(c.run(path_of(p->Get())));
}

Result set_label(const Target& t, std::uint64_t offset, const std::wstring& label)
{
    auto s = open();
    if (!s) return std::unexpected(s.error());
    auto p = find_partition((*s)->svc.Get(), t, offset);
    if (!p) return std::unexpected(p.error());
    auto vol = volume_of((*s)->svc.Get(), p->Get());
    if (!vol) return std::unexpected(vol.error());
    if (auto why = check_format(parse_fs(str(vol->Get(), L"FileSystem")), 0, 0, label); !why.empty() && why.starts_with(L"label"))
        return std::unexpected(why);
    Call c((*s)->svc.Get(), L"MSFT_Volume", L"SetFileSystemLabel");
    c.s(L"FileSystemLabel", label);
    return simple(c.run(path_of(vol->Get())));
}

Result add_access_path(const Target& t, std::uint64_t offset, const std::wstring& path)
{
    auto s = open();
    if (!s) return std::unexpected(s.error());
    auto p = find_partition((*s)->svc.Get(), t, offset);
    if (!p) return std::unexpected(p.error());
    std::wstring ap = path;
    if (const wchar_t l = letter_of(path)) {
        if (!valid_letter(l)) return std::unexpected(std::wstring(L"drive letter must be C to Z"));
        ap = std::wstring(1, l) + L":\\";
    } else if (!ap.empty() && ap.back() != L'\\') {
        ap += L'\\';
    }
    Call c((*s)->svc.Get(), L"MSFT_Partition", L"AddAccessPath");
    c.s(L"AccessPath", ap);
    return simple(c.run(path_of(p->Get())));
}

Result remove_access_path(const Target& t, std::uint64_t offset, const std::wstring& path)
{
    auto s = open();
    if (!s) return std::unexpected(s.error());
    auto p = find_partition((*s)->svc.Get(), t, offset);
    if (!p) return std::unexpected(p.error());
    std::wstring ap = path;
    if (const wchar_t l = letter_of(path)) ap = std::wstring(1, l) + L":\\";
    Call c((*s)->svc.Get(), L"MSFT_Partition", L"RemoveAccessPath");
    c.s(L"AccessPath", ap);
    return simple(c.run(path_of(p->Get())));
}

Result set_letter(const Target& t, std::uint64_t offset, wchar_t letter)
{
    if (letter && !valid_letter(letter)) return std::unexpected(std::wstring(L"drive letter must be C to Z"));
    auto s = open();
    if (!s) return std::unexpected(s.error());
    auto p = find_partition((*s)->svc.Get(), t, offset);
    if (!p) return std::unexpected(p.error());
    const wchar_t current = wchar_t(u16(p->Get(), L"DriveLetter"));
    if (current && letter && std::towupper(current) == std::towupper(letter)) return {};
    if (current) {
        if (auto r = remove_access_path(t, offset, std::wstring(1, current)); !r) return r;
    }
    if (!letter) return {};
    if (auto r = add_access_path(t, offset, std::wstring(1, letter)); !r) {
        // Put the old letter back so a refused letter does not leave the volume unreachable.
        if (current) (void)add_access_path(t, offset, std::wstring(1, current));
        return r;
    }
    return {};
}

Result set_attributes(const Target& t, std::uint64_t offset, const PartitionAttributes& a)
{
    auto s = open();
    if (!s) return std::unexpected(s.error());
    auto p = find_partition((*s)->svc.Get(), t, offset);
    if (!p) return std::unexpected(p.error());
    Call c((*s)->svc.Get(), L"MSFT_Partition", L"SetAttributes");
    if (a.read_only) c.b(L"IsReadOnly", *a.read_only);
    if (a.hidden) c.b(L"IsHidden", *a.hidden);
    if (a.active) c.b(L"IsActive", *a.active);
    if (a.no_default_letter) c.b(L"NoDefaultDriveLetter", *a.no_default_letter);
    if (a.gpt_type) c.s(L"GptType", braced(*a.gpt_type));
    if (a.mbr_type) c.u16(L"MbrType", *a.mbr_type);
    return simple(c.run(path_of(p->Get())));
}

// ---- virtual disks ----------------------------------------------------------

namespace {

VIRTUAL_STORAGE_TYPE storage_type(const std::wstring& path)
{
    std::wstring ext = path.size() > 5 ? lower(path.substr(path.size() - 5)) : std::wstring();
    VIRTUAL_STORAGE_TYPE st{};
    st.DeviceId = ext == L".vhdx" ? VIRTUAL_STORAGE_TYPE_DEVICE_VHDX : VIRTUAL_STORAGE_TYPE_DEVICE_VHD;
    st.VendorId = VIRTUAL_STORAGE_TYPE_VENDOR_MICROSOFT;
    return st;
}

class Handle {
public:
    ~Handle() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    HANDLE h = nullptr;
};

std::expected<void, std::wstring> open_vhd(const std::wstring& path, Handle& out, bool read_only)
{
    VIRTUAL_STORAGE_TYPE st = storage_type(path);
    OPEN_VIRTUAL_DISK_PARAMETERS op{};
    op.Version = OPEN_VIRTUAL_DISK_VERSION_2;
    op.Version2.ReadOnly = read_only ? TRUE : FALSE;
    const DWORD rc = OpenVirtualDisk(&st, path.c_str(), VIRTUAL_DISK_ACCESS_NONE, OPEN_VIRTUAL_DISK_FLAG_NONE, &op, &out.h);
    if (rc != ERROR_SUCCESS) return std::unexpected(L"open " + path + L": " + win32_text(rc));
    return {};
}

} // namespace

Result vhd_create(const std::wstring& path, std::uint64_t size, bool dynamic)
{
    if (size < 3 * MiB) return std::unexpected(std::wstring(L"virtual disk must be at least 3 MB"));
    VIRTUAL_STORAGE_TYPE st = storage_type(path);
    CREATE_VIRTUAL_DISK_PARAMETERS p{};
    p.Version = CREATE_VIRTUAL_DISK_VERSION_2;
    p.Version2.MaximumSize = align_up(size, MiB);
    Handle h;
    const DWORD rc = CreateVirtualDisk(&st, path.c_str(), VIRTUAL_DISK_ACCESS_NONE, nullptr,
                                       dynamic ? CREATE_VIRTUAL_DISK_FLAG_NONE : CREATE_VIRTUAL_DISK_FLAG_FULL_PHYSICAL_ALLOCATION,
                                       0, &p, nullptr, &h.h);
    if (rc != ERROR_SUCCESS) return std::unexpected(L"create " + path + L": " + win32_text(rc));
    return {};
}

Result vhd_attach(const std::wstring& path, bool read_only)
{
    Handle h;
    if (auto r = open_vhd(path, h, read_only); !r) return r;
    ATTACH_VIRTUAL_DISK_PARAMETERS ap{};
    ap.Version = ATTACH_VIRTUAL_DISK_VERSION_1;
    auto flags = ATTACH_VIRTUAL_DISK_FLAG_PERMANENT_LIFETIME;
    if (read_only) flags = ATTACH_VIRTUAL_DISK_FLAG(flags | ATTACH_VIRTUAL_DISK_FLAG_READ_ONLY);
    const DWORD rc = AttachVirtualDisk(h.h, nullptr, flags, 0, &ap, nullptr);
    if (rc != ERROR_SUCCESS) return std::unexpected(L"attach " + path + L": " + win32_text(rc));
    return {};
}

Result vhd_detach(const std::wstring& path)
{
    Handle h;
    if (auto r = open_vhd(path, h, false); !r) return r;
    const DWORD rc = DetachVirtualDisk(h.h, DETACH_VIRTUAL_DISK_FLAG_NONE, 0);
    if (rc != ERROR_SUCCESS) return std::unexpected(L"detach " + path + L": " + win32_text(rc));
    return {};
}

} // namespace ring0::disks
