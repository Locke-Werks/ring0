// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/tasks.hpp"

#include "core/trust.hpp"

#include <windows.h>
#include <oleauto.h>
#include <shlobj.h>
#include <taskschd.h>
#include <winevt.h>
#include <wrl/client.h>

#include <array>
#include <cwchar>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace ring0 {
namespace {

using namespace ring0::tasks;

// ---- COM plumbing -----------------------------------------------------------

class ComScope {
public:
    ComScope() {
        const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        // A pool thread someone already put in an STA still works for these
        // in-proc calls; only balance what this scope actually did.
        owns_ = SUCCEEDED(hr);
    }
    ~ComScope() { if (owns_) ::CoUninitialize(); }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

private:
    bool owns_ = false;
};

class Bstr {
public:
    Bstr() = default;
    explicit Bstr(std::wstring_view s) : b_(::SysAllocStringLen(s.data(), static_cast<UINT>(s.size()))) {}
    ~Bstr() { ::SysFreeString(b_); }
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    BSTR* out() { ::SysFreeString(b_); b_ = nullptr; return &b_; }
    BSTR get() const { return b_; }
    std::wstring str() const { return b_ ? std::wstring(b_, ::SysStringLen(b_)) : std::wstring{}; }

private:
    BSTR b_ = nullptr;
};

class Variant {
public:
    Variant() { ::VariantInit(&v_); }
    explicit Variant(std::wstring_view s) : Variant() {
        if (s.empty()) return;
        v_.vt = VT_BSTR;
        v_.bstrVal = ::SysAllocStringLen(s.data(), static_cast<UINT>(s.size()));
    }
    explicit Variant(long i) : Variant() { v_.vt = VT_I4; v_.lVal = i; }
    ~Variant() { ::VariantClear(&v_); }
    Variant(const Variant&) = delete;
    Variant& operator=(const Variant&) = delete;
    const VARIANT& get() const { return v_; }

private:
    VARIANT v_;
};

std::wstring fail(std::wstring_view what, HRESULT hr) {
    const auto code = static_cast<std::uint32_t>(hr);
    return std::format(L"{}: {}", what, result_text(code, system_message(code)));
}

template <class F>
std::wstring get_str(F&& getter) {
    Bstr b;
    if (FAILED(getter(b.out()))) return {};
    return b.str();
}

std::int64_t filetime_ms(std::uint64_t ft) {
    return ft ? static_cast<std::int64_t>(ft / 10000) - 11644473600000LL : 0;
}

std::int64_t local_systemtime_ms(const SYSTEMTIME& local) {
    SYSTEMTIME utc{};
    if (!::TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc)) return 0;
    FILETIME ft{};
    if (!::SystemTimeToFileTime(&utc, &ft)) return 0;
    return filetime_ms((std::uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
}

std::int64_t date_ms(DATE d) {
    if (d == 0) return 0;
    SYSTEMTIME st{};
    if (!::VariantTimeToSystemTime(d, &st)) return 0;
    // "Never" comes back as 1899-12-30 from some calls and 1999-11-30 from
    // LastRunTime; no real run predates 2000 on a scheduler that reports either.
    if (st.wYear < 2000) return 0;
    return local_systemtime_ms(st);
}

SYSTEMTIME local_now_plus(std::int64_t ms) {
    FILETIME ft{};
    ::GetSystemTimeAsFileTime(&ft);
    std::uint64_t v = (std::uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    v += static_cast<std::uint64_t>(ms) * 10000;
    ft.dwHighDateTime = static_cast<DWORD>(v >> 32);
    ft.dwLowDateTime = static_cast<DWORD>(v);
    SYSTEMTIME utc{}, local{};
    ::FileTimeToSystemTime(&ft, &utc);
    ::SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local);
    return local;
}

std::expected<ComPtr<ITaskService>, std::wstring> connect() {
    ComPtr<ITaskService> svc;
    HRESULT hr = ::CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&svc));
    if (FAILED(hr)) return std::unexpected(fail(L"task scheduler", hr));
    Variant empty;
    hr = svc->Connect(empty.get(), empty.get(), empty.get(), empty.get());
    if (FAILED(hr)) return std::unexpected(fail(L"connect to task scheduler", hr));
    return svc;
}

std::pair<std::wstring, std::wstring> split_path(std::wstring_view path) {
    auto pos = path.find_last_of(L'\\');
    if (pos == std::wstring_view::npos) return {L"\\", std::wstring(path)};
    std::wstring folder(path.substr(0, pos));
    if (folder.empty()) folder = L"\\";
    return {folder, std::wstring(path.substr(pos + 1))};
}

std::expected<ComPtr<IRegisteredTask>, std::wstring> open_task(ITaskService* svc, std::wstring_view path) {
    auto [folder_path, name] = split_path(path);
    ComPtr<ITaskFolder> folder;
    HRESULT hr = svc->GetFolder(Bstr(folder_path).get(), &folder);
    if (FAILED(hr)) return std::unexpected(fail(L"open folder", hr));
    ComPtr<IRegisteredTask> task;
    hr = folder->GetTask(Bstr(name).get(), &task);
    if (FAILED(hr)) return std::unexpected(fail(L"open task", hr));
    return task;
}

// ---- paths -----------------------------------------------------------------

std::wstring expand(std::wstring_view s) {
    std::wstring in(s);
    DWORD n = ::ExpandEnvironmentStringsW(in.c_str(), nullptr, 0);
    if (!n) return in;
    std::wstring out(n, L'\0');
    n = ::ExpandEnvironmentStringsW(in.c_str(), out.data(), n);
    out.resize(n ? n - 1 : 0);
    return out;
}

