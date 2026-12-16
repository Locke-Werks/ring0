// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/power_parse.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

// The whole power configuration: every scheme, subgroup and setting including
// the ones the stock panel hides, plan management, power mode overlays, sleep
// and hibernate state, wake sources, outstanding power requests and battery
// health. Writes need an elevated token, which ring0 normally runs with.

namespace ring0::power {

using Result = std::expected<void, std::wstring>;

struct Scheme {
    Guid id{};
    std::wstring name;
    std::wstring description;
    bool active = false;
};

struct Setting {
    Guid subgroup{};
    Guid id{};
    std::wstring name;
    std::wstring description;
    bool hidden = false;          // ATTRIBUTE_HIDE
    ValueShape shape;
    std::uint32_t ac = 0;
    std::uint32_t dc = 0;
    bool has_value = false;       // the scheme carries a value for it
};

struct Subgroup {
    Guid id{};
    std::wstring name;
    std::wstring description;
    bool hidden = false;
    std::vector<Setting> settings;
};

std::vector<Scheme> schemes();
std::optional<Guid> active_scheme();
// Every subgroup and setting of a scheme, hidden ones included.
std::vector<Subgroup> tree(const Guid& scheme);

// Writes one value and re-applies the scheme when it is the active one, since
// the active scheme only picks up changes when it is set again.
Result write_value(const Guid& scheme, const Guid& subgroup, const Guid& setting, bool ac, std::uint32_t value);
Result set_hidden(const Guid& subgroup, const Guid& setting, bool hidden);

Result set_active(const Guid& scheme);
std::expected<Guid, std::wstring> duplicate(const Guid& source, const std::wstring& name);
Result rename(const Guid& scheme, const std::wstring& name);
Result remove(const Guid& scheme);
std::expected<Guid, std::wstring> import_scheme(const std::wstring& path);
Result export_scheme(const Guid& scheme, const std::wstring& path);

// Power mode slider. Not every plan accepts an overlay; Windows applies them
// over Balanced and ignores them elsewhere on most machines.
Overlay overlay();
bool overlay_supported();
Result set_overlay(Overlay o);

struct System {
    bool hibernate_enabled = false;   // a hiberfile exists
    std::wstring hiberfile_type;      // "full", "reduced" or "" when unset
    bool fast_startup = false;        // HiberbootEnabled
    bool modern_standby = false;      // S0 low power idle (AoAc)
    bool lid_present = false;
    bool on_ac = true;
    std::vector<SleepState> sleep_states;
};
System system_state();
Result set_hibernate(bool on);
Result set_hiberfile_type(bool full);
Result set_fast_startup(bool on);

struct WakeDevice {
    std::wstring name;
    bool armed = false;
};
std::vector<WakeDevice> wake_devices();
Result set_wake_armed(const std::wstring& device, bool armed);

std::expected<std::vector<WakeTimer>, std::wstring> wake_timers();
std::expected<std::vector<KeyValue>, std::wstring> last_wake();
std::expected<std::vector<Request>, std::wstring> requests();

struct Battery {
    std::wstring name;
    std::wstring manufacturer;
    std::wstring chemistry;
    bool relative = false;            // capacities are percent, not mWh
    std::uint32_t design_mwh = kUnknownCapacity;
    std::uint32_t full_mwh = kUnknownCapacity;
    std::uint32_t remaining_mwh = kUnknownCapacity;
    std::uint32_t cycles = 0;
    std::int32_t rate_mw = 0;         // negative while discharging
    std::uint32_t voltage_mv = 0;
    bool charging = false;
    bool on_line = false;
};
std::vector<Battery> batteries();

} // namespace ring0::power
