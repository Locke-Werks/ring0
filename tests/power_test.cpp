// SPDX-License-Identifier: GPL-3.0-or-later
// Pure checks for core/power_parse plus a read-only live pass over the power
// configuration. Nothing here writes a setting or changes the active plan.
#include "core/power.hpp"

#include <windows.h>

#include <cstdio>
#include <cstdlib>

using namespace ring0::power;

static int failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL %s\n", what); ++failures; }
}

static void guids()
{
    const auto g = parse_guid(L"{381B4222-F694-41F0-9685-FF5BB260DF2E}");
    check(g.has_value(), "parse braced upper guid");
    if (g) {
        check(guid_text(*g) == L"381b4222-f694-41f0-9685-ff5bb260df2e", "guid round trip");
        // Data1 is little-endian in memory.
        check((*g)[0] == 0x22 && (*g)[3] == 0x38 && (*g)[8] == 0x96, "guid byte layout");
    }
    check(!parse_guid(L"381b4222-f694-41f0-9685-ff5bb260df2").has_value(), "short guid rejected");
    check(!parse_guid(L"381b4222xf694-41f0-9685-ff5bb260df2e").has_value(), "bad separator rejected");
    check(!parse_guid(L"381b4222-f694-41f0-9685-ff5bb260dfzz").has_value(), "bad hex rejected");
    check(known_name(L"e9a42b02-d5df-448d-aa00-03f14749eb61") == L"ultimate performance", "known scheme");
    check(known_name(L"deadbeef-0000-0000-0000-000000000000").empty(), "unknown scheme");
}

static void overlays()
{
    for (auto o : {Overlay::Efficiency, Overlay::BetterBattery, Overlay::Balanced, Overlay::Performance}) {
        check(overlay_from_guid(overlay_guid(o)) == o, "overlay guid round trip");
        check(overlay_from_key(overlay_key(o)) == o, "overlay key round trip");
    }
    check(overlay_from_guid(L"381b4222-f694-41f0-9685-ff5bb260df2e") == Overlay::Unknown, "plan is not an overlay");
}

static void values()
{
    ValueShape secs{true, 0, 18000, 1, L"Seconds", {}};
    check(format_value(secs, 0) == L"never", "zero seconds is never");
    check(format_value(secs, 45) == L"45 s", "seconds");
    check(format_value(secs, 600) == L"10 min", "minutes");
    check(format_value(secs, 5400) == L"1 h 30 min", "hours and minutes");
    check(format_value(secs, 3661) == L"1 h 1 min 1 s", "odd duration");

    ValueShape pct{true, 0, 100, 1, L"%", {}};
    check(format_value(pct, 0) == L"0%", "zero percent is not never");
    check(format_value(pct, 99) == L"99%", "percent");

    ValueShape mhz{true, 0, 10000, 1, L"MHz", {}};
    check(format_value(mhz, 3200) == L"3200 mhz", "other units lowercase");

    ValueShape list;
    list.options = {{0, L"Do nothing", {}}, {1, L"Sleep", {}}, {3, L"Shut down", {}}};
    check(format_value(list, 1) == L"sleep", "option name");
    check(format_value(list, 7) == L"value 7", "unlisted option");

    ValueShape stepped{true, 5, 100, 5, L"%", {}};
    check(snap(stepped, 0) == 5, "snap below min");
    check(snap(stepped, 200) == 100, "snap above max");
    check(snap(stepped, 52) == 50, "snap down to step");
    check(snap(stepped, 53) == 55, "snap up to step");
    ValueShape odd{true, 0, 10, 4, L"", {}};
    check(snap(odd, 10) == 8, "snap never exceeds max");
    check(snap(list, 3) == 3, "snap keeps a listed option");
    check(snap(list, 2) == 0, "snap falls back to first option");
}

static void battery()
{
    const auto h = battery_health(50000, 42000, false);
    check(h.percent > 83.9 && h.percent < 84.1 && h.verdict == L"good", "healthy battery");
    check(h.wear > 15.9 && h.wear < 16.1, "wear");
    check(battery_health(50000, 35000, false).verdict == L"worn", "worn battery");
    check(battery_health(50000, 20000, false).verdict == L"replace", "dead battery");
    check(battery_health(50000, 52000, false).wear == 0, "new battery over design has no wear");
    check(battery_health(0, 42000, false).verdict == L"unknown", "no design capacity");
    check(battery_health(100, 90, true).verdict == L"unknown", "relative capacity");
    check(battery_health(kUnknownCapacity, 1, false).percent < 0, "unknown design");
    check(energy_text(52340) == L"52.3 Wh", "energy text");
    check(energy_text(kUnknownCapacity) == L"unknown", "unknown energy");
    check(minutes_left(30000, -15000) == 120u, "minutes left");
    check(!minutes_left(30000, 5000).has_value(), "charging has no time left");
}