std::wstring unquote(std::wstring_view s) {
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t')) s.remove_suffix(1);
    if (s.size() >= 2 && s.front() == L'"') {
        auto end = s.find(L'"', 1);
        return std::wstring(s.substr(1, end == std::wstring_view::npos ? s.size() - 1 : end - 1));
    }
    return std::wstring(s);
}

bool file_exists(const std::wstring& p) {
    const DWORD a = ::GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring search(const std::wstring& name, const wchar_t* ext) {
    std::array<wchar_t, 32768> buf;
    DWORD n = ::SearchPathW(nullptr, name.c_str(), ext, static_cast<DWORD>(buf.size()), buf.data(), nullptr);
    return n && n < buf.size() ? std::wstring(buf.data(), n) : std::wstring{};
}

// Turns what a task wrote into the file Windows will actually load.
std::wstring resolve_binary(std::wstring_view raw, std::wstring_view workdir, const wchar_t* ext) {
    std::wstring p = expand(unquote(raw));
    if (p.empty()) return p;
    const bool has_dir = p.find_first_of(L"\\/") != std::wstring::npos;
    const bool absolute = p.size() > 2 && (p[1] == L':' || (p[0] == L'\\' && p[1] == L'\\'));
    if (!absolute && has_dir && !workdir.empty()) {
        std::wstring w = expand(unquote(workdir));
        if (!w.empty() && w.back() != L'\\') w += L'\\';
        return w + p;
    }
    if (!has_dir) {
        if (!workdir.empty()) {
            std::wstring w = expand(unquote(workdir));
            if (!w.empty() && w.back() != L'\\') w += L'\\';
            if (file_exists(w + p)) return w + p;
        }
        if (auto s = search(p, ext); !s.empty()) return s;
    }
    // "C:\Tools\backup" runs C:\Tools\backup.exe, as CreateProcess would.
    if (ext && !file_exists(p) && file_name(p).find(L'.') == std::wstring_view::npos && file_exists(p + ext))
        return p + ext;
    return p;
}

std::wstring com_server(const std::wstring& clsid) {
    for (const wchar_t* sub : {L"InprocServer32", L"LocalServer32"}) {
        const std::wstring key = L"CLSID\\" + clsid + L"\\" + sub;
        std::array<wchar_t, 2048> buf;
        DWORD size = static_cast<DWORD>(buf.size() * sizeof(wchar_t));
        if (::RegGetValueW(HKEY_CLASSES_ROOT, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, buf.data(), &size)
            == ERROR_SUCCESS) {
            std::wstring v(buf.data());
            if (!v.empty()) return resolve_binary(v, L"", L".dll");
        }
    }
    return {};
}

std::wstring normalize_dir(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c == L'/' ? L'\\' : c));
    while (s.size() > 3 && s.back() == L'\\') s.pop_back();
    return s;
}

const std::vector<std::wstring>& temp_roots() {
    static const std::vector<std::wstring> roots = [] {
        std::vector<std::wstring> r;
        std::array<wchar_t, MAX_PATH + 1> tmp;
        DWORD n = ::GetTempPathW(static_cast<DWORD>(tmp.size()), tmp.data());
        if (n > 0 && n < tmp.size()) {
            std::array<wchar_t, 32768> lng;
            DWORD m = ::GetLongPathNameW(tmp.data(), lng.data(), static_cast<DWORD>(lng.size()));
            r.push_back(normalize_dir(m && m < lng.size() ? std::wstring(lng.data(), m) : std::wstring(tmp.data(), n)));
        }
        r.push_back(normalize_dir(expand(L"%SystemRoot%\\Temp")));
        PWSTR p = nullptr;
        if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_Public, 0, nullptr, &p)) && p) r.push_back(normalize_dir(p));
        ::CoTaskMemFree(p);
        std::erase_if(r, [](const std::wstring& s) { return s.size() <= 3; });
        return r;
    }();
    return roots;
}

// Any user profile counts, not only the elevated admin's: a task can run a file
// out of another account's AppData. Returns the root that matched.
std::optional<std::wstring> writable_root_of(std::wstring_view path) {
    std::wstring p = normalize_dir(std::wstring(path));
    auto under = [&](const std::wstring& root) {
        return p.size() > root.size() && p.compare(0, root.size(), root) == 0 && p[root.size()] == L'\\';
    };
    for (const auto& r : temp_roots())
        if (under(r)) return r;
    static const std::wstring users = normalize_dir(expand(L"%SystemDrive%\\Users"));
    if (under(users)) {
        auto next = p.find(L'\\', users.size() + 1);
        return next == std::wstring::npos ? p : p.substr(0, next);
    }
    return std::nullopt;
}

bool is_system_account(std::wstring_view user) {
    const std::wstring u = lower(user);
    return u == L"s-1-5-18" || u == L"system" || u == L"nt authority\\system" || u == L"localsystem";
}

// ---- reading a task ----------------------------------------------------------

std::wstring logon_name(TASK_LOGON_TYPE t) {
    switch (t) {
    case TASK_LOGON_NONE: return L"none";
    case TASK_LOGON_PASSWORD: return L"password";
    case TASK_LOGON_S4U: return L"s4u (no password stored)";
    case TASK_LOGON_INTERACTIVE_TOKEN: return L"interactive";
    case TASK_LOGON_GROUP: return L"group";
    case TASK_LOGON_SERVICE_ACCOUNT: return L"service account";
    case TASK_LOGON_INTERACTIVE_TOKEN_OR_PASSWORD: return L"interactive or password";
    }
    return L"unknown";
}

