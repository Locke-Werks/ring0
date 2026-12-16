// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/disks_parse.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// Disks, partitions and volumes through the Storage Management API
// (root\Microsoft\Windows\Storage over WMI), plus BitLocker state, pagefile
// placement and VHD/VHDX lifecycle through virtdisk.
//
// Every write names its disk by number and UniqueId and re-reads it before
// acting: disk numbers shift when a VHD or USB drive comes and goes, and a
// stale number must fail rather than land on a different disk. Partitions are
// named by byte offset, which survives renumbering. Dynamic disks are refused
// outright; the Storage API cannot manage LDM and a half-applied change there
// is worse than none. Every call is blocking and belongs on a worker thread.

namespace ring0::disks {

using Result = std::expected<void, std::wstring>;
using Progress = std::function<void(int percent)>;

struct Partition {
    std::uint32_t number = 0;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::wstring gpt_type;        // lower-case, no braces
    std::uint16_t mbr_type = 0;
    std::wstring guid;
    wchar_t letter = 0;
    std::vector<std::wstring> access_paths;   // letters, folder mounts and the volume GUID path
    bool is_system = false;
    bool is_boot = false;
    bool is_hidden = false;
    bool is_active = false;
    bool is_read_only = false;
    bool is_offline = false;
    bool no_default_letter = false;

    bool has_volume = false;
    std::wstring volume_path;     // \\?\Volume{...}\ key
    std::wstring label;
    std::wstring fs;
    std::uint64_t volume_size = 0;
    std::uint64_t volume_free = 0;
    std::uint32_t cluster = 0;
    std::uint16_t volume_health = 0;  // 0 healthy, 1 warning, 2 unhealthy
    int bitlocker = -1;           // -1 unknown/none, 0 off, 1 on, 2 locked
    int bitlocker_conversion = -1; // Win32_EncryptableVolume ConversionStatus
    bool pagefile = false;
};

struct Reliability {
    bool valid = false;
    int temperature = -1;         // celsius
    int temperature_max = -1;
    int wear = -1;                // percent of rated life used
    std::int64_t power_on_hours = -1;
    std::int64_t read_errors = -1;
    std::int64_t read_errors_uncorrected = -1;
    std::int64_t write_errors = -1;
    std::int64_t write_errors_uncorrected = -1;
    std::int64_t start_stop = -1;
    std::int64_t read_latency_max_ms = -1;
    std::int64_t write_latency_max_ms = -1;
};

struct Disk {
    std::uint32_t number = 0;
    std::wstring friendly;
    std::wstring model;
    std::wstring serial;
    std::wstring unique_id;
    std::wstring location;        // for a VHD, the backing file
    std::wstring firmware;
    std::uint64_t size = 0;
    std::uint64_t allocated = 0;
    std::uint64_t largest_free = 0;
    Style style = Style::Unknown;
    std::uint16_t bus_type = 0;
    std::uint16_t health = 0;
    std::uint16_t offline_reason = 0;
    std::uint16_t media_type = 0; // MSFT_PhysicalDisk: 3 hdd, 4 ssd, 5 scm
    std::uint32_t spindle = 0;
    std::uint32_t logical_sector = 512;
    std::uint32_t physical_sector = 512;
    bool offline = false;
    bool read_only = false;
    bool is_system = false;
    bool is_boot = false;
    bool boot_from_disk = false;
    bool dynamic = false;
    bool holds_pagefile = false;
    bool virtual_disk = false;
    std::vector<std::wstring> operational;
    Reliability reliability;
    std::vector<Partition> partitions;
};

std::expected<std::vector<Disk>, std::wstring> enumerate();

std::wstring bus_word(std::uint16_t bus);

// ---- writes -----------------------------------------------------------------

struct Target {
    std::uint32_t disk = 0;
    std::wstring unique_id;       // must match the disk now at that number
};

Result initialize(const Target& t, Style style);
Result convert(const Target& t, Style style);
// diskpart "clean": removes every partition. remove_oem also takes recovery and OEM partitions.
Result clean(const Target& t, bool remove_oem);
Result set_online(const Target& t, bool online);
Result set_read_only(const Target& t, bool read_only);

struct FormatSpec {
    std::wstring fs = L"NTFS";
    std::wstring label;
    std::uint32_t cluster = 0;    // 0: filesystem default
    bool full = false;            // full format zeroes every sector
};

struct CreateSpec {
    std::uint64_t size = 0;       // 0: all of the largest free extent
    std::uint64_t offset = 0;     // 0: wherever Windows puts it
    std::wstring gpt_type;        // empty: basic data
    std::uint16_t mbr_type = 0;   // 0: IFS
    wchar_t letter = 0;
    bool assign_letter = true;    // when letter is 0, take the next free one
    bool hidden = false;
    bool active = false;
    std::optional<FormatSpec> format;
};

// On success `created_offset` holds the new partition's offset.
Result create_partition(const Target& t, const CreateSpec& spec, const Progress& progress,
                        std::uint64_t* created_offset = nullptr);
Result format(const Target& t, std::uint64_t offset, const FormatSpec& spec, const Progress& progress);
Result delete_partition(const Target& t, std::uint64_t offset);
std::expected<SizeRange, std::wstring> supported_size(const Target& t, std::uint64_t offset);
Result resize(const Target& t, std::uint64_t offset, std::uint64_t new_size);
Result set_label(const Target& t, std::uint64_t offset, const std::wstring& label);
// letter 0 removes the current letter.
Result set_letter(const Target& t, std::uint64_t offset, wchar_t letter);
Result add_access_path(const Target& t, std::uint64_t offset, const std::wstring& path);
Result remove_access_path(const Target& t, std::uint64_t offset, const std::wstring& path);

struct PartitionAttributes {
    std::optional<bool> read_only;
    std::optional<bool> hidden;
    std::optional<bool> active;   // MBR only
    std::optional<bool> no_default_letter;
    std::optional<std::wstring> gpt_type;
    std::optional<std::uint16_t> mbr_type;
};
Result set_attributes(const Target& t, std::uint64_t offset, const PartitionAttributes& a);

// ---- virtual disks ----------------------------------------------------------

// Format (VHD or VHDX) follows the extension.
Result vhd_create(const std::wstring& path, std::uint64_t size, bool dynamic);
// Attached for the life of the system, not of this process.
Result vhd_attach(const std::wstring& path, bool read_only);
Result vhd_detach(const std::wstring& path);

} // namespace ring0::disks
