// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/services.hpp"

#include <windows.h>
#include <winternl.h>
#include <aclapi.h>
#include <sddl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <tlhelp32.h>
#include <winevt.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cwctype>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_set>

#pragma comment(lib, "shlwapi.lib")

namespace ring0::svc {
namespace {

struct ScCloser {
    void operator()(SC_HANDLE h) const noexcept { if (h) CloseServiceHandle(h); }
};
using UniqueSc = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, ScCloser>;

struct HandleCloser {
    void operator()(HANDLE h) const noexcept { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

struct EvtCloser {
    void operator()(EVT_HANDLE h) const noexcept { if (h) EvtClose(h); }
};
using UniqueEvt = std::unique_ptr<std::remove_pointer_t<EVT_HANDLE>, EvtCloser>;

std::wstring system_message(DWORD code)
{
    wchar_t* buf = nullptr;
    const DWORD n = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::wstring msg;
    if (n && buf) {
        msg.assign(buf, n);
        while (!msg.empty() && (msg.back() == L'\r' || msg.back() == L'\n' || msg.back() == L' ' || msg.back() == L'.'))
            msg.pop_back();
    }
    if (buf) LocalFree(buf);
    if (msg.empty()) msg = std::format(L"error {}", code);
    return msg;
}

std::unexpected<std::wstring> fail(std::wstring_view what, DWORD code)
{
    return std::unexpected(std::format(L"{}: {}", what, system_message(code)));
}

std::unexpected<std::wstring> fail_last(std::wstring_view what) { return fail(what, GetLastError()); }

std::wstring lower(std::wstring_view s)
{
    std::wstring out(s);
    for (auto& c : out) c = static_cast<wchar_t>(std::towlower(c));
    return out;
}

std::expected<UniqueSc, std::wstring> open_scm(DWORD access)
{
    SC_HANDLE h = OpenSCManagerW(nullptr, nullptr, access);
    if (!h) return fail_last(L"cannot open the service manager");
    return UniqueSc(h);
}

std::expected<UniqueSc, std::wstring> open_service(SC_HANDLE scm, std::wstring_view name, DWORD access)
{
    SC_HANDLE h = OpenServiceW(scm, std::wstring(name).c_str(), access);
    if (!h) return fail_last(std::format(L"cannot open {}", name));
    return UniqueSc(h);
}

std::expected<UniqueSc, std::wstring> open_service(std::wstring_view name, DWORD access)
{
    auto scm = open_scm(SC_MANAGER_CONNECT);
    if (!scm) return std::unexpected(scm.error());
    return open_service(scm->get(), name, access);
}

// QueryServiceConfig2 into a correctly sized buffer; empty on any failure, which for
// the optional info levels mostly means "not configured".
std::vector<BYTE> config2(SC_HANDLE h, DWORD level)
{
    DWORD need = 0;
    QueryServiceConfig2W(h, level, nullptr, 0, &need);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || need == 0) return {};
    std::vector<BYTE> buf(need);
    if (!QueryServiceConfig2W(h, level, buf.data(), need, &need)) return {};
    return buf;
}

void multi_sz(const wchar_t* p, std::vector<std::wstring>& out)
{
    if (!p) return;
    while (*p) {
        std::wstring s(p);
        p += s.size() + 1;
        out.push_back(std::move(s));
    }
}

std::wstring indirect(const wchar_t* s)
{
    if (!s) return {};
    if (s[0] != L'@') return s;
    std::array<wchar_t, 2048> buf{};
    if (SUCCEEDED(SHLoadIndirectString(s, buf.data(), UINT(buf.size()), nullptr))) return buf.data();
    return s;
}

std::wstring windows_dir()
{
    std::array<wchar_t, MAX_PATH + 1> buf{};
    UINT n = GetWindowsDirectoryW(buf.data(), UINT(buf.size()));
    return n > 0 && n < buf.size() ? std::wstring(buf.data(), n) : std::wstring(L"C:\\Windows");
}

std::wstring expand(std::wstring_view s)
{
    std::wstring in(s);
    DWORD n = ExpandEnvironmentStringsW(in.c_str(), nullptr, 0);
    if (n == 0) return in;
    std::wstring out(n, L'\0');
    ExpandEnvironmentStringsW(in.c_str(), out.data(), n);
    while (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

// Kernel-style prefixes the SCM accepts in ImagePath but Win32 file APIs do not.
std::wstring dos_path(std::wstring p)
{
    if (p.starts_with(L"\\??\\")) p.erase(0, 4);
    const std::wstring lp = lower(p);
    if (lp.starts_with(L"\\systemroot\\")) p = windows_dir() + p.substr(11);
    else if (lp.starts_with(L"system32\\") || lp.starts_with(L"syswow64\\")) p = windows_dir() + L"\\" + p;
    return p;
}

bool is_file(const std::wstring& p)
{
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring_view dir_of(std::wstring_view p)
{
    auto pos = p.find_last_of(L"\\/");
    return pos == std::wstring_view::npos ? std::wstring_view{} : p.substr(0, pos);
}

// Same idea as the forensic view: folders a non-admin can drop files into. Here the
// binary runs as a service account, so the folder's ACL matters as much as where it is.
const std::vector<std::wstring>& writable_roots()
{
    static const std::vector<std::wstring> roots = [] {
        std::vector<std::wstring> r;
        for (const KNOWNFOLDERID* id : {&FOLDERID_LocalAppData, &FOLDERID_RoamingAppData,
                                        &FOLDERID_Downloads, &FOLDERID_Public}) {
            PWSTR p = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(*id, 0, nullptr, &p)) && p) r.push_back(lower(p));
            CoTaskMemFree(p);
        }
        std::array<wchar_t, MAX_PATH + 1> tmp{};
        DWORD n = GetTempPathW(DWORD(tmp.size()), tmp.data());
        if (n > 0 && n < tmp.size()) {
            std::array<wchar_t, 32768> lng{};
            DWORD m = GetLongPathNameW(tmp.data(), lng.data(), DWORD(lng.size()));
            std::wstring t = lower(m > 0 && m < lng.size() ? std::wstring(lng.data(), m) : std::wstring(tmp.data(), n));
            while (t.size() > 3 && t.back() == L'\\') t.pop_back();
            r.push_back(std::move(t));
        }
        std::erase_if(r, [](const std::wstring& s) { return s.size() <= 3; });
        return r;
    }();
    return roots;
}

bool users_can_write(const std::wstring& dir)
{
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(dir.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                              &dacl, nullptr, &sd) != ERROR_SUCCESS)
        return false;
    std::unique_ptr<void, decltype(&LocalFree)> hold(sd, &LocalFree);
    if (!dacl) return true;   // a null DACL grants everyone everything

    static const std::array<WELL_KNOWN_SID_TYPE, 4> weak = {
        WinBuiltinUsersSid, WinAuthenticatedUserSid, WinWorldSid, WinInteractiveSid};
    std::array<std::array<BYTE, SECURITY_MAX_SID_SIZE>, 4> sids{};
    for (std::size_t i = 0; i < weak.size(); ++i) {
        DWORD cb = SECURITY_MAX_SID_SIZE;
        CreateWellKnownSid(weak[i], nullptr, sids[i].data(), &cb);
    }
    constexpr DWORD kWrite = FILE_ADD_FILE | FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_WRITE |
                             GENERIC_ALL | WRITE_DAC | WRITE_OWNER;
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
        void* ace = nullptr;
        if (!GetAce(dacl, i, &ace)) continue;
        auto* hdr = static_cast<ACE_HEADER*>(ace);
        if (hdr->AceType != ACCESS_ALLOWED_ACE_TYPE || (hdr->AceFlags & INHERIT_ONLY_ACE)) continue;
        auto* allowed = static_cast<ACCESS_ALLOWED_ACE*>(ace);
        if (!(allowed->Mask & kWrite)) continue;
        PSID sid = &allowed->SidStart;
        for (auto& w : sids)
            if (EqualSid(sid, w.data())) return true;
    }
    return false;
}

std::wstring writable_root_of(const std::wstring& binary)
{
    if (binary.empty()) return {};
    const std::wstring dir(dir_of(binary));
    const std::wstring ld = lower(dir);
    for (const auto& root : writable_roots())
        if (ld.starts_with(root) && (ld.size() == root.size() || ld[root.size()] == L'\\')) return root;
    if (!dir.empty() && users_can_write(dir)) return dir;
    return {};
}

std::wstring guid_text(const GUID& g)
{
    std::array<wchar_t, 64> buf{};
    StringFromGUID2(g, buf.data(), int(buf.size()));
    return lower(buf.data());
}

std::wstring sid_type_text(DWORD t)
{
    switch (t) {
    case SERVICE_SID_TYPE_NONE: return L"none";
    case SERVICE_SID_TYPE_UNRESTRICTED: return L"unrestricted";
    case SERVICE_SID_TYPE_RESTRICTED: return L"restricted";
    default: return std::format(L"{}", t);
    }
}

std::wstring data_item(const SERVICE_TRIGGER_SPECIFIC_DATA_ITEM& d)
{
    switch (d.dwDataType) {
    case SERVICE_TRIGGER_DATA_TYPE_STRING: {
        std::vector<std::wstring> parts;
        const auto* p = reinterpret_cast<const wchar_t*>(d.pData);
        const auto* end = p + d.cbData / sizeof(wchar_t);
        while (p < end && *p) {
            std::wstring s;
            while (p < end && *p) s.push_back(*p++);
            parts.push_back(std::move(s));
            ++p;
        }
        std::wstring out;
        for (const auto& s : parts) out += (out.empty() ? L"" : L", ") + s;
        return out;
    }
    case SERVICE_TRIGGER_DATA_TYPE_LEVEL:
        return d.cbData ? std::format(L"level {}", unsigned(d.pData[0])) : std::wstring{};
    default: {
        std::wstring out;
        for (DWORD i = 0; i < std::min<DWORD>(d.cbData, 16); ++i) out += std::format(L"{:02x}", unsigned(d.pData[i]));
        if (d.cbData > 16) out += L"…";
        return out;
    }
    }
}

std::wstring hex_utf16(std::wstring_view hex)
{
    std::wstring out;
    auto nib = [](wchar_t c) -> int {
        if (c >= L'0' && c <= L'9') return c - L'0';
        if (c >= L'a' && c <= L'f') return c - L'a' + 10;
        if (c >= L'A' && c <= L'F') return c - L'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i + 3 < hex.size(); i += 4) {
        const int a = nib(hex[i]), b = nib(hex[i + 1]), c = nib(hex[i + 2]), d = nib(hex[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0) break;
        const wchar_t ch = wchar_t((c << 12) | (d << 8) | (a << 4) | b);
        if (ch == 0) break;
        out.push_back(ch);
    }
    return out;
}

Result wait_state(SC_HANDLE h, DWORD target, std::wstring_view name, DWORD timeout_ms = 30000)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        SERVICE_STATUS_PROCESS s{};
        DWORD need = 0;
        if (!QueryServiceStatusEx(h, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&s), sizeof s, &need))
            return fail_last(std::format(L"cannot query {}", name));
        if (s.dwCurrentState == target) return {};
        // A start that fails lands back in stopped; waiting on would only time out.
        if (target == SERVICE_RUNNING && s.dwCurrentState == SERVICE_STOPPED)
            return std::unexpected(std::format(L"{} stopped during start: {}", name,
                s.dwWin32ExitCode == ERROR_SERVICE_SPECIFIC_ERROR
                    ? std::format(L"service error {}", s.dwServiceSpecificExitCode)
                    : system_message(s.dwWin32ExitCode)));
        if (std::chrono::steady_clock::now() > until)
            return std::unexpected(std::format(L"{} did not reach the requested state in {} s", name, timeout_ms / 1000));
        std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp<DWORD>(s.dwWaitHint / 10, 100, 1000)));
    }
}