std::wstring state_name(TASK_STATE s) {
    switch (s) {
    case TASK_STATE_DISABLED: return L"disabled";
    case TASK_STATE_QUEUED: return L"queued";
    case TASK_STATE_READY: return L"ready";
    case TASK_STATE_RUNNING: return L"running";
    default: return L"unknown";
    }
}

TaskTriggerInfo read_trigger(ITrigger* t) {
    TaskTriggerInfo out;
    auto& s = out.spec;
    TASK_TRIGGER_TYPE2 type = TASK_TRIGGER_CUSTOM_TRIGGER_01;
    t->get_Type(&type);
    VARIANT_BOOL en = VARIANT_TRUE;
    t->get_Enabled(&en);
    s.enabled = en != VARIANT_FALSE;
    s.start = get_str([&](BSTR* b) { return t->get_StartBoundary(b); });
    ComPtr<IRepetitionPattern> rep;
    if (SUCCEEDED(t->get_Repetition(&rep)) && rep) {
        s.repetition = get_str([&](BSTR* b) { return rep->get_Interval(b); });
        s.repetition_span = get_str([&](BSTR* b) { return rep->get_Duration(b); });
    }
    switch (type) {
    case TASK_TRIGGER_EVENT: {
        s.kind = TriggerKind::Event;
        ComPtr<IEventTrigger> e;
        if (SUCCEEDED(t->QueryInterface(IID_PPV_ARGS(&e)))) s.delay = get_str([&](BSTR* b) { return e->get_Delay(b); });
        break;
    }
    case TASK_TRIGGER_TIME: s.kind = TriggerKind::Time; break;
    case TASK_TRIGGER_DAILY: {
        s.kind = TriggerKind::Daily;
        ComPtr<IDailyTrigger> d;
        if (SUCCEEDED(t->QueryInterface(IID_PPV_ARGS(&d)))) { short v = 1; d->get_DaysInterval(&v); s.days_interval = v; }
        break;
    }
    case TASK_TRIGGER_WEEKLY: {
        s.kind = TriggerKind::Weekly;
        ComPtr<IWeeklyTrigger> w;
        if (SUCCEEDED(t->QueryInterface(IID_PPV_ARGS(&w)))) {
            short v = 1, days = 0;
            w->get_WeeksInterval(&v);
            w->get_DaysOfWeek(&days);
            s.weeks_interval = v;
            s.days_of_week = static_cast<std::uint16_t>(days);
        }
        break;
    }
    case TASK_TRIGGER_MONTHLY: s.kind = TriggerKind::Monthly; break;
    case TASK_TRIGGER_MONTHLYDOW: s.kind = TriggerKind::MonthlyDow; break;
    case TASK_TRIGGER_IDLE: s.kind = TriggerKind::Idle; break;
    case TASK_TRIGGER_REGISTRATION: {
        s.kind = TriggerKind::Registration;
        ComPtr<IRegistrationTrigger> r;
        if (SUCCEEDED(t->QueryInterface(IID_PPV_ARGS(&r)))) s.delay = get_str([&](BSTR* b) { return r->get_Delay(b); });
        break;
    }
    case TASK_TRIGGER_BOOT: {
        s.kind = TriggerKind::Boot;
        ComPtr<IBootTrigger> b2;
        if (SUCCEEDED(t->QueryInterface(IID_PPV_ARGS(&b2)))) s.delay = get_str([&](BSTR* b) { return b2->get_Delay(b); });
        break;
    }
    case TASK_TRIGGER_LOGON: {
        s.kind = TriggerKind::Logon;
        ComPtr<ILogonTrigger> l;
        if (SUCCEEDED(t->QueryInterface(IID_PPV_ARGS(&l)))) {
            s.delay = get_str([&](BSTR* b) { return l->get_Delay(b); });
            s.user = get_str([&](BSTR* b) { return l->get_UserId(b); });
        }
        break;
    }
    case TASK_TRIGGER_SESSION_STATE_CHANGE: {
        s.kind = TriggerKind::Session;
        ComPtr<ISessionStateChangeTrigger> ss;
        if (SUCCEEDED(t->QueryInterface(IID_PPV_ARGS(&ss)))) {
            TASK_SESSION_STATE_CHANGE_TYPE c{};
            ss->get_StateChange(&c);
            s.session_change = static_cast<int>(c);
            s.delay = get_str([&](BSTR* b) { return ss->get_Delay(b); });
        }
        break;
    }
    default: s.kind = TriggerKind::Custom; break;
    }
    out.text = describe_trigger(s);
    out.lane = std::wstring(trigger_lane(s.kind));
    return out;
}

TaskActionInfo read_action(IAction* a) {
    TaskActionInfo out;
    TASK_ACTION_TYPE type = TASK_ACTION_EXEC;
    a->get_Type(&type);
    switch (type) {
    case TASK_ACTION_EXEC: {
        out.type = L"exec";
        ComPtr<IExecAction> e;
        if (SUCCEEDED(a->QueryInterface(IID_PPV_ARGS(&e)))) {
            out.raw_path = get_str([&](BSTR* b) { return e->get_Path(b); });
            out.args = get_str([&](BSTR* b) { return e->get_Arguments(b); });
            out.workdir = get_str([&](BSTR* b) { return e->get_WorkingDirectory(b); });
            out.resolved = resolve_binary(out.raw_path, out.workdir, L".exe");
        }
        break;
    }
    case TASK_ACTION_COM_HANDLER: {
        out.type = L"com";
        ComPtr<IComHandlerAction> c;
        if (SUCCEEDED(a->QueryInterface(IID_PPV_ARGS(&c)))) {
            out.clsid = get_str([&](BSTR* b) { return c->get_ClassId(b); });
            out.com_data = get_str([&](BSTR* b) { return c->get_Data(b); });
            out.resolved = com_server(out.clsid);
        }
        break;
    }
    case TASK_ACTION_SEND_EMAIL: out.type = L"email"; break;
    case TASK_ACTION_SHOW_MESSAGE: out.type = L"message"; break;
    }
    out.exists = !out.resolved.empty() && file_exists(out.resolved);
    return out;
}

