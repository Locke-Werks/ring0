// SPDX-License-Identifier: GPL-3.0-or-later
// Pure-function checks for core/services plus a live smoke pass over the SCM.
#include "core/services.hpp"

#include <cstdio>
#include <map>

using namespace ring0::svc;

static int failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL %s\n", what); ++failures; }
}

int main()
{
    check(describe_trigger(2, 1, L"{4F27F2DE-14E2-430B-A549-7CD48CBC8245}", {}) ==
              L"starts when the first ip address becomes available", "ip trigger");
    check(describe_trigger(1, 1, L"{a5dcbf10-6530-11d2-901f-00c04fb951ed}", {L"USB\\VID_1234"}) ==
              L"starts when a usb device arrives (USB\\VID_1234)", "usb trigger");
    check(describe_trigger(3, 2, L"{ddaf516e-58c2-4866-9574-c3b615d42ea1}", {}) ==
              L"stops when the machine leaves a domain", "domain leave");

    bool unq = true;
    const auto svchost = resolve_binary(L"%SystemRoot%\\system32\\svchost.exe -k netsvcs -p", &unq);
    check(!svchost.empty() && !unq, "svchost resolves, not flagged");
    const auto quoted = resolve_binary(L"\"C:\\Windows\\System32\\svchost.exe\" -k x", &unq);
    check(!quoted.empty() && !unq, "quoted resolves");

    auto all = enumerate();
    check(all.has_value() && all->size() > 50, "enumerate");
    if (all) {
        std::map<std::uint32_t, int> hosts;
        int triggers = 0;
        for (const auto& s : *all) { if (s.pid) ++hosts[s.pid]; triggers += int(s.triggers.size()); }
        std::vector<std::uint32_t> shared;
        for (auto [p, n] : hosts) if (n > 1) shared.push_back(p);
        const auto tags = tagged_threads(shared);
        int named = 0;
        for (const auto& t : tags) if (!t.service.empty()) ++named;
        std::printf("services %zu, triggers %d, shared hosts %zu, threads %zu, tagged %d\n",
                    all->size(), triggers, shared.size(), tags.size(), named);
    }
    auto hist = scm_history(7);
    check(hist.has_value(), "scm history");
    if (hist) {
        int named = 0;
        for (const auto& e : *hist) if (!e.service.empty()) ++named;
        std::printf("scm events %zu, 7036 with key name %d\n", hist->size(), named);
    }
    std::printf(failures ? "%d failures\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
