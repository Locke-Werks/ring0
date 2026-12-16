// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/model.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace ring0::tui {

namespace {

void append_cp(std::string& out, char32_t cp)
{
    if (cp < 0x80) {
        out.push_back(char(cp));
    } else if (cp < 0x800) {
        out.push_back(char(0xC0 | (cp >> 6)));
        out.push_back(char(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(char(0xE0 | (cp >> 12)));
        out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(char(0x80 | (cp & 0x3F)));
    }
}

// Dot bits for a column filled from the bottom, indexed by height 0..4.
constexpr unsigned kLeft[5]  = {0x00, 0x40, 0x44, 0x46, 0x47};
constexpr unsigned kRight[5] = {0x00, 0x80, 0xA0, 0xB0, 0xB8};

int height(float v, float max)
{
    if (!(max > 0) || !(v > 0)) return 0;
    const float f = std::min(v / max, 1.0f) * 4.0f;
    return std::clamp(int(std::lround(f)), 1, 4);
}

} // namespace

std::string utf8(std::wstring_view w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(std::size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string fit(std::string_view s, std::size_t cols)
{
    // Byte offset of the start of each code point, so a cut never lands inside one.
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < s.size(); ++i)
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) starts.push_back(i);
    if (starts.size() <= cols) return std::string(s);
    if (cols == 0) return {};
    std::string out(s.substr(0, starts[cols - 1]));
    out += "\xE2\x80\xA6";
    return out;
}

std::string bytes(std::uint64_t b)
{
    constexpr const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double v = double(b);
    int u = 0;
    while (v >= 1024.0 && u < 4) { v /= 1024.0; ++u; }
    char buf[48];
    if (u == 0) std::snprintf(buf, sizeof buf, "%llu B", static_cast<unsigned long long>(b));
    else if (u <= 2) std::snprintf(buf, sizeof buf, "%.1f %s", v, units[u]);
    else std::snprintf(buf, sizeof buf, "%.2f %s", v, units[u]);
    return buf;
}

std::string rate(float bps)
{
    if (!(bps > 0)) return "-";
    return bytes(std::uint64_t(bps)) + "/s";
}

std::string pct(float p)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f%%", double(p));
    return buf;
}

std::string sparkline(const std::vector<float>& v, float max, std::size_t cols)
{
    std::string out;
    const std::size_t want = cols * 2;
    const std::size_t have = std::min(v.size(), want);
    const std::size_t pad = want - have;          // empty samples on the left
    const float* src = v.data() + (v.size() - have);
    for (std::size_t c = 0; c < cols; ++c) {
        unsigned bits = 0;
        for (int side = 0; side < 2; ++side) {
            const std::size_t i = c * 2 + std::size_t(side);
            const int h = i < pad ? 0 : height(src[i - pad], max);
            bits |= side == 0 ? kLeft[h] : kRight[h];
        }
        append_cp(out, char32_t(0x2800 + bits));
    }
    return out;
}

} // namespace ring0::tui