void compute_findings(TaskInfo& t) {
    TaskFacts f;
    f.path = t.path;
    f.author = t.author;
    f.hidden = t.hidden;
    f.system_principal = t.system;
    for (const auto& a : t.actions) {
        if (a.type != L"exec" && a.type != L"com") continue;
        ActionFacts af;
        af.com = a.type == L"com";
        af.path = a.resolved.empty() ? a.raw_path : a.resolved;
        // A COM class that does not resolve is common for leftovers, but the
        // missing check below needs a path to name.
        if (af.com && a.resolved.empty()) af.path = a.clsid.empty() ? L"" : L"clsid " + a.clsid;
        af.args = a.args;
        af.exists = a.exists;
        if (auto root = writable_root_of(af.path)) { af.user_writable = true; af.writable_root = *root; }
        af.signature = a.signature;
        f.actions.push_back(std::move(af));
    }
    t.findings = persistence_findings(f);
}

TaskInfo read_task(IRegisteredTask* rt) {
    TaskInfo t;
    t.path = get_str([&](BSTR* b) { return rt->get_Path(b); });
    t.name = get_str([&](BSTR* b) { return rt->get_Name(b); });
    t.folder = split_path(t.path).first;
    VARIANT_BOOL en = VARIANT_FALSE;
    rt->get_Enabled(&en);
    t.enabled = en != VARIANT_FALSE;
    TASK_STATE st = TASK_STATE_UNKNOWN;
    rt->get_State(&st);
    t.state = state_name(st);
    DATE d = 0;
    if (SUCCEEDED(rt->get_LastRunTime(&d))) t.last_run_ms = date_ms(d);
    d = 0;
    if (SUCCEEDED(rt->get_NextRunTime(&d))) t.next_run_ms = date_ms(d);
    LONG res = 0;
    rt->get_LastTaskResult(&res);
    t.last_result = static_cast<std::uint32_t>(res);
    t.last_result_text = result_text(t.last_result, system_message(t.last_result));
    LONG missed = 0;
    rt->get_NumberOfMissedRuns(&missed);
    t.missed_runs = static_cast<std::uint32_t>(missed);

    ComPtr<ITaskDefinition> def;
    if (FAILED(rt->get_Definition(&def)) || !def) {
        compute_findings(t);
        return t;
    }
    if (ComPtr<IRegistrationInfo> ri; SUCCEEDED(def->get_RegistrationInfo(&ri)) && ri) {
        t.author = get_str([&](BSTR* b) { return ri->get_Author(b); });
        t.description = get_str([&](BSTR* b) { return ri->get_Description(b); });
        t.source = get_str([&](BSTR* b) { return ri->get_Source(b); });
        t.registered = get_str([&](BSTR* b) { return ri->get_Date(b); });
    }
    if (ComPtr<ITaskSettings> s; SUCCEEDED(def->get_Settings(&s)) && s) {
        VARIANT_BOOL v = VARIANT_FALSE;
        if (SUCCEEDED(s->get_Hidden(&v))) t.hidden = v != VARIANT_FALSE;
        v = VARIANT_TRUE;
        if (SUCCEEDED(s->get_AllowDemandStart(&v))) t.allow_demand_start = v != VARIANT_FALSE;
        v = VARIANT_FALSE;
        if (SUCCEEDED(s->get_StartWhenAvailable(&v))) t.start_when_available = v != VARIANT_FALSE;
        v = VARIANT_FALSE;
        if (SUCCEEDED(s->get_DisallowStartIfOnBatteries(&v))) t.no_start_on_batteries = v != VARIANT_FALSE;
        v = VARIANT_FALSE;
        if (SUCCEEDED(s->get_WakeToRun(&v))) t.wake_to_run = v != VARIANT_FALSE;
        v = VARIANT_FALSE;
        if (SUCCEEDED(s->get_RunOnlyIfIdle(&v))) t.run_only_if_idle = v != VARIANT_FALSE;
        t.time_limit = get_str([&](BSTR* b) { return s->get_ExecutionTimeLimit(b); });
        TASK_INSTANCES_POLICY p = TASK_INSTANCES_IGNORE_NEW;
        if (SUCCEEDED(s->get_MultipleInstances(&p))) {
            static constexpr const wchar_t* names[] = {L"parallel", L"queue", L"ignore new", L"stop existing"};
            t.multiple_instances = static_cast<unsigned>(p) < 4 ? names[p] : L"";
        }
    }
    if (ComPtr<IPrincipal> p; SUCCEEDED(def->get_Principal(&p)) && p) {
        t.user = get_str([&](BSTR* b) { return p->get_UserId(b); });
        if (t.user.empty()) t.user = get_str([&](BSTR* b) { return p->get_GroupId(b); });
        TASK_LOGON_TYPE lt = TASK_LOGON_NONE;
        if (SUCCEEDED(p->get_LogonType(&lt))) t.logon_type = logon_name(lt);
        TASK_RUNLEVEL_TYPE rl = TASK_RUNLEVEL_LUA;
        if (SUCCEEDED(p->get_RunLevel(&rl))) t.highest = rl == TASK_RUNLEVEL_HIGHEST;
        t.system = is_system_account(t.user);
    }
    if (ComPtr<IActionCollection> ac; SUCCEEDED(def->get_Actions(&ac)) && ac) {
        LONG n = 0;
        ac->get_Count(&n);
        for (LONG i = 1; i <= n; ++i)
            if (ComPtr<IAction> a; SUCCEEDED(ac->get_Item(i, &a)) && a) t.actions.push_back(read_action(a.Get()));
    }
    if (ComPtr<ITriggerCollection> tc; SUCCEEDED(def->get_Triggers(&tc)) && tc) {
        LONG n = 0;
        tc->get_Count(&n);
        for (LONG i = 1; i <= n; ++i)
            if (ComPtr<ITrigger> tr; SUCCEEDED(tc->get_Item(i, &tr)) && tr) t.triggers.push_back(read_trigger(tr.Get()));
    }
    t.builtin = is_builtin(t.path, t.author);

    if (t.enabled) {
        SYSTEMTIME from = local_now_plus(0), to = local_now_plus(7LL * 86400 * 1000);
        DWORD count = 1000;
        SYSTEMTIME* times = nullptr;
        if (SUCCEEDED(rt->GetRunTimes(&from, &to, &count, &times)) && times) {
            for (DWORD i = 0; i < count; ++i)
                if (auto ms = local_systemtime_ms(times[i])) t.run_times.push_back(ms);
            ::CoTaskMemFree(times);
        }
    }
    compute_findings(t);
    return t;
}