static void reports()
{
    const wchar_t* req =
        L"DISPLAY:\r\n[PROCESS] \\Device\\HarddiskVolume3\\Program Files\\Vessel\\vessel.exe\r\n\r\n"
        L"SYSTEM:\r\n[DRIVER] VB-Audio Virtual Cable (ROOT\\MEDIA\\0000)\r\nAn audio stream is currently in use.\r\n"
        L"[DRIVER] Blackmagic Audio (DeckLink\\Audio\\9&4ca4b88&1&0)\r\nAn audio stream is currently in use.\r\n\r\n"
        L"AWAYMODE:\r\nNone.\r\n\r\nEXECUTION:\r\n[PROCESS] \\Device\\HarddiskVolume3\\x\\claude.exe\r\nElectron\r\n\r\n"
        L"PERFBOOST:\r\nNone.\r\n\r\nACTIVELOCKSCREEN:\r\nNone.\r\n";
    const auto r = parse_requests(req);
    check(r.size() == 4, "request count");
    if (r.size() == 4) {
        check(r[0].category == L"display" && r[0].kind == L"process" && r[0].reason.empty(), "display request");
        check(r[1].category == L"system" && r[1].kind == L"driver" &&
              r[1].name == L"VB-Audio Virtual Cable (ROOT\\MEDIA\\0000)" &&
              r[1].reason == L"An audio stream is currently in use.", "system request");
        check(r[2].name.starts_with(L"Blackmagic"), "second driver");
        check(r[3].category == L"execution" && r[3].reason == L"Electron", "execution request");
    }
    check(parse_requests(L"DISPLAY:\nNone.\n\nSYSTEM:\nNone.\n").empty(), "no requests");

    const wchar_t* a =
        L"The following sleep states are available on this system:\r\n    Standby (S3)\r\n\r\n"
        L"The following sleep states are not available on this system:\r\n    Standby (S1)\r\n"
        L"\tThe system firmware does not support this standby state.\r\n\r\n    Hibernate\r\n"
        L"\tHibernation has not been enabled.\r\n\r\n    Hybrid Sleep\r\n\tHibernation is not available.\r\n"
        L"\tThe hypervisor does not support this standby state.\r\n\r\n    Fast Startup\r\n\tHibernation is not available.\r\n";
    const auto s = parse_sleep_states(a);
    check(s.size() == 5, "sleep state count");
    if (s.size() == 5) {
        check(s[0].name == L"Standby (S3)" && s[0].available && s[0].reason.empty(), "s3 available");
        check(s[1].name == L"Standby (S1)" && !s[1].available, "s1 unavailable");
        check(s[2].reason == L"Hibernation has not been enabled.", "hibernate reason");
        check(s[3].reason == L"Hibernation is not available. The hypervisor does not support this standby state.",
              "multi-line reason");
        check(s[4].name == L"Fast Startup", "fast startup listed");
    }

    const auto t = parse_wake_timers(
        L"Timer set by [SERVICE] \\Device\\HarddiskVolume3\\Windows\\System32\\svchost.exe (SystemEventsBroker) "
        L"expires at 20:11:30 on 12/15/2026.\r\n  Reason: Windows will execute 'NT TASK\\x' scheduled task.\r\n");
    check(t.size() == 1, "wake timer count");
    if (t.size() == 1) {
        check(t[0].owner.starts_with(L"[SERVICE]") && t[0].owner.ends_with(L"(SystemEventsBroker)"), "timer owner");
        check(t[0].expires == L"20:11:30 on 12/15/2026", "timer expiry");
        check(t[0].reason == L"Windows will execute 'NT TASK\\x' scheduled task.", "timer reason");
    }
    check(parse_wake_timers(L"There are no active wake timers in the system.\r\n").empty(), "no wake timers");

    check(parse_last_wake(L"Wake History Count - 0\r\n").empty(), "no wake history");
    const auto w = parse_last_wake(
        L"Wake History Count - 1\r\nWake History [0]\r\n  Wake Source Count - 1\r\n  Wake Source [0]\r\n"
        L"    Type: Device\r\n    Instance Path: PCI\\VEN_8086\r\n    Friendly Name: \r\n    Description: Ethernet\r\n");
    check(w.size() == 3, "last wake pairs");
    if (w.size() == 3) {
        check(w[0].key == L"type" && w[0].value == L"Device", "wake type");
        check(w[1].key == L"instance path" && w[1].value == L"PCI\\VEN_8086", "wake path");
        check(w[2].key == L"description", "empty value skipped");
    }
}

