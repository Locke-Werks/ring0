// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/model_svc.hpp"

#include <cstdio>

using namespace ring0::tui;
namespace svc = ring0::svc;

static int failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL %s\n", what); ++failures; }
}

int main()
{
    check(state_name(1) == "stopped", "state 1");
    check(state_name(2) == "starting", "state 2");
    check(state_name(3) == "stopping", "state 3");
    check(state_name(4) == "running", "state 4");
    check(state_name(5) == "resuming", "state 5");
    check(state_name(6) == "pausing", "state 6");
    check(state_name(7) == "paused", "state 7");
    check(state_name(99) == "?", "state unknown");
    check(state_name(0) == "?", "state zero");

    check(start_name(svc::Start::Boot) == "boot", "start boot");
    check(start_name(svc::Start::System) == "system", "start system");
    check(start_name(svc::Start::Auto) == "auto", "start auto");
    check(start_name(svc::Start::AutoDelayed) == "auto (delayed)", "start delayed");
    check(start_name(svc::Start::Manual) == "manual", "start manual");
    check(start_name(svc::Start::Disabled) == "disabled", "start disabled");

    svc::Info b;
    b.name = L"svcB";
    b.display = L"Beta";
    b.state = 1;
    b.start = svc::Start::Manual;
    svc::Info a;
    a.name = L"svcA";
    a.display = L"Alpha";
    a.state = 4;
    a.pid = 5;
    a.start = svc::Start::Auto;
    const std::vector<svc::Info> cfg{b, a};

    svc::Status live;
    live.name = L"svcB";
    live.state = 4;
    live.pid = 9;

    const auto rows = svc_rows(cfg, {live}, "");
    check(rows.size() == 2, "two rows");
    check(rows.size() == 2 && rows[0].display == "Alpha" && rows[1].display == "Beta", "sorted by display");
    check(rows.size() == 2 && rows[1].state == "running" && rows[1].pid == 9, "live overrides");
    check(rows.size() == 2 && rows[1].key == L"svcB" && rows[1].name == "svcB", "key and name");
    check(rows.size() == 2 && rows[0].start == "auto" && rows[0].pid == 5, "untouched row keeps cfg");

    const auto stale = svc_rows(cfg, {}, "");
    check(stale.size() == 2 && stale[1].state == "stopped", "no live keeps cfg state");

    const auto f = svc_rows(cfg, {live}, "bet");
    check(f.size() == 1 && f[0].display == "Beta", "filter on display");
    const auto fk = svc_rows(cfg, {live}, "SVCA");
    check(fk.size() == 1 && fk[0].display == "Alpha", "filter on name, case-insensitive");
    check(svc_rows(cfg, {live}, "zzz").empty(), "filter matches nothing");

    const SvcRow beta = rows[1];
    check(svc_prompt(SvcOp::Stop, beta, {L"X", L"Y"}) == "Stop Beta and its running dependents: X, Y? y/n",
          "stop prompt with dependents");
    check(svc_prompt(SvcOp::Stop, beta, {}) == "Stop Beta? y/n", "stop prompt");
    check(svc_prompt(SvcOp::Restart, beta, {}) == "Restart Beta? y/n", "restart prompt");
    check(svc_prompt(SvcOp::Start, beta, {}) == "Start Beta? y/n", "start prompt");

    if (failures == 0) std::printf("tui_svc ok\n");
    return failures ? 1 : 0;
}