void walk(ITaskFolder* folder, std::vector<TaskInfo>& out) {
    if (ComPtr<IRegisteredTaskCollection> tasks; SUCCEEDED(folder->GetTasks(TASK_ENUM_HIDDEN, &tasks)) && tasks) {
        LONG n = 0;
        tasks->get_Count(&n);
        for (LONG i = 1; i <= n; ++i) {
            Variant idx(static_cast<long>(i));
            if (ComPtr<IRegisteredTask> rt; SUCCEEDED(tasks->get_Item(idx.get(), &rt)) && rt)
                out.push_back(read_task(rt.Get()));
        }
    }
    if (ComPtr<ITaskFolderCollection> subs; SUCCEEDED(folder->GetFolders(0, &subs)) && subs) {
        LONG n = 0;
        subs->get_Count(&n);
        for (LONG i = 1; i <= n; ++i) {
            Variant idx(static_cast<long>(i));
            if (ComPtr<ITaskFolder> sub; SUCCEEDED(subs->get_Item(idx.get(), &sub)) && sub) walk(sub.Get(), out);
        }
    }
}

// ---- writing a task ----------------------------------------------------------

std::wstring current_user() {
    std::array<wchar_t, 257> name{};
    DWORD n = static_cast<DWORD>(name.size());
    if (!::GetUserNameW(name.data(), &n)) return {};
    std::wstring dom = expand(L"%USERDOMAIN%");
    if (dom.empty() || dom.front() == L'%') return std::wstring(name.data());
    return dom + L"\\" + name.data();
}

// Re-registers a definition under the principal it already names, so editing a
// trigger does not quietly change who the task runs as.
std::expected<void, std::wstring> register_def(ITaskService* svc, std::wstring_view path, ITaskDefinition* def,
                                               TASK_CREATION flags) {
    auto [folder_path, name] = split_path(path);
    ComPtr<ITaskFolder> folder;
    HRESULT hr = svc->GetFolder(Bstr(folder_path).get(), &folder);
    if (FAILED(hr)) {
        ComPtr<ITaskFolder> root;
        hr = svc->GetFolder(Bstr(L"\\").get(), &root);
        if (FAILED(hr)) return std::unexpected(fail(L"open root folder", hr));
        Variant none;
        hr = root->CreateFolder(Bstr(folder_path).get(), none.get(), &folder);
        if (FAILED(hr)) return std::unexpected(fail(L"create folder", hr));
    }
    std::wstring user;
    TASK_LOGON_TYPE logon = TASK_LOGON_INTERACTIVE_TOKEN;
    if (ComPtr<IPrincipal> p; SUCCEEDED(def->get_Principal(&p)) && p) {
        user = get_str([&](BSTR* b) { return p->get_UserId(b); });
        p->get_LogonType(&logon);
        if (user.empty()) {
            user = get_str([&](BSTR* b) { return p->get_GroupId(b); });
            if (!user.empty()) logon = TASK_LOGON_GROUP;
        }
    }
    if (logon == TASK_LOGON_PASSWORD || logon == TASK_LOGON_INTERACTIVE_TOKEN_OR_PASSWORD)
        return std::unexpected(std::wstring(L"this task stores a password; it cannot be re-registered without it"));
    if (logon == TASK_LOGON_NONE) logon = user.empty() ? TASK_LOGON_INTERACTIVE_TOKEN : TASK_LOGON_S4U;
    Variant vuser(user), none;
    ComPtr<IRegisteredTask> out;
    hr = folder->RegisterTaskDefinition(Bstr(name).get(), def, flags, vuser.get(), none.get(), logon, none.get(), &out);
    if (FAILED(hr)) return std::unexpected(fail(L"register task", hr));
    return {};
}