Result control(std::wstring_view name, DWORD code, DWORD access, DWORD target, std::wstring_view verb)
{
    auto h = open_service(name, access | SERVICE_QUERY_STATUS);
    if (!h) return std::unexpected(h.error());
    SERVICE_STATUS st{};
    if (!ControlService(h->get(), code, &st)) return fail_last(std::format(L"cannot {} {}", verb, name));
    return wait_state(h->get(), target, name);
}

} // namespace

std::wstring describe_trigger(std::uint32_t type, std::uint32_t action, std::wstring_view subtype,
                              const std::vector<std::wstring>& data)
{
    const std::wstring verb = action == SERVICE_TRIGGER_ACTION_SERVICE_STOP ? L"stops" : L"starts";
    const std::wstring g = lower(subtype);
    std::wstring joined;
    for (const auto& d : data) if (!d.empty()) joined += (joined.empty() ? L"" : L", ") + d;
    const auto with = [&](std::wstring s) { return joined.empty() ? s : s + L" (" + joined + L")"; };

    switch (type) {
    case SERVICE_TRIGGER_TYPE_DEVICE_INTERFACE_ARRIVAL: {
        static const std::map<std::wstring, std::wstring> known = {
            {L"{a5dcbf10-6530-11d2-901f-00c04fb951ed}", L"a usb device"},
            {L"{4d1e55b2-f16f-11cf-88cb-001111000030}", L"an input (hid) device"},
            {L"{0850302a-b344-4fda-9be9-90576b8d46f0}", L"a bluetooth radio"},
            {L"{53f56307-b6bf-11d0-94f2-00a0c91efb8b}", L"a disk"},
            {L"{6bdd1fc6-810f-11d0-bec7-08002be2092f}", L"a still image device"},
            {L"{e6f07b5f-ee97-4a90-b076-33f57bf4eaa7}", L"a smart card reader"},
            {L"{50dd5230-ba8a-11d1-bf5d-0000f805f530}", L"a smart card reader"},
            {L"{cac88484-7515-4c03-82e6-71a87abac361}", L"a network adapter"},
            {L"{65e8773d-8f56-11d0-a3b9-00a0c9223196}", L"an audio device"},
            {L"{e5323777-f976-4f5b-9b55-b94699c46e44}", L"a camera"},
            {L"{28d78fad-5a12-11d1-ae5b-0000f803a8c2}", L"a printer port"},
        };
        auto it = known.find(g);
        return with(std::format(L"{} when {} arrives", verb, it != known.end() ? it->second : L"a device of class " + g));
    }
    case SERVICE_TRIGGER_TYPE_IP_ADDRESS_AVAILABILITY:
        return g == L"{cc4ba62a-162e-4648-847a-b6bdf993e335}"
            ? verb + L" when the last ip address goes away"
            : verb + L" when the first ip address becomes available";
    case SERVICE_TRIGGER_TYPE_DOMAIN_JOIN:
        return g == L"{ddaf516e-58c2-4866-9574-c3b615d42ea1}"
            ? verb + L" when the machine leaves a domain"
            : verb + L" when the machine joins a domain";
    case SERVICE_TRIGGER_TYPE_FIREWALL_PORT_EVENT:
        return with(g == L"{a144ed38-8e12-4de4-9d96-e64740b1a524}"
            ? verb + L" when a firewall port closes"
            : verb + L" when a firewall port opens");
    case SERVICE_TRIGGER_TYPE_GROUP_POLICY:
        return g == L"{54fb46c8-f089-464c-b1fd-59d1b62c3b50}"
            ? verb + L" when user group policy changes"
            : verb + L" when machine group policy changes";
    case SERVICE_TRIGGER_TYPE_NETWORK_ENDPOINT:
        if (g == L"{1f81d131-3fac-4537-9e0c-7e7b0c2f4b55}") return with(verb + L" when a client opens its named pipe");
        if (g == L"{bc90d167-9470-4139-a9ba-be0bbbf5b74d}") return with(verb + L" when a client calls its rpc interface");
        return with(verb + L" on a network request");
    case SERVICE_TRIGGER_TYPE_CUSTOM_SYSTEM_STATE_CHANGE:
        return with(std::format(L"{} on system state change {}", verb, g));
    case SERVICE_TRIGGER_TYPE_CUSTOM:
        return with(std::format(L"{} on an event from provider {}", verb, g));
    case SERVICE_TRIGGER_TYPE_AGGREGATE:
        return with(std::format(L"{} on a combined trigger {}", verb, g));
    default:
        return with(std::format(L"{} on trigger type {}", verb, type));
    }
}

