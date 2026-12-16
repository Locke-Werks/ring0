// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Pure data shaping for ring0-tui. Nothing here includes FTXUI so a plain test
// exe can cover it.

namespace ring0::tui {

std::string utf8(std::wstring_view w);

// Truncates on a code point boundary to at most `cols` code points, ending in
// an ellipsis when something was cut.
std::string fit(std::string_view s, std::size_t cols);

std::string bytes(std::uint64_t b);
std::string rate(float bps);
std::string pct(float p);

// Braille graph, two samples per cell, four dot rows per sample, newest at the
// right edge, left-padded with empty cells.
std::string sparkline(const std::vector<float>& v, float max, std::size_t cols);

} // namespace ring0::tui