std::expected<void, std::wstring> apply_trigger(ITaskDefinition* def, const TriggerEdit& e) {
    ComPtr<ITriggerCollection> tc;
    HRESULT hr = def->get_Triggers(&tc);
    if (FAILED(hr)) return std::unexpected(fail(L"triggers", hr));
    tc->Clear();
    TASK_TRIGGER_TYPE2 type;
    switch (e.kind) {
    case TriggerKind::Time: type = TASK_TRIGGER_TIME; break;
    case TriggerKind::Daily: type = TASK_TRIGGER_DAILY; break;
    case TriggerKind::Weekly: type = TASK_TRIGGER_WEEKLY; break;
    case TriggerKind::Boot: type = TASK_TRIGGER_BOOT; break;
    case TriggerKind::Logon: type = TASK_TRIGGER_LOGON; break;
    default: return std::unexpected(std::wstring(L"unsupported trigger type"));
    }
    ComPtr<ITrigger> t;
    hr = tc->Create(type, &t);
    if (FAILED(hr)) return std::unexpected(fail(L"create trigger", hr));
    const bool timed = type == TASK_TRIGGER_TIME || type == TASK_TRIGGER_DAILY || type == TASK_TRIGGER_WEEKLY;
    if (timed) {
        if (e.start.size() < 16) return std::unexpected(std::wstring(L"a start date and time is required"));
        hr = t->put_StartBoundary(Bstr(e.start).get());
        if (FAILED(hr)) return std::unexpected(fail(L"start time", hr));
    }
    if (type == TASK_TRIGGER_DAILY) {
        ComPtr<IDailyTrigger> d;
        if (SUCCEEDED(t.As(&d))) d->put_DaysInterval(static_cast<short>(std::max(1, e.interval)));
    } else if (type == TASK_TRIGGER_WEEKLY) {
        ComPtr<IWeeklyTrigger> w;
        if (SUCCEEDED(t.As(&w))) {
            w->put_WeeksInterval(static_cast<short>(std::max(1, e.interval)));
            w->put_DaysOfWeek(static_cast<short>(e.days_of_week ? e.days_of_week & 0x7F : 1));
        }
    }
    t->put_Enabled(VARIANT_TRUE);
    return {};
}

// ---- event log helpers ---------------------------------------------------------

struct EvtHandle {
    EVT_HANDLE h = nullptr;
    EvtHandle() = default;
    explicit EvtHandle(EVT_HANDLE x) : h(x) {}
    ~EvtHandle() { if (h) ::EvtClose(h); }
    EvtHandle(const EvtHandle&) = delete;
    EvtHandle& operator=(const EvtHandle&) = delete;
};

std::optional<std::uint64_t> evt_uint(const EVT_VARIANT& v) {
    switch (v.Type) {
    case EvtVarTypeByte: return v.ByteVal;
    case EvtVarTypeSByte: return static_cast<std::uint64_t>(static_cast<std::int64_t>(v.SByteVal));
    case EvtVarTypeUInt16: return v.UInt16Val;
    case EvtVarTypeInt16: return static_cast<std::uint64_t>(static_cast<std::int64_t>(v.Int16Val));
    case EvtVarTypeUInt32: case EvtVarTypeHexInt32: return v.UInt32Val;
    case EvtVarTypeInt32: return static_cast<std::uint32_t>(v.Int32Val);
    case EvtVarTypeUInt64: case EvtVarTypeHexInt64: return v.UInt64Val;
    case EvtVarTypeInt64: return static_cast<std::uint64_t>(v.Int64Val);
    case EvtVarTypeString:
        if (v.StringVal && *v.StringVal) return std::wcstoull(v.StringVal, nullptr, 0);
        return std::nullopt;
    default: return std::nullopt;
    }
}

std::wstring evt_string(const EVT_VARIANT& v) {
    if (v.Type == EvtVarTypeString && v.StringVal) return v.StringVal;
    if (v.Type == EvtVarTypeGuid && v.GuidVal) {
        std::array<wchar_t, 64> buf{};
        int n = ::StringFromGUID2(*v.GuidVal, buf.data(), static_cast<int>(buf.size()));
        return n > 1 ? std::wstring(buf.data(), n - 1) : std::wstring{};
    }
    return {};
}

// Signature checks persist across refreshes, keyed by path and write time so a
// replaced binary is checked again.
std::mutex g_trust_mutex;
std::map<std::wstring, TrustInfo> g_trust;

TrustInfo cached_verify(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    std::wstring key = path;
    if (::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa))
        key += std::format(L"|{}", (std::uint64_t(fa.ftLastWriteTime.dwHighDateTime) << 32) | fa.ftLastWriteTime.dwLowDateTime);
    {
        std::lock_guard lk(g_trust_mutex);
        if (auto it = g_trust.find(key); it != g_trust.end()) return it->second;
    }
    TrustInfo info = verify(path);
    std::lock_guard lk(g_trust_mutex);
    g_trust[key] = info;
    return info;
}

} // namespace

// ---- public ------------------------------------------------------------------

std::wstring system_message(std::uint32_t code) {
    wchar_t* buf = nullptr;
    DWORD n = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                               nullptr, code, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    if (!n && (code & 0xC0000000u) == 0xC0000000u) {
        if (HMODULE nt = ::GetModuleHandleW(L"ntdll.dll"))
            n = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_IGNORE_INSERTS,
                                 nt, code, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    }
    std::wstring s = n && buf ? std::wstring(buf, n) : std::wstring{};
    ::LocalFree(buf);
    return s;
}

std::expected<std::vector<TaskInfo>, std::wstring> enumerate_tasks() {
    ComScope com;
    auto svc = connect();
    if (!svc) return std::unexpected(svc.error());
    ComPtr<ITaskFolder> root;
    HRESULT hr = (*svc)->GetFolder(Bstr(L"\\").get(), &root);
    if (FAILED(hr)) return std::unexpected(fail(L"open root folder", hr));
    std::vector<TaskInfo> out;
    walk(root.Get(), out);
    return out;
}

