// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/snapshot.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ring0::tui {

enum class ProcSort { Cpu, Memory, Disk, Net, Gpu, Name, Pid };

// Cycles in declaration order, wrapping from Pid back to Cpu.
ProcSort next(ProcSort s);

struct ProcRow {
    std::uint32_t pid = 0;
    std::uint64_t create_time = 0;  // 100ns since 1601, tells a reused pid apart
    std::string name;
    float cpu = 0, gpu = 0, disk_bps = 0, net_bps = 0;
    std::uint64_t mem = 0;  // private_bytes
};

// Filter is a case-insensitive substring match on the name. Numeric sorts run
// descending, Name and Pid ascending, ties broken by pid.
std::vector<ProcRow> proc_rows(const Snapshot& s, ProcSort sort, std::string_view filter);

// 0 when there are no rows, else min(sel, rows - 1).
std::size_t clamp_selection(std::size_t sel, std::size_t rows);

// Index of the row holding pid, else min(fallback, rows - 1), else 0 when empty.
std::size_t index_of_pid(const std::vector<ProcRow>& rows, std::uint32_t pid, std::size_t fallback);

std::string end_prompt(const ProcRow& r);

// True when pid is in the snapshot and was created at create_time, i.e. it is
// still the process the user confirmed and not a later one reusing the pid.
bool same_process(const Snapshot& s, std::uint32_t pid, std::uint64_t create_time);

} // namespace ring0::tui