std::wstring resolve_binary(std::wstring_view command, bool* unquoted_spaces)
{
    if (unquoted_spaces) *unquoted_spaces = false;
    std::wstring cmd = expand(command);
    while (!cmd.empty() && cmd.front() == L' ') cmd.erase(0, 1);
    if (cmd.empty()) return {};
    if (cmd.front() == L'"') {
        const auto end = cmd.find(L'"', 1);
        std::wstring p = dos_path(cmd.substr(1, end == std::wstring::npos ? std::wstring::npos : end - 1));
        return is_file(p) ? p : (is_file(p + L".exe") ? p + L".exe" : p);
    }
    // CreateProcess semantics: try each space-delimited prefix, shortest first.
    std::size_t pos = 0;
    for (;;) {
        const auto sp = cmd.find(L' ', pos);
        std::wstring cand = dos_path(cmd.substr(0, sp));
        std::wstring hit;
        if (is_file(cand)) hit = cand;
        else if (is_file(cand + L".exe")) hit = cand + L".exe";
        if (!hit.empty()) {
            if (unquoted_spaces) *unquoted_spaces = hit.find(L' ') != std::wstring::npos;
            return hit;
        }
        if (sp == std::wstring::npos) break;
        pos = sp + 1;
    }
    return {};
}

std::expected<std::vector<Status>, std::wstring> enumerate_status()
{
    auto scm = open_scm(SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE);
    if (!scm) return std::unexpected(scm.error());
    std::vector<BYTE> buf(256 * 1024);
    std::vector<Status> out;
    DWORD resume = 0;
    for (;;) {
        DWORD need = 0, count = 0;
        const BOOL ok = EnumServicesStatusExW(scm->get(), SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                                              buf.data(), DWORD(buf.size()), &need, &count, &resume, nullptr);
        const DWORD err = ok ? ERROR_SUCCESS : GetLastError();
        if (!ok && err != ERROR_MORE_DATA) return fail(L"cannot list services", err);
        const auto* e = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
        for (DWORD i = 0; i < count; ++i) {
            Status s;
            s.name = e[i].lpServiceName;
            s.state = e[i].ServiceStatusProcess.dwCurrentState;
            s.pid = e[i].ServiceStatusProcess.dwProcessId;
            s.controls = e[i].ServiceStatusProcess.dwControlsAccepted;
            s.win32_exit = e[i].ServiceStatusProcess.dwWin32ExitCode;
            s.service_exit = e[i].ServiceStatusProcess.dwServiceSpecificExitCode;
            s.type = e[i].ServiceStatusProcess.dwServiceType;
            out.push_back(std::move(s));
        }
        if (ok) break;
        if (need > buf.size()) buf.resize(need);
    }
    return out;
}

