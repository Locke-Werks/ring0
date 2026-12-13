// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/event_parse.hpp"

#include <cstdio>
#include <string>
#include <vector>

using namespace ring0::evt;

static int failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                            \
        }                                                                          \
    } while (0)

namespace {

constexpr std::int64_t T0 = 1765000000000;   // arbitrary epoch ms
constexpr std::int64_t S = 1000;
constexpr std::int64_t M = 60 * S;

Record ev(std::int64_t t, std::wstring_view provider, std::uint16_t id, std::uint8_t level = 4,
          std::vector<Field> data = {}, std::wstring message = {})
{
    Record r;
    r.t_ms = t;
    r.provider = provider;
    r.channel = L"System";
    r.id = id;
    r.level = level;
    r.tag = classify(provider, id);
    r.data = std::move(data);
    r.message = std::move(message);
    r.fold = storm_key(provider, id, r.message);
    return r;
}

void test_normalize()
{
    const auto a = normalize_message(L"The application-specific permission settings do not grant Local Activation permission for "
                                     L"the COM Server application with CLSID {2593F8B9-4EAF-457C-B68A-50F6B8EA6B54} to user "
                                     L"NT AUTHORITY\\SYSTEM SID (S-1-5-18) from address LocalHost (Using LRPC) running in the "
                                     L"application container Unavailable SID (Unavailable).");
    const auto b = normalize_message(L"The application-specific permission settings do not grant Local Activation permission for "
                                     L"the COM Server application with CLSID {C2F03A33-21F5-47FA-B4BB-156362A2F239} to user "
                                     L"NT AUTHORITY\\SYSTEM SID (S-1-5-19) from address LocalHost (Using LRPC) running in the "
                                     L"application container Unavailable SID (Unavailable).");
    CHECK(a == b);
    CHECK(a.find(L"{guid}") != std::wstring::npos);

    CHECK(normalize_message(L"Error 0x80070005 at 12:34:56") == L"error 0x# at #:#:#");
    CHECK(normalize_message(L"opened C:\\Program Files\\Foo\\bar.exe ok") == L"opened <path> ok");
    CHECK(normalize_message(L"opened C:\\Users\\a\\x.dll ok") == normalize_message(L"opened D:\\other\\y.dll ok"));
    CHECK(normalize_message(L"\\Device\\HarddiskVolume3\\x.sys failed") == L"<path> failed");
    CHECK(normalize_message(L"  many    spaces\r\nhere ") == L"many spaces here");
    CHECK(normalize_message(L"address 7ff6a1b2c3d4 faulted") == L"address # faulted");
    // Bare GUIDs without braces (Hyper-V VmSwitch) fold too.
    const auto g1 = normalize_message(L"Ndk Oid 0xFC040202 for external NIC  (Friendly Name: ) on behalf of virtual NIC "
                                      L"C08CB7B8-9B3C-4F2A-8D1E-0123456789AB (Friendly Name: ), status = 0x0");
    const auto g2 = normalize_message(L"Ndk Oid 0xFC040202 for external NIC  (Friendly Name: ) on behalf of virtual NIC "
                                      L"790E58B4-7939-4434-9358-89AE7DDBE87F (Friendly Name: ), status = 0x0");
    CHECK(g1 == g2);
    CHECK(normalize_message(L"nic c08cb7b8-9b3c-4f2a-8d1e-0123456789ab--1") == normalize_message(L"nic 790E58B4-7939-4434-9358-89AE7DDBE87F--2"));
    // Words that happen to be hex letters are left alone.
    CHECK(normalize_message(L"added a bead") == L"added a bead");
}

void test_storm_keys()
{
    const auto k1 = storm_key(L"Microsoft-Windows-DistributedCOM", 10016, L"CLSID {2593F8B9-4EAF-457C-B68A-50F6B8EA6B54} pid 1234");
    const auto k2 = storm_key(L"microsoft-windows-distributedcom", 10016, L"CLSID {C2F03A33-21F5-47FA-B4BB-156362A2F239} pid 98");
    const auto k3 = storm_key(L"Microsoft-Windows-DistributedCOM", 10010, L"CLSID {C2F03A33-21F5-47FA-B4BB-156362A2F239} pid 98");
    const auto k4 = storm_key(L"Microsoft-Windows-DistributedCOM", 10016, L"something else entirely");
    CHECK(k1 == k2);
    CHECK(k1 != k3);
    CHECK(k1 != k4);

    std::vector<Record> v;
    for (int i = 0; i < 50; ++i)
        v.push_back(ev(T0 + i * S, L"Microsoft-Windows-DistributedCOM", 10016, 2, {},
                       L"CLSID {2593F8B9-4EAF-457C-B68A-50F6B8EA6B5" + std::to_wstring(i % 10) + L"} user S-1-5-" + std::to_wstring(i)));
    v.push_back(ev(T0 + 10 * S, L"Service Control Manager", 7036, 4, {}, L"The Foo service entered the running state."));
    v.push_back(ev(T0 + 80 * S, L"Service Control Manager", 7036, 4, {}, L"The Bar service entered the running state."));
    std::vector<std::size_t> idx;
    for (std::size_t i = 0; i < v.size(); ++i) idx.push_back(i);
    // fold_events needs ascending input only for spark placement; order here is fine.
    const auto folds = fold_events(v, idx, T0, T0 + 100 * S, 10);
    CHECK(folds.size() == 3);
    CHECK(folds[0].last == T0 + 80 * S);       // newest-first
    std::size_t dcom = 0;
    for (const auto& f : folds)
        if (f.count == 50) dcom++;
    CHECK(dcom == 1);
    for (const auto& f : folds) {
        if (f.count != 50) continue;
        std::uint32_t sum = 0;
        for (auto b : f.spark) sum += b;
        CHECK(sum == 50);
        CHECK(f.spark.size() == 10);
        CHECK(v[f.newest].t_ms == T0 + 49 * S);
    }
}

void test_helpers()
{
    CHECK(parse_number(L"0x0000009f (0x3, 0xffff)") == 0x9fu);
    CHECK(parse_number(L"  159 ") == 159u);
    CHECK(!parse_number(L"abc"));
    CHECK(bugcheck_name(0x9f) == L"DRIVER_POWER_STATE_FAILURE");
    CHECK(bugcheck_name(0x1000007E) == L"SYSTEM_THREAD_EXCEPTION_NOT_HANDLED");
    CHECK(bugcheck_name(0x12345).empty());
    CHECK(builtin_noise_reason(L"Microsoft-Windows-DistributedCOM", 10016).has_value());
    CHECK(!builtin_noise_reason(L"Microsoft-Windows-DistributedCOM", 1).has_value());

    const std::vector<std::wstring> vals = {L"Foo", L"42"};
    CHECK(expand_template(L"The %1 service terminated %2!d! times.%n", vals) == L"The Foo service terminated 42 times.");
    CHECK(expand_template(L"100%% sure %3", vals) == L"100% sure %3");

    CHECK(iso_utc(0) == L"1970-01-01T00:00:00.000Z");
    CHECK(iso_utc(951782400123) == L"2000-02-29T00:00:00.123Z");

    XFilter xf;
    CHECK(build_xpath(xf) == L"*");
    xf.levels = {2, 4};
    xf.ids = {41};
    xf.provider = L"Microsoft-Windows-Kernel-Power";
    CHECK(build_xpath(xf) == L"*[System[(Level=2 or Level=4 or Level=0) and Provider[@Name='Microsoft-Windows-Kernel-Power'] and (EventID=41)]]");
    const std::vector<std::wstring> chans = {L"System", L"A&B"};
    const auto ql = build_query_list(chans, L"*[System[Level<3]]");
    CHECK(ql.find(L"Path=\"A&amp;B\"") != std::wstring::npos);
    CHECK(ql.find(L"Level&lt;3") != std::wstring::npos);
}

void test_xml()
{
    const std::wstring xml =
        L"<Event xmlns='http://schemas.microsoft.com/win/2004/08/events/event'><System>"
        L"<Provider Name='Application Error' Guid='{a0e9b465-b939-57d7-b27d-95d8e925ff57}'/>"
        L"<EventID>1000</EventID><Level>2</Level><TimeCreated SystemTime='2026-12-01T10:00:00.0000000Z'/>"
        L"<EventRecordID>777</EventRecordID><Execution ProcessID='5120' ThreadID='9'/><Channel>Application</Channel>"
        L"</System><EventData><Data Name='AppName'>game.exe</Data><Data Name='ModuleName'>d3d12.dll</Data>"
        L"<Data Name='ProcessId'>0x1a2c</Data><Data Name='Empty'/><Data Name='Esc'>a &amp; b &lt;c&gt;</Data></EventData></Event>";
    const auto p = parse_event_xml(xml);
    CHECK(p.data.size() == 5);
    CHECK(p.data[0].first == L"AppName" && p.data[0].second == L"game.exe");
    CHECK(p.data[3].first == L"Empty" && p.data[3].second.empty());
    CHECK(p.data[4].second == L"a & b <c>");
    bool provider = false, pid = false, rid = false;
    for (const auto& [n, v] : p.system) {
        provider |= n == L"Provider" && v == L"Application Error";
        pid |= n == L"ProcessID" && v == L"5120";
        rid |= n == L"EventRecordID" && v == L"777";
    }
    CHECK(provider && pid && rid);

    const auto classic = parse_event_xml(L"<Event><System><EventID Qualifiers='0'>1001</EventID></System>"
                                         L"<EventData><Data>bucket</Data><Data>5</Data></EventData></Event>");
    CHECK(classic.data.size() == 2 && classic.data[0].first.empty() && classic.data[1].second == L"5");

    const auto user = parse_event_xml(L"<Event><System/><UserData><Foo xmlns='x'><Bar>1</Bar><Baz>two</Baz></Foo></UserData></Event>");
    CHECK(user.data.size() == 2 && user.data[1].first == L"Baz" && user.data[1].second == L"two");
}

void test_crash_stories()
{
    std::vector<Record> v;
    // Context, then an app crash with WER following.
    v.push_back(ev(T0 - 30 * S, L"Microsoft-Windows-Kernel-PnP", 225, 3, {}, L"device removal vetoed"));
    v.push_back(ev(T0, L"Application Error", 1000, 2,
                   {{L"AppName", L"game.exe"}, {L"ModuleName", L"d3d12.dll"}, {L"ExceptionCode", L"c0000005"}, {L"ProcessId", L"0x1a2c"}}));
    v.push_back(ev(T0 + 5 * S, L"Windows Error Reporting", 1001, 4,
                   {{{}, L"123456"}, {{}, L"1"}, {{}, L"APPCRASH"}, {{}, L"Not available"}, {{}, L"0"}, {{}, L"game.exe"}}));
    v.push_back(ev(T0 + 2 * M, L"Application Error", 1000, 2, {{L"AppName", L"game.exe"}, {L"ModuleName", L"d3d12.dll"}}));
    // Service crash that comes back.
    v.push_back(ev(T0 + 20 * M, L"Service Control Manager", 7031, 2,
                   {{L"param1", L"Print Spooler"}, {L"param2", L"1"}, {L"param3", L"60000"}, {L"param4", L"1"}, {L"param5", L"Restart the service"}}));
    v.push_back(ev(T0 + 21 * M, L"Service Control Manager", 7036, 4, {{L"param1", L"Print Spooler"}, {L"param2", L"running"}}));
    // Service crash that stays dead.
    v.push_back(ev(T0 + 40 * M, L"Service Control Manager", 7034, 2, {{L"param1", L"Fancy Service"}, {L"param2", L"1"}}));
    // Power loss: last event of old session, then boot, then Kernel-Power 41 with no bugcheck.
    v.push_back(ev(T0 + 60 * M, L"Microsoft-Windows-Kernel-Processor-Power", 37, 3, {}, L"cpu throttled"));
    v.push_back(ev(T0 + 70 * M, L"Microsoft-Windows-Kernel-General", 12));
    v.push_back(ev(T0 + 70 * M + 2 * S, L"Microsoft-Windows-Kernel-Power", 41, 1, {{L"BugcheckCode", L"0"}}));
    // Blue screen: boot, Kernel-Power 41 with code, BugCheck 1001 with dump.
    v.push_back(ev(T0 + 100 * M, L"Microsoft-Windows-Kernel-General", 12));
    v.push_back(ev(T0 + 100 * M + 2 * S, L"Microsoft-Windows-Kernel-Power", 41, 1, {{L"BugcheckCode", L"159"}}));
    v.push_back(ev(T0 + 101 * M, L"Microsoft-Windows-WER-SystemErrorReporting", 1001, 2,
                   {{L"param1", L"0x0000009f (0x3, 0xffff)"}, {L"param2", L"C:\\Windows\\MEMORY.DMP"}}));
    // TDR.
    v.push_back(ev(T0 + 120 * M, L"Display", 4101, 3, {{{}, L"nvlddmkm"}}));

    const auto s = build_crash_stories(v);
    CHECK(s.size() == 6);
    const auto find = [&](std::wstring_view what) -> const Story* {
        for (const auto& x : s)
            if (x.what == what) return &x;
        return nullptr;
    };
    const Story* app = find(L"game.exe");
    CHECK(app && app->count == 2 && app->back == Back::Again && app->pid == 0x1a2c);
    CHECK(app && app->how.find(L"d3d12.dll") != std::wstring::npos);
    CHECK(app && app->detail.find(L"wer bucket 123456") != std::wstring::npos);
    CHECK(app && app->before.size() == 1 && v[app->before[0]].id == 225);

    const Story* spool = find(L"Print Spooler");
    CHECK(spool && spool->back == Back::Yes && spool->kind == Kind::Service);
    const Story* fancy = find(L"Fancy Service");
    CHECK(fancy && fancy->back == Back::No);

    std::vector<const Story*> sys;
    for (const auto& x : s)
        if (x.kind == Kind::System) sys.push_back(&x);
    CHECK(sys.size() == 2);
    if (sys.size() == 2) {
        // Newest first: the blue screen, then the power loss.
        CHECK(sys[0]->stop_code == 0x9f);
        CHECK(sys[0]->how.find(L"DRIVER_POWER_STATE_FAILURE") != std::wstring::npos);
        CHECK(sys[0]->detail == L"C:\\Windows\\MEMORY.DMP");
        CHECK(sys[1]->stop_code == 0);
        CHECK(sys[1]->how.find(L"power loss") != std::wstring::npos);
        // Context comes from before the boot, not the boot itself.
        CHECK(sys[1]->before.size() == 1 && v[sys[1]->before[0]].id == 37);
    }
    const Story* tdr = find(L"nvlddmkm");
    CHECK(tdr && tdr->kind == Kind::Display && tdr->back == Back::Yes);
}

void test_boot_ledger()
{
    std::vector<Record> v;
    // Boot 1: clean shutdown.
    v.push_back(ev(T0, L"Microsoft-Windows-Kernel-General", 12));
    v.push_back(ev(T0 + 5 * S, L"EventLog", 6005));   // covered by KG 12, not a second boot
    v.push_back(ev(T0 + 2 * M, L"Microsoft-Windows-Diagnostics-Performance", 100, 3, {{L"BootTime", L"41234"}, {L"MainPathBootTime", L"20000"}}));
    v.push_back(ev(T0 + 2 * M + S, L"Microsoft-Windows-Diagnostics-Performance", 103, 3,
                   {{L"Name", L"wuauserv"}, {L"FriendlyName", L"Windows Update"}, {L"TotalTime", L"9000"}, {L"DegradationTime", L"4000"}}));
    v.push_back(ev(T0 + 2 * M + 2 * S, L"Microsoft-Windows-Diagnostics-Performance", 102, 3,
                   {{L"FileName", L"slow.sys"}, {L"TotalTime", L"12000"}}));
    v.push_back(ev(T0 + 60 * M, L"Microsoft-Windows-Kernel-General", 13));
    // Boot 2: ends in power loss (next boot logs KP41 with no code and 6008).
    v.push_back(ev(T0 + 70 * M, L"Microsoft-Windows-Kernel-General", 12));
    v.push_back(ev(T0 + 90 * M, L"Microsoft-Windows-Kernel-Processor-Power", 37, 3));
    // Boot 3: ends in a blue screen.
    v.push_back(ev(T0 + 100 * M, L"Microsoft-Windows-Kernel-General", 12));
    v.push_back(ev(T0 + 100 * M + S, L"Microsoft-Windows-Kernel-Power", 41, 1, {{L"BugcheckCode", L"0"}}));
    v.push_back(ev(T0 + 100 * M + 2 * S, L"EventLog", 6008, 2));
    v.push_back(ev(T0 + 130 * M, L"Microsoft-Windows-Kernel-General", 12));
    v.push_back(ev(T0 + 130 * M + S, L"Microsoft-Windows-Kernel-Power", 41, 1, {{L"BugcheckCode", L"292"}}));
    // Boot 4: still running.
    v.push_back(ev(T0 + 140 * M, L"Microsoft-Windows-Kernel-Power", 109, 4));

    const auto b = build_boot_ledger(v);
    CHECK(b.size() == 4);
    if (b.size() != 4) return;
    // Newest first.
    CHECK(b[0].start == T0 + 130 * M && b[0].ending == Ending::Running && b[0].end == T0 + 140 * M);
    CHECK(b[1].start == T0 + 100 * M && b[1].ending == Ending::Crash && b[1].stop_code == 0x124);
    CHECK(b[2].start == T0 + 70 * M && b[2].ending == Ending::PowerLoss && b[2].end == T0 + 90 * M);
    CHECK(b[3].start == T0 && b[3].ending == Ending::Clean && b[3].end == T0 + 60 * M);
    CHECK(b[3].boot_ms == 41234);
    CHECK(b[3].slow.size() == 2 && b[3].slow[0].name == L"slow.sys" && b[3].slow[0].kind == Tag::SlowDriver);
    CHECK(b[3].slow.size() == 2 && b[3].slow[1].name == L"Windows Update" && b[3].slow[1].ms == 9000);
    CHECK(!b[3].partial);

    // A window that starts mid-session gets a partial first boot.
    std::vector<Record> w;
    w.push_back(ev(T0, L"Microsoft-Windows-Kernel-Processor-Power", 37, 3));
    w.push_back(ev(T0 + 10 * M, L"EventLog", 6006));
    w.push_back(ev(T0 + 20 * M, L"EventLog", 6005));
    const auto pb = build_boot_ledger(w);
    CHECK(pb.size() == 2);
    if (pb.size() == 2) {
        CHECK(pb[1].partial && pb[1].ending == Ending::Clean);
        CHECK(pb[0].ending == Ending::Running);
    }
}

} // namespace

int main()
{
    test_normalize();
    test_storm_keys();
    test_helpers();
    test_xml();
    test_crash_stories();
    test_boot_ledger();
    if (failures == 0) std::puts("event_parse: ok");
    return failures == 0 ? 0 : 1;
}
