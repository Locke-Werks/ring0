// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/task_parse.hpp"

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

// Task Scheduler 2.0 over COM, plus run history from the TaskScheduler
// Operational channel. Every entry point initializes COM for its own call
// (multithreaded apartment) and must run off the UI thread: enumeration and
// signature checks take seconds on a cold machine.

namespace ring0 {

struct TaskActionInfo {
    std::wstring type;          // "exec", "com", "email", "message"
    std::wstring raw_path;      // as written in the task
    std::wstring args;
    std::wstring workdir;
    std::wstring resolved;      // exe after quotes, environment and search path; COM server DLL
    std::wstring clsid;         // com only
    std::wstring com_data;
    bool exists = false;
    tasks::Signature signature = tasks::Signature::Unknown;
    std::wstring signer;
};

struct TaskTriggerInfo {
    tasks::TriggerSpec spec;
    std::wstring text;
    std::wstring lane;
};

struct TaskInfo {
    std::wstring path;          // full path, "\folder\name"
    std::wstring name;
    std::wstring folder;
    std::wstring author;
    std::wstring description;
    std::wstring source;
    std::wstring registered;    // registration date string as stored
    bool enabled = false;
    bool hidden = false;
    bool builtin = false;
    std::wstring state;         // "ready", "running", "disabled", "queued", "unknown"
    std::int64_t last_run_ms = 0;   // ms epoch, 0 = never
    std::int64_t next_run_ms = 0;
    std::uint32_t last_result = 0;
    std::wstring last_result_text;
    std::uint32_t missed_runs = 0;
    std::wstring user;          // principal user id or group
    std::wstring logon_type;
    bool highest = false;
    bool system = false;
    // settings
    bool allow_demand_start = true;
    bool start_when_available = false;
    bool no_start_on_batteries = false;
    bool wake_to_run = false;
    bool run_only_if_idle = false;
    std::wstring time_limit;    // ISO duration
    std::wstring multiple_instances;
    std::vector<TaskActionInfo> actions;
    std::vector<TaskTriggerInfo> triggers;
    std::vector<std::int64_t> run_times;  // next seven days, ms epoch
    std::vector<tasks::Finding> findings;
};

// Fast pass: everything but signatures, findings computed without them.
std::expected<std::vector<TaskInfo>, std::wstring> enumerate_tasks();
// Slow pass: Authenticode for action binaries, then findings again.
void apply_task_trust(std::vector<TaskInfo>& tasks);

std::expected<void, std::wstring> run_task(std::wstring_view path);
std::expected<void, std::wstring> stop_task(std::wstring_view path);
std::expected<void, std::wstring> set_task_enabled(std::wstring_view path, bool enabled);
std::expected<void, std::wstring> delete_task(std::wstring_view path);
std::expected<std::wstring, std::wstring> task_xml(std::wstring_view path);
// Registers xml as `name` in the root folder, creating or replacing it.
std::expected<void, std::wstring> import_task_xml(std::wstring_view name, std::wstring_view xml);

// The simple editor: one trigger replaces all of a task's triggers.
struct TriggerEdit {
    tasks::TriggerKind kind = tasks::TriggerKind::Daily;  // Time, Daily, Weekly, Boot, Logon
    std::wstring start;         // "YYYY-MM-DDTHH:MM:SS" local; time based only
    int interval = 1;           // days or weeks
    std::uint32_t days_of_week = 0;
};
std::expected<void, std::wstring> set_task_trigger(std::wstring_view path, const TriggerEdit& t);

struct NewTask {
    std::wstring name;          // may include folders: "\Tools\Backup"
    std::wstring exe;
    std::wstring args;
    TriggerEdit trigger;
    bool as_system = false;
    bool highest = false;
};
std::expected<void, std::wstring> create_task(const NewTask& t);

inline constexpr std::wstring_view kTaskChannel = L"Microsoft-Windows-TaskScheduler/Operational";

// True when this call turned the channel on, false when it already was.
std::expected<bool, std::wstring> ensure_task_history_enabled();
// Records from the last `days` days, oldest first.
std::expected<std::vector<tasks::HistEvent>, std::wstring> read_task_history(int days);

std::wstring system_message(std::uint32_t code);

} // namespace ring0