std::expected<std::vector<Info>, std::wstring> enumerate()
{
    auto scm = open_scm(SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE);
    if (!scm) return std::unexpected(scm.error());

    std::vector<BYTE> buf(256 * 1024);
    std::vector<Info> out;
    DWORD resume = 0;
    for (;;) {
        DWORD need = 0, count = 0;
        const BOOL ok = EnumServicesStatusExW(scm->get(), SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                                              buf.data(), DWORD(buf.size()), &need, &count, &resume, nullptr);
        const DWORD err = ok ? ERROR_SUCCESS : GetLastError();
        if (!ok && err != ERROR_MORE_DATA) return fail(L"cannot list services", err);
        const auto* e = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
        for (DWORD i = 0; i < count; ++i) {
            Info s;
            s.name = e[i].lpServiceName;
            s.display = e[i].lpDisplayName ? e[i].lpDisplayName : L"";
            s.state = e[i].ServiceStatusProcess.dwCurrentState;
            s.pid = e[i].ServiceStatusProcess.dwProcessId;
            s.controls = e[i].ServiceStatusProcess.dwControlsAccepted;
            s.win32_exit = e[i].ServiceStatusProcess.dwWin32ExitCode;
            s.service_exit = e[i].ServiceStatusProcess.dwServiceSpecificExitCode;
            s.type = e[i].ServiceStatusProcess.dwServiceType;
            out.push_back(std::move(s));
        }
        if (ok) break;
        if (need > buf.size()) buf.resize(need);
    }

    for (auto& s : out) {
        SC_HANDLE raw = OpenServiceW(scm->get(), s.name.c_str(), SERVICE_QUERY_CONFIG);
        if (!raw) continue;
        UniqueSc h(raw);

        DWORD need = 0;
        QueryServiceConfigW(h.get(), nullptr, 0, &need);
        if (need) {
            std::vector<BYTE> cb(need);
            auto* qc = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(cb.data());
            if (QueryServiceConfigW(h.get(), qc, need, &need)) {
                s.command = qc->lpBinaryPathName ? qc->lpBinaryPathName : L"";
                s.account = qc->lpServiceStartName ? qc->lpServiceStartName : L"";
                s.group = qc->lpLoadOrderGroup ? qc->lpLoadOrderGroup : L"";
                switch (qc->dwStartType) {
                case SERVICE_BOOT_START: s.start = Start::Boot; break;
                case SERVICE_SYSTEM_START: s.start = Start::System; break;
                case SERVICE_AUTO_START: s.start = Start::Auto; break;
                case SERVICE_DISABLED: s.start = Start::Disabled; break;
                default: s.start = Start::Manual; break;
                }
                multi_sz(qc->lpDependencies, s.depends_on);
            }
        }

        if (auto b = config2(h.get(), SERVICE_CONFIG_DESCRIPTION); !b.empty())
            s.description = indirect(reinterpret_cast<SERVICE_DESCRIPTIONW*>(b.data())->lpDescription);
        if (s.start == Start::Auto)
            if (auto b = config2(h.get(), SERVICE_CONFIG_DELAYED_AUTO_START_INFO); !b.empty())
                if (reinterpret_cast<SERVICE_DELAYED_AUTO_START_INFO*>(b.data())->fDelayedAutostart)
                    s.start = Start::AutoDelayed;
        if (auto b = config2(h.get(), SERVICE_CONFIG_FAILURE_ACTIONS); !b.empty()) {
            const auto* fa = reinterpret_cast<SERVICE_FAILURE_ACTIONSW*>(b.data());
            s.reset_period_s = fa->dwResetPeriod;
            if (fa->lpCommand) s.failure_command = fa->lpCommand;
            for (DWORD i = 0; i < fa->cActions && fa->lpsaActions; ++i)
                s.failure_actions.push_back({int(fa->lpsaActions[i].Type), fa->lpsaActions[i].Delay});
        }
        if (auto b = config2(h.get(), SERVICE_CONFIG_FAILURE_ACTIONS_FLAG); !b.empty())
            s.failure_on_nonzero_exit = reinterpret_cast<SERVICE_FAILURE_ACTIONS_FLAG*>(b.data())->fFailureActionsOnNonCrashFailures != 0;
        if (auto b = config2(h.get(), SERVICE_CONFIG_SERVICE_SID_INFO); !b.empty())
            s.sid_type = sid_type_text(reinterpret_cast<SERVICE_SID_INFO*>(b.data())->dwServiceSidType);
        if (auto b = config2(h.get(), SERVICE_CONFIG_REQUIRED_PRIVILEGES_INFO); !b.empty())
            multi_sz(reinterpret_cast<SERVICE_REQUIRED_PRIVILEGES_INFOW*>(b.data())->pmszRequiredPrivileges, s.privileges);
        if (auto b = config2(h.get(), SERVICE_CONFIG_TRIGGER_INFO); !b.empty()) {
            const auto* ti = reinterpret_cast<SERVICE_TRIGGER_INFO*>(b.data());
            for (DWORD i = 0; i < ti->cTriggers && ti->pTriggers; ++i) {
                const auto& t = ti->pTriggers[i];
                std::vector<std::wstring> data;
                for (DWORD k = 0; k < t.cDataItems && t.pDataItems; ++k) data.push_back(data_item(t.pDataItems[k]));
                s.triggers.push_back(describe_trigger(t.dwTriggerType, t.dwAction,
                                                      t.pTriggerSubtype ? guid_text(*t.pTriggerSubtype) : L"", data));
            }
            s.trigger_start = ti->cTriggers > 0;
        }

        s.binary = resolve_binary(s.command, &s.unquoted_spaces);
        // Hosted services are DLLs inside svchost; the DLL is what to judge and sign-check.
        {
            std::array<wchar_t, 1024> dll{};
            DWORD cb = DWORD(dll.size() * sizeof(wchar_t));
            const std::wstring key = L"SYSTEM\\CurrentControlSet\\Services\\" + s.name + L"\\Parameters";
            if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"ServiceDll", RRF_RT_REG_SZ, nullptr, dll.data(), &cb) == ERROR_SUCCESS)
                s.service_dll = dos_path(dll.data());
        }
        s.writable_root = writable_root_of(s.service_dll.empty() ? s.binary : s.service_dll);
    }
    return out;
}

