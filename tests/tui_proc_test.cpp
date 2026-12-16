// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/model_proc.hpp"

#include <cstdio>

using namespace ring0;
using namespace ring0::tui;

static int failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL %s\n", what); ++failures; }
}

static Process proc(std::uint32_t pid, const wchar_t* name, float cpu)
{
    Process p;
    p.pid = pid;
    p.image_name = name;
    p.cpu_pct = cpu;
    return p;
}

int main()
{
    Snapshot s;
    s.processes.push_back(proc(30, L"a.exe", 5));
    s.processes.push_back(proc(20, L"B.exe", 50));
    s.processes.push_back(proc(10, L"c.exe", 5));

    {
        const auto r = proc_rows(s, ProcSort::Cpu, "");
        check(r.size() == 3 && r[0].name == "B.exe" && r[1].name == "c.exe" && r[2].name == "a.exe",
              "cpu sort, tie by pid");
    }
    {
        const auto r = proc_rows(s, ProcSort::Name, "");
        check(r.size() == 3 && r[0].name == "a.exe" && r[1].name == "B.exe" && r[2].name == "c.exe",
              "name sort");
    }
    {
        const auto r = proc_rows(s, ProcSort::Pid, "");
        check(r.size() == 3 && r[0].pid == 10 && r[2].pid == 30, "pid sort ascending");
    }
    {
        const auto r = proc_rows(s, ProcSort::Cpu, "b");
        check(r.size() == 1 && r[0].name == "B.exe", "filter b");
    }
    check(proc_rows(s, ProcSort::Cpu, "zzz").empty(), "filter matches nothing");

    check(clamp_selection(7, 0) == 0, "selection_clamps empty");
    check(clamp_selection(7, 3) == 2, "selection_clamps past end");
    check(clamp_selection(1, 3) == 1, "selection_clamps in range");

    {
        const auto r = proc_rows(s, ProcSort::Pid, "");
        check(index_of_pid(r, 30, 0) == 2, "index_of_pid finds pid");
        check(index_of_pid(r, 99, 1) == 1, "index_of_pid falls back to index");
        check(index_of_pid(r, 99, 9) == 2, "index_of_pid clamps fallback");
        check(index_of_pid({}, 10, 3) == 0, "index_of_pid empty");
    }

    ProcRow missing;
    missing.pid = 42;
    missing.name = "x.exe";
    check(end_prompt(missing) == "End x.exe (pid 42)? y/n", "end_prompt_for_missing_pid");

    {
        Snapshot t;
        Process p = proc(42, L"x.exe", 0);
        p.create_time = 1000;
        t.processes.push_back(p);
        check(same_process(t, 42, 1000), "same_process matches pid and create time");
        check(!same_process(t, 42, 999), "same_process rejects reused pid");
        check(!same_process(t, 43, 1000), "same_process rejects exited pid");
        check(proc_rows(t, ProcSort::Pid, "")[0].create_time == 1000, "proc_rows carries create time");
    }

    check(next(ProcSort::Pid) == ProcSort::Cpu, "next wraps");
    check(next(ProcSort::Cpu) == ProcSort::Memory, "next steps");

    if (failures == 0) std::printf("tui_proc ok\n");
    return failures ? 1 : 0;
}