static void live()
{
    const auto all = schemes();
    check(!all.empty(), "schemes enumerate");
    int active = 0;
    for (const auto& s : all) if (s.active) ++active;
    check(active == 1, "exactly one active scheme");
    const auto act = active_scheme();
    check(act.has_value(), "active scheme");
    if (!act) return;
    const auto t = tree(*act);
    std::size_t settings = 0, hidden = 0, ranges = 0, lists = 0, named = 0;
    for (const auto& g : t)
        for (const auto& s : g.settings) {
            ++settings;
            hidden += s.hidden;
            ranges += s.shape.range;
            lists += !s.shape.range && !s.shape.options.empty();
            named += !s.name.empty();
        }
    check(t.size() > 5, "subgroups");
    check(settings > 50, "settings");
    check(hidden > 0, "hidden settings are included");
    check(named == settings, "every setting has a name");
    std::printf("schemes %zu, subgroups %zu, settings %zu (hidden %zu, ranges %zu, lists %zu)\n",
                all.size(), t.size(), settings, hidden, ranges, lists);
    const auto sys = system_state();
    std::printf("hibernate %d, fast startup %d, modern standby %d, sleep states %zu, overlay %ls%s\n",
                sys.hibernate_enabled, sys.fast_startup, sys.modern_standby, sys.sleep_states.size(),
                std::wstring(overlay_key(overlay())).c_str(), overlay_supported() ? "" : " (unsupported)");
    check(!sys.sleep_states.empty(), "sleep states read");
    const auto dev = wake_devices();
    std::size_t armed = 0;
    for (const auto& d : dev) armed += d.armed;
    std::printf("wake devices %zu, armed %zu, batteries %zu\n", dev.size(), armed, batteries().size());
    if (auto r = requests()) std::printf("power requests %zu\n", r->size());
    else std::printf("power requests unavailable: %ls\n", r.error().c_str());
    if (auto w = wake_timers()) std::printf("wake timers %zu\n", w->size());
}

// Opt-in with RING0_POWER_WRITE_TEST=1. Works only on a scratch duplicate of
// the active plan, puts the original plan back as active and deletes the
// scratch plans, so the machine ends as it started.
static void writes()
{
    const auto original = active_scheme();
    check(original.has_value(), "write: active scheme");
    if (!original) return;
    auto scratch = duplicate(*original, L"ring0 scratch");
    check(scratch.has_value(), "write: duplicate");
    if (!scratch) return;
    check(rename(*scratch, L"ring0 scratch renamed").has_value(), "write: rename");
    bool renamed = false;
    for (const auto& s : schemes()) if (s.id == *scratch && s.name == L"ring0 scratch renamed") renamed = true;
    check(renamed, "write: rename visible");

    // Display off timeout, AC and DC, on the scratch plan.
    const auto video = parse_guid(L"7516b95f-f776-4464-8c53-06167f40cc99");
    const auto off = parse_guid(L"3c0bc021-c8a8-4e07-a973-6b14cbcb2b7e");
    check(write_value(*scratch, *video, *off, true, 1234).has_value(), "write: ac value");
    check(write_value(*scratch, *video, *off, false, 321).has_value(), "write: dc value");
    for (const auto& g : tree(*scratch))
        for (const auto& s : g.settings)
            if (s.id == *off) check(s.ac == 1234 && s.dc == 321, "write: values read back");
    for (const auto& g : tree(*original))
        for (const auto& s : g.settings)
            if (s.id == *off) check(s.ac != 1234 || s.dc != 321, "write: original plan untouched");

    // Activating the scratch plan exercises the re-apply path.
    check(set_active(*scratch).has_value(), "write: activate scratch");
    check(active_scheme() == *scratch, "write: scratch active");
    check(write_value(*scratch, *video, *off, true, 1200).has_value(), "write: value on active plan");
    check(!remove(*scratch).has_value(), "write: active plan refuses delete");
    check(set_active(*original).has_value(), "write: restore active");
    check(active_scheme() == *original, "write: original active again");

    // The hide attribute is machine-wide, so it goes straight back.
    bool was_hidden = false;
    for (const auto& g : tree(*scratch))
        for (const auto& s : g.settings)
            if (s.id == *off) was_hidden = s.hidden;
    check(set_hidden(*video, *off, !was_hidden).has_value(), "write: toggle hidden");
    bool now_hidden = was_hidden;
    for (const auto& g : tree(*scratch))
        for (const auto& s : g.settings)
            if (s.id == *off) now_hidden = s.hidden;
    check(now_hidden != was_hidden, "write: hidden flipped");
    check(set_hidden(*video, *off, was_hidden).has_value(), "write: hidden restored");

    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring file = std::wstring(tmp) + L"ring0-scratch.pow";
    check(export_scheme(*scratch, file).has_value(), "write: export");
    auto imported = import_scheme(file);
    check(imported.has_value(), "write: import");
    if (imported) {
        for (const auto& g : tree(*imported))
            for (const auto& s : g.settings)
                if (s.id == *off) check(s.ac == 1200 && s.dc == 321, "write: import carries values");
        check(remove(*imported).has_value(), "write: delete imported");
    }
    DeleteFileW(file.c_str());
    check(remove(*scratch).has_value(), "write: delete scratch");
    for (const auto& s : schemes()) check(s.id != *scratch, "write: scratch gone");
    std::printf("write pass done\n");
}

int main()
{
    guids();
    overlays();
    values();
    battery();
    reports();
    live();
    if (const char* w = std::getenv("RING0_POWER_WRITE_TEST"); w && *w == '1') writes();
    std::printf(failures ? "%d failures\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