Result start(std::wstring_view name)
{
    auto h = open_service(name, SERVICE_START | SERVICE_QUERY_STATUS);
    if (!h) return std::unexpected(h.error());
    if (!StartServiceW(h->get(), 0, nullptr)) {
        const DWORD e = GetLastError();
        if (e != ERROR_SERVICE_ALREADY_RUNNING) return fail(std::format(L"cannot start {}", name), e);
    }
    return wait_state(h->get(), SERVICE_RUNNING, name);
}

std::vector<std::wstring> dependents(std::wstring_view name, bool active_only)
{
    std::vector<std::wstring> out;
    auto h = open_service(name, SERVICE_ENUMERATE_DEPENDENTS);
    if (!h) return out;
    DWORD need = 0, count = 0;
    const DWORD which = active_only ? SERVICE_ACTIVE : SERVICE_STATE_ALL;
    if (EnumDependentServicesW(h->get(), which, nullptr, 0, &need, &count)) return out;
    if (GetLastError() != ERROR_MORE_DATA) return out;
    std::vector<BYTE> buf(need);
    auto* e = reinterpret_cast<ENUM_SERVICE_STATUSW*>(buf.data());
    if (!EnumDependentServicesW(h->get(), which, e, need, &need, &count)) return out;
    for (DWORD i = 0; i < count; ++i) out.emplace_back(e[i].lpServiceName);
    return out;
}

