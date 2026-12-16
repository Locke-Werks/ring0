// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/model_mem.hpp"

#include <cmath>
#include <cstdio>
#include <memory>

using namespace ring0;
using namespace ring0::tui;

static int failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL %s\n", what); ++failures; }
}
static bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

static Process proc(const wchar_t* name, float pct, std::uint64_t vram)
{
    Process p;
    p.image_name = name;
    p.gpu_pct = pct;
    p.gpu_dedicated = vram;
    return p;
}

int main()
{
    {
        Memory m;
        m.phys_total = 100; m.standby = 30; m.modified = 10; m.free_list = 20;
        MemSegments s = mem_segments(m);
        check(near(s.in_use, 0.4), "in_use");
        check(near(s.modified, 0.1), "modified");
        check(near(s.standby, 0.3), "standby");
        check(near(s.free, 0.2), "free");
    }
    {
        MemSegments s = mem_segments(Memory{});
        check(s.in_use == 0 && s.modified == 0 && s.standby == 0 && s.free == 0, "total zero");
    }
    {
        // Lists larger than total must not produce a negative in-use fraction.
        Memory m;
        m.phys_total = 10; m.standby = 8; m.modified = 4; m.free_list = 4;
        check(mem_segments(m).in_use == 0, "in_use clamps");
    }
    {
        Snapshot s;
        s.processes.push_back(proc(L"a", 10, 300));
        s.processes.push_back(proc(L"b", 50, 100));
        s.processes.push_back(proc(L"c", 30, 200));
        auto by_pct = gpu_top(s, false, 2);
        check(by_pct.size() == 2 && by_pct[0].name == "b" && by_pct[1].name == "c", "gpu_top by pct");
        auto by_vram = gpu_top(s, true, 2);
        check(by_vram.size() == 2 && by_vram[0].name == "a" && by_vram[0].vram == 300
                  && by_vram[1].name == "c", "gpu_top by vram");
        check(gpu_top(s, false, 10).size() == 3, "gpu_top n larger than rows");
    }
    {
        Snapshot s;
        check(gpu_top(s, false, 5).empty(), "gpu_rows_empty");
        check(gpu_top(s, true, 5).empty(), "gpu_rows_empty vram");
    }
    {
        std::vector<SnapshotPtr> h;
        for (int i = 1; i <= 3; ++i) {
            auto s = std::make_shared<Snapshot>();
            s->cpu_total = static_cast<float>(i);
            h.push_back(s);
        }
        auto v = series(h, [](const Snapshot& s) { return s.cpu_total; });
        check(v.size() == 3 && v[0] == 1.f && v[2] == 3.f, "series order");
        check(series({}, [](const Snapshot&) { return 1.f; }).empty(), "series empty");
    }

    {
        const std::vector<GpuEngine> e = {
            {L"3D", 0.f}, {L"Copy", 0.4f}, {L"VideoDecode", 12.f}, {L"Compute_0", std::nanf("")}, {L"Copy", 0.5f},
        };
        const EngineView v = busy_engines(e);
        check(v.shown.size() == 3 && v.shown[0].name == L"3D" && v.shown[1].name == L"VideoDecode" &&
                  v.shown[2].pct == 0.5f,
              "busy_engines keeps 3D and busy ones");
        check(v.idle == 2, "busy_engines counts idle, NaN as idle");
        check(busy_engines({}).shown.empty() && busy_engines({}).idle == 0, "busy_engines empty");
    }

    if (failures == 0) std::printf("tui_mem ok\n");
    return failures == 0 ? 0 : 1;
}
