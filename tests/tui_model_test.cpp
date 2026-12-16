// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/model.hpp"

#include <cstdio>

using namespace ring0::tui;

static int failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL %s\n", what); ++failures; }
}

int main()
{
    check(bytes(0) == "0 B", "bytes 0");
    check(bytes(1024) == "1.0 KB", "bytes KB");
    check(bytes(536870912) == "512.0 MB", "bytes MB");
    check(bytes(1610612736) == "1.50 GB", "bytes GB");

    check(rate(0) == "-", "rate zero");
    check(rate(2048) == "2.0 KB/s", "rate KB");
    check(pct(12.34f) == "12.3%", "pct");

    check(utf8(L"caf\x00e9") =="caf\xc3\xa9", "utf8");
    check(fit("caf\xc3\xa9x", 4) == "caf\xe2\x80\xa6", "fit never splits e-acute");
    check(fit("abc", 5) == "abc", "fit short");
    check(fit("abc", 0).empty(), "fit zero");

    check(sparkline({}, 1, 3) == "\xe2\xa0\x80\xe2\xa0\x80\xe2\xa0\x80", "sparkline empty");
    check(sparkline({1, 1}, 1, 1) == "\xe2\xa3\xbf", "sparkline full");
    check(sparkline({0, 1}, 1, 1) == "\xe2\xa2\xb8", "sparkline right only");

    if (failures == 0) std::printf("tui_model ok\n");
    return failures ? 1 : 0;
}