Result stop(std::wstring_view name, bool with_dependents, std::vector<std::wstring>* stopped)
{
    if (with_dependents) {
        // The SCM lists dependents in reverse start order, which is the safe stop order.
        for (const auto& d : dependents(name, true)) {
            auto r = control(d, SERVICE_CONTROL_STOP, SERVICE_STOP, SERVICE_STOPPED, L"stop");
            if (!r) return r;
            if (stopped) stopped->push_back(d);
        }
    }
    auto h = open_service(name, SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!h) return std::unexpected(h.error());
    SERVICE_STATUS st{};
    if (!ControlService(h->get(), SERVICE_CONTROL_STOP, &st)) {
        const DWORD e = GetLastError();
        if (e != ERROR_SERVICE_NOT_ACTIVE) return fail(std::format(L"cannot stop {}", name), e);
    }
    auto r = wait_state(h->get(), SERVICE_STOPPED, name);
    if (r && stopped) stopped->emplace_back(name);
    return r;
}

Result restart(std::wstring_view name)
{
    std::vector<std::wstring> stopped;
    if (auto r = stop(name, true, &stopped); !r) return r;
    if (auto r = start(name); !r) return r;
    // Bring back what the stop took down, dependencies before the things on top of them.
    for (auto it = stopped.rbegin(); it != stopped.rend(); ++it) {
        if (lower(*it) == lower(name)) continue;
        if (auto r = start(*it); !r) return r;
    }
    return {};
}

Result pause(std::wstring_view name)
{
    return control(name, SERVICE_CONTROL_PAUSE, SERVICE_PAUSE_CONTINUE, SERVICE_PAUSED, L"pause");
}

Result resume(std::wstring_view name)
{
    return control(name, SERVICE_CONTROL_CONTINUE, SERVICE_PAUSE_CONTINUE, SERVICE_RUNNING, L"continue");
}

Result set_start(std::wstring_view name, Start start)
{
    auto h = open_service(name, SERVICE_CHANGE_CONFIG);
    if (!h) return std::unexpected(h.error());
    DWORD type = SERVICE_DEMAND_START;
    switch (start) {
    case Start::Boot: type = SERVICE_BOOT_START; break;
    case Start::System: type = SERVICE_SYSTEM_START; break;
    case Start::Auto:
    case Start::AutoDelayed: type = SERVICE_AUTO_START; break;
    case Start::Manual: type = SERVICE_DEMAND_START; break;
    case Start::Disabled: type = SERVICE_DISABLED; break;
    }
    if (!ChangeServiceConfigW(h->get(), SERVICE_NO_CHANGE, type, SERVICE_NO_CHANGE,
                              nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr))
        return fail_last(std::format(L"cannot change startup of {}", name));
    if (type == SERVICE_AUTO_START) {
        SERVICE_DELAYED_AUTO_START_INFO d{start == Start::AutoDelayed};
        if (!ChangeServiceConfig2W(h->get(), SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &d))
            return fail_last(std::format(L"cannot set delayed start on {}", name));
    }
    return {};
}

