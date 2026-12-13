// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

// Service Control Manager access: full configuration, cheap live status, control,
// reconfiguration, SCM history from the System log and per-thread service tags for
// splitting a shared svchost by service.

namespace ring0::svc {

using Result = std::expected<void, std::wstring>;

enum class Start : std::uint8_t { Boot, System, Auto, AutoDelayed, Manual, Disabled };

struct FailureAction {
    int type = 0;                 // SC_ACTION_TYPE: 0 none, 1 restart, 2 reboot, 3 run command
    std::uint32_t delay_ms = 0;
};

struct Status {
    std::wstring name;
    std::uint32_t state = 0;      // SERVICE_STOPPED .. SERVICE_PAUSED
    std::uint32_t pid = 0;
    std::uint32_t controls = 0;   // SERVICE_ACCEPT_* bits
    std::uint32_t win32_exit = 0;
    std::uint32_t service_exit = 0;
    std::uint32_t type = 0;
};

struct Info : Status {
    std::wstring display;
    std::wstring description;
    std::wstring command;         // ImagePath as configured, verbatim
    std::wstring binary;          // resolved executable, empty if it could not be found
    std::wstring service_dll;     // svchost-hosted services: the DLL that is the actual code
    std::wstring account;
    std::wstring group;
    Start start = Start::Manual;
    bool trigger_start = false;
    std::vector<std::wstring> triggers;     // plain words
    std::wstring sid_type;
    std::vector<std::wstring> privileges;
    std::vector<std::wstring> depends_on;   // groups carry a leading '+'
    std::uint32_t reset_period_s = 0;
    std::vector<FailureAction> failure_actions;
    std::wstring failure_command;
    bool failure_on_nonzero_exit = false;
    bool unquoted_spaces = false;           // the classic CreateProcess path hijack
    std::wstring writable_root;             // non-empty when the binary sits in a user-writable folder
};

// Everything, including QueryServiceConfig2 for each service. Slow (tens of ms per
// hundred services); call from a worker.
std::expected<std::vector<Info>, std::wstring> enumerate();
// State, pid and accepted controls only. Cheap enough to poll every second.
std::expected<std::vector<Status>, std::wstring> enumerate_status();

Result start(std::wstring_view name);
// Stops active dependents first, in the order the SCM lists them, and waits for each.
// `stopped` receives every service that was stopped, dependents first.
Result stop(std::wstring_view name, bool with_dependents, std::vector<std::wstring>* stopped = nullptr);
Result restart(std::wstring_view name);
Result pause(std::wstring_view name);
Result resume(std::wstring_view name);
Result set_start(std::wstring_view name, Start start);
Result set_failure_actions(std::wstring_view name, std::uint32_t reset_period_s,
                           const std::vector<FailureAction>& actions);
Result remove(std::wstring_view name);
// Names of every service that depends on `name`, directly or not. Active only if asked.
std::vector<std::wstring> dependents(std::wstring_view name, bool active_only);

// SCM entries from the System log: 7000, 7009, 7023, 7031, 7034, 7036.
struct ScmEvent {
    double time_ms = 0;                    // unix epoch
    int id = 0;
    std::vector<std::wstring> params;      // EventData values in order
    std::wstring service;                  // key name when the record carries it (7036 binary)
    int state_code = 0;                    // 7036: SERVICE_* state from the binary, else 0
};
std::expected<std::vector<ScmEvent>, std::wstring> scm_history(int days);

// One thread in a shared host and the service its tag names. Times are cumulative.
struct TaggedThread {
    std::uint32_t pid = 0;
    std::uint32_t tid = 0;
    std::uint32_t tag = 0;
    std::wstring service;                  // empty when the tag is 0 or unresolvable
    std::uint64_t cpu_100ns = 0;
};
// One thread snapshot covers every pid asked for. Threads whose TEB cannot be read
// are skipped rather than failing the whole host.
std::vector<TaggedThread> tagged_threads(const std::vector<std::uint32_t>& pids);

// ImagePath command line to the file it runs, the way CreateProcess would read it.
// Also reports whether an unquoted path with spaces made that reading ambiguous.
std::wstring resolve_binary(std::wstring_view command, bool* unquoted_spaces = nullptr);
// Plain words for a trigger, exposed for tests.
std::wstring describe_trigger(std::uint32_t type, std::uint32_t action, std::wstring_view subtype_guid,
                              const std::vector<std::wstring>& data);

} // namespace ring0::svc