void apply_task_trust(std::vector<TaskInfo>& list) {
    for (auto& t : list) {
        for (auto& a : t.actions) {
            if (!a.exists || a.resolved.empty()) continue;
            // In-box COM handlers are a hundred-odd system DLLs; checking each
            // against the catalogs costs seconds and says nothing new.
            if (a.type == L"com" && t.builtin) continue;
            if (a.type != L"exec" && a.type != L"com") continue;
            const TrustInfo ti = cached_verify(a.resolved);
            switch (ti.state) {
            case TrustState::Signed: a.signature = Signature::Signed; break;
            case TrustState::Unsigned: a.signature = Signature::Unsigned; break;
            case TrustState::Invalid: a.signature = Signature::Invalid; break;
            case TrustState::Unknown: a.signature = Signature::Unknown; break;
            }
            a.signer = ti.signer;
        }
        compute_findings(t);
    }
}

std::expected<void, std::wstring> run_task(std::wstring_view path) {
    ComScope com;
    auto svc = connect();
    if (!svc) return std::unexpected(svc.error());
    auto t = open_task(svc->Get(), path);
    if (!t) return std::unexpected(t.error());
    Variant none;
    ComPtr<IRunningTask> running;
    HRESULT hr = (*t)->Run(none.get(), &running);
    if (FAILED(hr)) return std::unexpected(fail(L"run", hr));
    return {};
}

std::expected<void, std::wstring> stop_task(std::wstring_view path) {
    ComScope com;
    auto svc = connect();
    if (!svc) return std::unexpected(svc.error());
    auto t = open_task(svc->Get(), path);
    if (!t) return std::unexpected(t.error());
    HRESULT hr = (*t)->Stop(0);
    if (FAILED(hr)) return std::unexpected(fail(L"end", hr));
    return {};
}

std::expected<void, std::wstring> set_task_enabled(std::wstring_view path, bool enabled) {
    ComScope com;
    auto svc = connect();
    if (!svc) return std::unexpected(svc.error());
    auto t = open_task(svc->Get(), path);
    if (!t) return std::unexpected(t.error());
    HRESULT hr = (*t)->put_Enabled(enabled ? VARIANT_TRUE : VARIANT_FALSE);
    if (FAILED(hr)) return std::unexpected(fail(enabled ? L"enable" : L"disable", hr));
    return {};
}

std::expected<void, std::wstring> delete_task(std::wstring_view path) {
    ComScope com;
    auto svc = connect();
    if (!svc) return std::unexpected(svc.error());
    auto [folder_path, name] = split_path(path);
    ComPtr<ITaskFolder> folder;
    HRESULT hr = (*svc)->GetFolder(Bstr(folder_path).get(), &folder);
    if (FAILED(hr)) return std::unexpected(fail(L"open folder", hr));
    hr = folder->DeleteTask(Bstr(name).get(), 0);
    if (FAILED(hr)) return std::unexpected(fail(L"delete", hr));
    return {};
}

std::expected<std::wstring, std::wstring> task_xml(std::wstring_view path) {
    ComScope com;
    auto svc = connect();
    if (!svc) return std::unexpected(svc.error());
    auto t = open_task(svc->Get(), path);
    if (!t) return std::unexpected(t.error());
    Bstr xml;
    HRESULT hr = (*t)->get_Xml(xml.out());
    if (FAILED(hr)) return std::unexpected(fail(L"export", hr));
    return xml.str();
}

std::expected<void, std::wstring> import_task_xml(std::wstring_view name, std::wstring_view xml) {
    ComScope com;
    auto svc = connect();
    if (!svc) return std::unexpected(svc.error());
    ComPtr<ITaskDefinition> def;
    HRESULT hr = (*svc)->NewTask(0, &def);
    if (FAILED(hr)) return std::unexpected(fail(L"new task", hr));
    hr = def->put_XmlText(Bstr(xml).get());
    if (FAILED(hr)) return std::unexpected(fail(L"read task xml", hr));
    std::wstring path(name);
    if (path.empty() || path.front() != L'\\') path.insert(path.begin(), L'\\');
    return register_def(svc->Get(), path, def.Get(), TASK_CREATE_OR_UPDATE);
}

std::expected<void, std::wstring> set_task_trigger(std::wstring_view path, const TriggerEdit& e) {
    ComScope com;
    auto svc = connect();
    if (!svc) return std::unexpected(svc.error());
    auto t = open_task(svc->Get(), path);
    if (!t) return std::unexpected(t.error());
    ComPtr<ITaskDefinition> def;
    HRESULT hr = (*t)->get_Definition(&def);
    if (FAILED(hr)) return std::unexpected(fail(L"read task", hr));
    if (auto r = apply_trigger(def.Get(), e); !r) return r;
    return register_def(svc->Get(), path, def.Get(), TASK_UPDATE);
}