Result set_failure_actions(std::wstring_view name, std::uint32_t reset_period_s,
                           const std::vector<FailureAction>& actions)
{
    auto h = open_service(name, SERVICE_CHANGE_CONFIG | SERVICE_START);
    if (!h) return std::unexpected(h.error());
    std::vector<SC_ACTION> sa;
    for (const auto& a : actions) sa.push_back({SC_ACTION_TYPE(a.type), a.delay_ms});
    SERVICE_FAILURE_ACTIONSW fa{};
    fa.dwResetPeriod = reset_period_s;
    fa.cActions = DWORD(sa.size());
    fa.lpsaActions = sa.empty() ? nullptr : sa.data();
    if (!ChangeServiceConfig2W(h->get(), SERVICE_CONFIG_FAILURE_ACTIONS, &fa))
        return fail_last(std::format(L"cannot set recovery for {}", name));
    return {};
}

Result remove(std::wstring_view name)
{
    auto h = open_service(name, DELETE);
    if (!h) return std::unexpected(h.error());
    if (!DeleteService(h->get())) return fail_last(std::format(L"cannot delete {}", name));
    return {};
}

std::expected<std::vector<ScmEvent>, std::wstring> scm_history(int days)
{
    const std::wstring query = std::format(
        L"*[System[Provider[@Name='Service Control Manager'] and "
        L"(EventID=7000 or EventID=7009 or EventID=7023 or EventID=7031 or EventID=7034 or EventID=7036) and "
        L"TimeCreated[timediff(@SystemTime) <= {}]]]",
        std::int64_t(days) * 86400000);
    UniqueEvt q(EvtQuery(nullptr, L"System", query.c_str(), EvtQueryChannelPath | EvtQueryReverseDirection));
    if (!q) return fail_last(L"cannot query the system log");
    UniqueEvt sys(EvtCreateRenderContext(0, nullptr, EvtRenderContextSystem));
    UniqueEvt user(EvtCreateRenderContext(0, nullptr, EvtRenderContextUser));
    if (!sys || !user) return fail_last(L"cannot create an event render context");

    std::vector<ScmEvent> out;
    std::vector<BYTE> buf(8192);
    std::wstring xml;
    constexpr std::size_t kCap = 30000;
    std::array<EVT_HANDLE, 64> batch{};
    while (out.size() < kCap) {
        DWORD got = 0;
        if (!EvtNext(q.get(), DWORD(batch.size()), batch.data(), 1000, 0, &got)) break;
        for (DWORD i = 0; i < got; ++i) {
            UniqueEvt ev(batch[i]);
            ScmEvent e;
            DWORD used = 0, props = 0;
            auto render = [&](EVT_HANDLE ctx) {
                if (EvtRender(ctx, ev.get(), EvtRenderEventValues, DWORD(buf.size()), buf.data(), &used, &props)) return true;
                if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return false;
                buf.resize(used);
                return EvtRender(ctx, ev.get(), EvtRenderEventValues, DWORD(buf.size()), buf.data(), &used, &props) != FALSE;
            };
            if (!render(sys.get())) continue;
            {
                const auto* v = reinterpret_cast<const EVT_VARIANT*>(buf.data());
                e.id = v[EvtSystemEventID].UInt16Val;
                const ULONGLONG ft = v[EvtSystemTimeCreated].FileTimeVal;
                e.time_ms = double(ft / 10000ULL) - 11644473600000.0;
            }
            if (render(user.get())) {
                const auto* v = reinterpret_cast<const EVT_VARIANT*>(buf.data());
                for (DWORD k = 0; k < props; ++k) {
                    if ((v[k].Type & EVT_VARIANT_TYPE_MASK) == EvtVarTypeString && v[k].StringVal)
                        e.params.emplace_back(v[k].StringVal);
                    else if ((v[k].Type & EVT_VARIANT_TYPE_MASK) == EvtVarTypeUInt32)
                        e.params.push_back(std::format(L"{}", v[k].UInt32Val));
                    else
                        e.params.emplace_back();
                }
            }
            // 7036 carries the key name and numeric state in its binary data, which is
            // the only locale-independent part of the record.
            if (e.id == 7036) {
                DWORD xused = 0, xprops = 0;
                std::vector<wchar_t> xb(2048);
                if (!EvtRender(nullptr, ev.get(), EvtRenderEventXml, DWORD(xb.size() * sizeof(wchar_t)), xb.data(), &xused, &xprops)
                    && GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
                    xb.resize(xused / sizeof(wchar_t) + 1);
                    EvtRender(nullptr, ev.get(), EvtRenderEventXml, DWORD(xb.size() * sizeof(wchar_t)), xb.data(), &xused, &xprops);
                }
                const std::wstring_view x(xb.data());
                const auto b = x.find(L"<Binary>");
                const auto be = x.find(L"</Binary>");
                if (b != std::wstring_view::npos && be != std::wstring_view::npos && be > b) {
                    const std::wstring text = hex_utf16(x.substr(b + 8, be - b - 8));
                    const auto slash = text.rfind(L'/');
                    if (slash != std::wstring::npos) {
                        e.service = text.substr(0, slash);
                        e.state_code = _wtoi(text.c_str() + slash + 1);
                    } else {
                        e.service = text;
                    }
                }
            }
            out.push_back(std::move(e));
        }
    }
    return out;
}

