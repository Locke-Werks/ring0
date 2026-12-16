// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/services.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Service rows for the terminal view. No FTXUI here so a plain test exe covers it.

namespace ring0::tui {

struct SvcRow {
    std::wstring key;   // SCM key name, what the control calls take
    std::string name, display, state, start;
    std::uint32_t pid = 0;
};

enum class SvcOp { Start, Stop, Restart };

std::string state_name(std::uint32_t state);
std::string start_name(svc::Start s);

// Live status overrides the configured state and pid by name. The filter is a
// case-insensitive substring on key name or display name. Sorted by display.
std::vector<SvcRow> svc_rows(const std::vector<svc::Info>& cfg, const std::vector<svc::Status>& live,
                             std::string_view filter);

std::string svc_prompt(SvcOp op, const SvcRow& row, const std::vector<std::wstring>& running_dependents);

} // namespace ring0::tui