std::expected<void, std::wstring> create_task(const NewTask& n) {
    if (n.name.empty()) return std::unexpected(std::wstring(L"a task name is required"));
    if (n.exe.empty()) return std::unexpected(std::wstring(L"a program is required"));
    ComScope com;
    auto svc = connect();
    if (!svc) return std::unexpected(svc.error());
    ComPtr<ITaskDefinition> def;
    HRESULT hr = (*svc)->NewTask(0, &def);
    if (FAILED(hr)) return std::unexpected(fail(L"new task", hr));
    const std::wstring me = current_user();
    if (ComPtr<IRegistrationInfo> ri; SUCCEEDED(def->get_RegistrationInfo(&ri)) && ri)
        ri->put_Author(Bstr(me).get());
    if (ComPtr<IPrincipal> p; SUCCEEDED(def->get_Principal(&p)) && p) {
        if (n.as_system) {
            p->put_UserId(Bstr(L"S-1-5-18").get());
            p->put_LogonType(TASK_LOGON_SERVICE_ACCOUNT);
        } else {
            p->put_UserId(Bstr(me).get());
            p->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN);
        }
        p->put_RunLevel(n.highest ? TASK_RUNLEVEL_HIGHEST : TASK_RUNLEVEL_LUA);
    }
    if (ComPtr<ITaskSettings> s; SUCCEEDED(def->get_Settings(&s)) && s) {
        s->put_StartWhenAvailable(VARIANT_TRUE);
        s->put_DisallowStartIfOnBatteries(VARIANT_FALSE);
        s->put_StopIfGoingOnBatteries(VARIANT_FALSE);
    }
    ComPtr<IActionCollection> ac;
    hr = def->get_Actions(&ac);
    if (FAILED(hr)) return std::unexpected(fail(L"actions", hr));
    ComPtr<IAction> a;
    hr = ac->Create(TASK_ACTION_EXEC, &a);
    if (FAILED(hr)) return std::unexpected(fail(L"create action", hr));
    ComPtr<IExecAction> ea;
    hr = a.As(&ea);
    if (FAILED(hr)) return std::unexpected(fail(L"create action", hr));
    ea->put_Path(Bstr(n.exe).get());
    if (!n.args.empty()) ea->put_Arguments(Bstr(n.args).get());
    if (auto r = apply_trigger(def.Get(), n.trigger); !r) return r;
    std::wstring path = n.name;
    if (path.front() != L'\\') path.insert(path.begin(), L'\\');
    return register_def(svc->Get(), path, def.Get(), TASK_CREATE);
}

std::expected<bool, std::wstring> ensure_task_history_enabled() {
    const std::wstring channel(kTaskChannel);
    EvtHandle cfg(::EvtOpenChannelConfig(nullptr, channel.c_str(), 0));
    if (!cfg.h) return std::unexpected(L"open history channel: " + system_message(::GetLastError()));
    EVT_VARIANT v{};
    DWORD used = 0;
    if (!::EvtGetChannelConfigProperty(cfg.h, EvtChannelConfigEnabled, 0, sizeof v, &v, &used))
        return std::unexpected(L"read history channel: " + system_message(::GetLastError()));
    if (v.Type == EvtVarTypeBoolean && v.BooleanVal) return false;
    EVT_VARIANT on{};
    on.Type = EvtVarTypeBoolean;
    on.BooleanVal = TRUE;
    if (!::EvtSetChannelConfigProperty(cfg.h, EvtChannelConfigEnabled, 0, &on))
        return std::unexpected(L"enable history channel: " + system_message(::GetLastError()));
    if (!::EvtSaveChannelConfig(cfg.h, 0))
        return std::unexpected(L"save history channel: " + system_message(::GetLastError()));
    return true;
}

std::expected<std::vector<HistEvent>, std::wstring> read_task_history(int days) {
    const std::wstring channel(kTaskChannel);
    const std::wstring query = std::format(L"*[System[TimeCreated[timediff(@SystemTime) <= {}]]]",
                                           static_cast<long long>(days) * 86400LL * 1000LL);
    EvtHandle q(::EvtQuery(nullptr, channel.c_str(), query.c_str(), EvtQueryChannelPath | EvtQueryForwardDirection));
    if (!q.h) return std::unexpected(L"read task history: " + system_message(::GetLastError()));

    static constexpr LPCWSTR paths[] = {
        L"Event/System/EventID",
        L"Event/System/TimeCreated/@SystemTime",
        L"Event/EventData/Data[@Name='TaskName']",
        L"Event/EventData/Data[@Name='InstanceId']",
        L"Event/EventData/Data[@Name='TaskInstanceId']",
        L"Event/EventData/Data[@Name='ResultCode']",
        L"Event/EventData/Data[@Name='ProcessID']",
        L"Event/EventData/Data[@Name='ActionName']",
    };
    EvtHandle ctx(::EvtCreateRenderContext(static_cast<DWORD>(std::size(paths)), const_cast<LPCWSTR*>(paths),
                                           EvtRenderContextValues));
    if (!ctx.h) return std::unexpected(L"render context: " + system_message(::GetLastError()));

    std::vector<HistEvent> out;
    std::vector<unsigned char> buf(8192);
    std::array<EVT_HANDLE, 128> batch{};
    for (;;) {
        DWORD got = 0;
        if (!::EvtNext(q.h, static_cast<DWORD>(batch.size()), batch.data(), INFINITE, 0, &got)) break;
        for (DWORD i = 0; i < got; ++i) {
            EvtHandle ev(batch[i]);
            DWORD used = 0, count = 0;
            if (!::EvtRender(ctx.h, ev.h, EvtRenderEventValues, static_cast<DWORD>(buf.size()), buf.data(), &used, &count)) {
                if (::GetLastError() != ERROR_INSUFFICIENT_BUFFER) continue;
                buf.resize(used);
                if (!::EvtRender(ctx.h, ev.h, EvtRenderEventValues, static_cast<DWORD>(buf.size()), buf.data(), &used, &count))
                    continue;
            }
            const auto* v = reinterpret_cast<const EVT_VARIANT*>(buf.data());
            HistEvent e;
            e.id = static_cast<std::uint32_t>(evt_uint(v[0]).value_or(0));
            if (v[1].Type == EvtVarTypeFileTime) e.t_ms = filetime_ms(v[1].FileTimeVal);
            e.task = evt_string(v[2]);
            e.instance = evt_string(v[3]);
            if (e.instance.empty()) e.instance = evt_string(v[4]);
            if (auto r = evt_uint(v[5])) e.result = static_cast<std::uint32_t>(*r);
            e.pid = static_cast<std::uint32_t>(evt_uint(v[6]).value_or(0));
            e.action = evt_string(v[7]);
            out.push_back(std::move(e));
        }
    }
    return out;
}

} // namespace ring0