std::vector<TaggedThread> tagged_threads(const std::vector<std::uint32_t>& pids)
{
    std::vector<TaggedThread> out;
    if (pids.empty()) return out;

    using QueryThreadFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    struct TagQuery { ULONG pid; ULONG tag; ULONG reserved; PVOID buffer; };
    using QueryTagFn = DWORD(WINAPI*)(PVOID, ULONG, TagQuery*);
    struct ThreadBasic {
        LONG ExitStatus;
        PVOID TebBaseAddress;
        CLIENT_ID ClientId;
        ULONG_PTR AffinityMask;
        LONG Priority;
        LONG BasePriority;
    };

    static const auto query_thread = reinterpret_cast<QueryThreadFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread")));
    static const auto query_tag = [] {
        HMODULE m = LoadLibraryExW(L"sechost.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        FARPROC f = m ? GetProcAddress(m, "I_QueryTagInformation") : nullptr;
        if (!f) {
            m = LoadLibraryExW(L"advapi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            f = m ? GetProcAddress(m, "I_QueryTagInformation") : nullptr;
        }
        return reinterpret_cast<QueryTagFn>(reinterpret_cast<void*>(f));
    }();
    if (!query_thread || !query_tag) return out;

    // Tags are stable for the life of a host, so a name lookup (an RPC to the SCM) is paid once.
    static std::mutex cache_mu;
    static std::map<std::pair<std::uint32_t, std::uint32_t>, std::wstring> cache;

    // TEB.SubProcessTag on x64. svchost is always native, so the WOW64 layout never applies.
    constexpr std::size_t kSubProcessTagOffset = 0x1720;

    const std::unordered_set<std::uint32_t> want(pids.begin(), pids.end());
    std::map<std::uint32_t, UniqueHandle> procs;
    for (auto pid : want) {
        HANDLE p = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (p) procs.emplace(pid, UniqueHandle(p));
    }

    UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
    if (snap.get() == INVALID_HANDLE_VALUE) return out;
    THREADENTRY32 te{};
    te.dwSize = sizeof te;
    for (BOOL ok = Thread32First(snap.get(), &te); ok; ok = Thread32Next(snap.get(), &te)) {
        auto proc = procs.find(te.th32OwnerProcessID);
        if (proc == procs.end()) continue;
        UniqueHandle th(OpenThread(THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID));
        if (!th) continue;
        TaggedThread t;
        t.pid = te.th32OwnerProcessID;
        t.tid = te.th32ThreadID;
        FILETIME c{}, x{}, k{}, u{};
        if (GetThreadTimes(th.get(), &c, &x, &k, &u))
            t.cpu_100ns = (ULARGE_INTEGER{{k.dwLowDateTime, k.dwHighDateTime}}.QuadPart) +
                          (ULARGE_INTEGER{{u.dwLowDateTime, u.dwHighDateTime}}.QuadPart);
        ThreadBasic tbi{};
        if (query_thread(th.get(), 0, &tbi, sizeof tbi, nullptr) >= 0 && tbi.TebBaseAddress) {
            ULONG tag = 0;
            SIZE_T read = 0;
            const auto addr = static_cast<const BYTE*>(tbi.TebBaseAddress) + kSubProcessTagOffset;
            if (ReadProcessMemory(proc->second.get(), addr, &tag, sizeof tag, &read) && read == sizeof tag) t.tag = tag;
        }
        if (t.tag) {
            std::lock_guard lock(cache_mu);
            auto key = std::make_pair(t.pid, t.tag);
            auto it = cache.find(key);
            if (it == cache.end()) {
                TagQuery q{t.pid, t.tag, 0, nullptr};
                std::wstring name;
                if (query_tag(nullptr, 1, &q) == ERROR_SUCCESS && q.buffer) {
                    name = static_cast<const wchar_t*>(q.buffer);
                    LocalFree(q.buffer);
                }
                it = cache.emplace(key, name).first;
            }
            t.service = it->second;
        }
        out.push_back(std::move(t));
    }
    return out;
}

} // namespace ring0::svc
