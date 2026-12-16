// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Pure arithmetic and naming behind the disks view: partition layout with free
// gaps, alignment, shrink and extend plans clamped to what the volume reports it
// can do, format parameter checks, and partition type names. No Win32 here so it
// can be tested without touching a disk.

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <string>
#include <string_view>
#include <vector>

namespace ring0::disks {

inline constexpr std::uint64_t KiB = 1024ULL;
inline constexpr std::uint64_t MiB = 1024ULL * KiB;
inline constexpr std::uint64_t GiB = 1024ULL * MiB;

// Windows starts partitions on 1 MiB boundaries; anything finer is a hand-made
// layout and can straddle physical sectors on 4Kn and SSD erase blocks.
inline constexpr std::uint64_t kDefaultAlignment = 1 * MiB;

// Gaps below this are alignment slack, not space anyone can put a partition in.
inline constexpr std::uint64_t kMinUsableGap = 1 * MiB;

// MSFT_Disk reports a never-initialized disk as 0, not as the documented RAW (3).
enum class Style : std::uint16_t { Unknown = 0, Mbr = 1, Gpt = 2, Raw = 3 };
constexpr bool is_initialized(Style s) { return s == Style::Mbr || s == Style::Gpt; }

constexpr std::uint64_t align_down(std::uint64_t v, std::uint64_t a) { return a ? v - v % a : v; }
constexpr std::uint64_t align_up(std::uint64_t v, std::uint64_t a)
{
    if (!a || v % a == 0) return v;
    return v + (a - v % a);
}

// 4 KiB is the floor because 512e drives report 512 logical but write 4 KiB.
constexpr bool is_aligned(std::uint64_t offset, std::uint32_t physical_sector)
{
    const std::uint64_t a = std::max<std::uint64_t>(4096, physical_sector);
    return offset % a == 0;
}

// ---- layout -----------------------------------------------------------------

enum class SegKind : std::uint8_t { Partition, Free, Reserved };

struct Extent {
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    int index = -1;               // caller's partition index
};

struct Segment {
    SegKind kind = SegKind::Free;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    int index = -1;               // partition index for Partition segments
};

// Bytes at the front and back of the disk the partition table owns. GPT keeps
// a backup header and 128 entries at the end, 33 sectors in all.
constexpr std::uint64_t head_reserved(Style s, std::uint32_t logical_sector)
{
    if (s == Style::Gpt) return 34ULL * logical_sector;
    if (s == Style::Mbr) return logical_sector;
    return 0;
}
constexpr std::uint64_t tail_reserved(Style s, std::uint32_t logical_sector)
{
    return s == Style::Gpt ? 33ULL * logical_sector : 0;
}

// Sorted, gap-filled layout of the whole disk. Overlapping extents (an extended
// MBR container and its logical drives) are kept as listed; gaps are measured
// from the furthest end seen so far.
inline std::vector<Segment> build_layout(std::uint64_t disk_size, Style style, std::uint32_t logical_sector,
                                         std::vector<Extent> parts, std::uint64_t min_gap = kMinUsableGap)
{
    std::vector<Segment> out;
    if (disk_size == 0) return out;
    if (logical_sector == 0) logical_sector = 512;
    std::sort(parts.begin(), parts.end(), [](const Extent& a, const Extent& b) { return a.offset < b.offset; });

    const std::uint64_t head = std::min(disk_size, head_reserved(style, logical_sector));
    const std::uint64_t tail_len = std::min(disk_size - head, tail_reserved(style, logical_sector));
    const std::uint64_t usable_end = disk_size - tail_len;

    auto gap = [&](std::uint64_t from, std::uint64_t to) {
        if (to <= from) return;
        const std::uint64_t len = to - from;
        // Slack is folded into the reserved run so the bar has no hairline slivers.
        if (len < min_gap) {
            if (!out.empty() && out.back().kind == SegKind::Reserved && out.back().offset + out.back().size == from)
                out.back().size += len;
            else
                out.push_back({SegKind::Reserved, from, len, -1});
            return;
        }
        out.push_back({SegKind::Free, from, len, -1});
    };

    if (head) out.push_back({SegKind::Reserved, 0, head, -1});
    std::uint64_t cursor = head;
    for (const auto& p : parts) {
        if (p.size == 0) continue;
        const std::uint64_t start = std::min(p.offset, disk_size);
        const std::uint64_t end = std::min(p.offset + p.size, disk_size);
        if (start > cursor) gap(cursor, std::min(start, usable_end));
        out.push_back({SegKind::Partition, start, end - start, p.index});
        cursor = std::max(cursor, end);
    }
    if (cursor < usable_end) gap(cursor, usable_end);
    if (tail_len) out.push_back({SegKind::Reserved, usable_end, tail_len, -1});
    return out;
}

// Largest stretch a new partition could go in, after alignment eats the front.
inline Segment largest_free(const std::vector<Segment>& layout, std::uint64_t alignment = kDefaultAlignment)
{
    Segment best{SegKind::Free, 0, 0, -1};
    for (const auto& s : layout) {
        if (s.kind != SegKind::Free) continue;
        const std::uint64_t start = align_up(s.offset, alignment);
        const std::uint64_t end = s.offset + s.size;
        if (start >= end) continue;
        const std::uint64_t usable = align_down(end - start, alignment);
        if (usable > best.size) best = {SegKind::Free, start, usable, -1};
    }
    return best;
}

// ---- resize -----------------------------------------------------------------

struct SizeRange {
    std::uint64_t min = 0;        // MSFT_Partition.GetSupportedSize SizeMin
    std::uint64_t max = 0;        // SizeMax
};

struct ResizePlan {
    bool ok = false;
    std::uint64_t new_size = 0;
    std::uint64_t delta = 0;      // bytes freed by a shrink or added by an extend
    std::wstring_view why;        // set when !ok
};

constexpr std::uint64_t max_shrink(std::uint64_t current, SizeRange r)
{
    return current > r.min ? current - r.min : 0;
}
constexpr std::uint64_t max_extend(std::uint64_t current, SizeRange r)
{
    return r.max > current ? r.max - current : 0;
}

// Rounds so the freed space starts on an alignment boundary; never below what
// the filesystem said it can give back.
inline ResizePlan plan_shrink(std::uint64_t current, SizeRange r, std::uint64_t shrink_by,
                              std::uint64_t alignment = kDefaultAlignment)
{
    if (shrink_by == 0) return {false, current, 0, L"nothing to shrink"};
    if (r.min == 0 || r.min > current) return {false, current, 0, L"the volume reported no shrinkable space"};
    if (shrink_by > max_shrink(current, r)) shrink_by = max_shrink(current, r);
    std::uint64_t target = align_down(current - shrink_by, alignment);
    if (target < r.min) target = align_up(r.min, alignment);
    if (target >= current) return {false, current, 0, L"less than one alignment unit can be freed"};
    return {true, target, current - target, {}};
}

inline ResizePlan plan_extend(std::uint64_t current, SizeRange r, std::uint64_t grow_by,
                              std::uint64_t alignment = kDefaultAlignment)
{
    if (grow_by == 0) return {false, current, 0, L"nothing to extend"};
    if (r.max <= current) return {false, current, 0, L"no unallocated space directly after this partition"};
    std::uint64_t target = std::min(r.max, current + grow_by);
    // Only round down when that still grows; the tail of a disk is rarely aligned.
    if (const std::uint64_t a = align_down(target, alignment); a > current) target = a;
    if (target <= current) return {false, current, 0, L"less than one alignment unit can be added"};
    return {true, target, target - current, {}};
}

// ---- format -----------------------------------------------------------------

enum class Fs : std::uint8_t { Unknown, Ntfs, Refs, ExFat, Fat32 };

inline Fs parse_fs(std::wstring_view s)
{
    std::wstring u(s);
    for (auto& c : u) c = wchar_t(std::towupper(c));
    if (u == L"NTFS") return Fs::Ntfs;
    if (u == L"REFS") return Fs::Refs;
    if (u == L"EXFAT") return Fs::ExFat;
    if (u == L"FAT32") return Fs::Fat32;
    return Fs::Unknown;
}

constexpr bool is_pow2(std::uint64_t v) { return v && (v & (v - 1)) == 0; }

// Allocation unit sizes format.exe accepts per filesystem; 0 lets it pick.
inline std::vector<std::uint32_t> cluster_sizes(Fs fs)
{
    std::uint32_t lo = 512, hi = 0;
    switch (fs) {
    case Fs::Ntfs: hi = 2u * 1024 * 1024; break;
    case Fs::Refs: return {4096, 65536};
    case Fs::ExFat: hi = 32u * 1024 * 1024; break;
    case Fs::Fat32: hi = 64u * 1024; break;
    default: return {};
    }
    std::vector<std::uint32_t> out;
    for (std::uint64_t c = lo; c <= hi; c *= 2) out.push_back(std::uint32_t(c));
    return out;
}

inline std::size_t label_limit(Fs fs) { return (fs == Fs::Fat32 || fs == Fs::ExFat) ? 11 : 32; }

// Empty when the format can be attempted. Keeps to limits Windows enforces
// itself, so a pass here means the request is at least well formed.
inline std::wstring check_format(Fs fs, std::uint64_t volume_size, std::uint32_t cluster, std::wstring_view label)
{
    if (fs == Fs::Unknown) return L"unknown filesystem";
    if (cluster) {
        const auto ok = cluster_sizes(fs);
        if (std::find(ok.begin(), ok.end(), cluster) == ok.end()) return L"allocation unit size not valid for this filesystem";
    }
    if (label.size() > label_limit(fs)) return L"label too long for this filesystem";
    for (wchar_t c : label) {
        if (c < 0x20) return L"label has a control character";
        if (fs == Fs::Fat32 || fs == Fs::ExFat) {
            if (std::wstring_view(L"*?/\\|,;:+=<>[]\"").find(c) != std::wstring_view::npos)
                return L"label has a character FAT does not allow";
        }
    }
    // Windows refuses to format FAT32 above 32 GiB, and FAT32 needs at least
    // 65525 clusters or it is FAT16 by definition.
    if (fs == Fs::Fat32) {
        if (volume_size > 32 * GiB) return L"windows cannot format FAT32 above 32 GB; use exFAT";
        const std::uint64_t c = cluster ? cluster : 512;
        if (volume_size / c < 65525) return L"too small for FAT32 at this allocation unit size";
    }
    if (fs == Fs::Ntfs && cluster && volume_size / cluster > 0xFFFFFFFFULL)
        return L"too many clusters for NTFS; pick a larger allocation unit";
    return {};
}

// ---- partition types --------------------------------------------------------

inline std::wstring lower(std::wstring_view s)
{
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s) if (c != L'{' && c != L'}') out.push_back(wchar_t(std::towlower(c)));
    return out;
}

namespace gpt {
inline constexpr std::wstring_view esp = L"c12a7328-f81f-11d2-ba4b-00a0c93ec93b";
inline constexpr std::wstring_view msr = L"e3c9e316-0b5c-4db8-817d-f92df00215ae";
inline constexpr std::wstring_view basic = L"ebd0a0a2-b9e5-4433-87c0-68b6b72699c7";
inline constexpr std::wstring_view recovery = L"de94bba4-06d1-4d40-a16a-bfd50179d6ac";
inline constexpr std::wstring_view ldm_meta = L"5808c8aa-7e8f-42e0-85d2-e1e90434cfb3";
inline constexpr std::wstring_view ldm_data = L"af9b60a0-1431-4f62-bc68-3311714a69ad";
inline constexpr std::wstring_view spaces = L"e75caf8f-f680-4cee-afa3-b001e56efc2d";
} // namespace gpt

struct TypeName {
    std::wstring_view guid;
    std::wstring_view name;
};

inline constexpr TypeName kGptTypes[] = {
    {gpt::esp, L"efi system"},
    {gpt::msr, L"microsoft reserved"},
    {gpt::basic, L"basic data"},
    {gpt::recovery, L"recovery"},
    {gpt::ldm_meta, L"dynamic metadata"},
    {gpt::ldm_data, L"dynamic data"},
    {gpt::spaces, L"storage spaces"},
    {L"558d43c5-a1ac-43c0-aac8-d1472b2923d1", L"storage replica"},
    {L"db97dba9-0840-4bae-97f0-ffb9a327c7e1", L"cluster metadata"},
    {L"21686148-6449-6e6f-744e-656564454649", L"bios boot"},
    {L"0fc63daf-8483-4772-8e79-3d69d8477de4", L"linux filesystem"},
    {L"0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", L"linux swap"},
    {L"e6d6d379-f507-44c2-a23c-238f2a3df928", L"linux lvm"},
    {L"a19d880f-05fc-4d3b-a006-743f0f84911e", L"linux raid"},
    {L"4f68bce3-e8cd-4db1-96e7-fbcaf984b709", L"linux root (x86-64)"},
    {L"933ac7e1-2eb4-4f13-b844-0e14e2aef915", L"linux home"},
    {L"48465300-0000-11aa-aa11-00306543ecac", L"apple hfs+"},
    {L"7c3457ef-0000-11aa-aa11-00306543ecac", L"apple apfs"},
    {L"516e7cb4-6ecf-11d6-8ff8-00022d09712b", L"freebsd ufs"},
};

inline std::wstring gpt_type_name(std::wstring_view guid)
{
    if (guid.empty()) return {};
    const std::wstring g = lower(guid);
    for (const auto& t : kGptTypes) if (g == t.guid) return std::wstring(t.name);
    return L"unknown (" + g + L")";
}

inline std::wstring mbr_type_name(std::uint16_t t)
{
    switch (t) {
    case 0x00: return {};
    case 0x01: return L"fat12";
    case 0x04: case 0x06: case 0x0E: return L"fat16";
    case 0x05: case 0x0F: return L"extended";
    case 0x07: return L"ntfs / exfat / refs";
    case 0x0B: case 0x0C: return L"fat32";
    case 0x12: return L"oem / diagnostics";
    case 0x27: return L"recovery";
    case 0x42: return L"dynamic data";
    case 0x82: return L"linux swap";
    case 0x83: return L"linux";
    case 0x8E: return L"linux lvm";
    case 0xEE: return L"gpt protective";
    case 0xEF: return L"efi system";
    default: {
        static constexpr wchar_t hex[] = L"0123456789abcdef";
        std::wstring s = L"type 0x";
        s += hex[(t >> 4) & 0xF];
        s += hex[t & 0xF];
        return s;
    }
    }
}

// The partitions Disk Management hides or greys out, and why.
enum class Role : std::uint8_t { Data, Esp, Msr, Recovery, Dynamic, Oem, Extended, Other };

inline Role partition_role(Style style, std::wstring_view gpt_type, std::uint16_t mbr_type)
{
    if (style == Style::Gpt) {
        const std::wstring g = lower(gpt_type);
        if (g == gpt::esp) return Role::Esp;
        if (g == gpt::msr) return Role::Msr;
        if (g == gpt::recovery) return Role::Recovery;
        if (g == gpt::ldm_meta || g == gpt::ldm_data) return Role::Dynamic;
        if (g == gpt::basic) return Role::Data;
        return Role::Other;
    }
    switch (mbr_type) {
    case 0x42: return Role::Dynamic;
    case 0x27: return Role::Recovery;
    case 0x12: return Role::Oem;
    case 0xEF: return Role::Esp;
    case 0x05: case 0x0F: return Role::Extended;
    default: return Role::Data;
    }
}

inline std::wstring_view role_word(Role r)
{
    switch (r) {
    case Role::Data: return L"data";
    case Role::Esp: return L"efi system";
    case Role::Msr: return L"reserved";
    case Role::Recovery: return L"recovery";
    case Role::Dynamic: return L"dynamic";
    case Role::Oem: return L"oem";
    case Role::Extended: return L"extended";
    default: return L"other";
    }
}

// ---- guards -----------------------------------------------------------------

// A disk that would take the running system with it. Writes to one need a
// second, typed confirmation.
constexpr bool is_critical(bool is_system, bool is_boot, bool boot_from_disk, bool holds_pagefile)
{
    return is_system || is_boot || boot_from_disk || holds_pagefile;
}

// MBR caps: four primaries and 2 TiB addressable at 512-byte sectors.
constexpr std::uint64_t mbr_limit(std::uint32_t logical_sector)
{
    return 0xFFFFFFFFULL * (logical_sector ? logical_sector : 512);
}

inline std::wstring check_convert(Style from, Style to, std::size_t partitions, std::uint64_t disk_size,
                                  std::uint32_t logical_sector)
{
    if (from == to) return L"disk already uses this partition style";
    if (from == Style::Raw || from == Style::Unknown) return L"disk is not initialized; initialize it instead";
    if (partitions) return L"windows converts only empty disks; delete every partition first";
    if (to == Style::Mbr && disk_size > mbr_limit(logical_sector))
        return L"disk is larger than MBR can address";
    return {};
}

// ---- WQL / paths ------------------------------------------------------------

// WQL string literals take backslash escapes, so access paths and volume GUID
// paths need both escaped before they go in a WHERE clause.
inline std::wstring wql_escape(std::wstring_view s)
{
    std::wstring out;
    out.reserve(s.size() + 8);
    for (wchar_t c : s) {
        if (c == L'\\' || c == L'\'' || c == L'"') out.push_back(L'\\');
        out.push_back(c);
    }
    return out;
}

constexpr bool valid_letter(wchar_t c)
{
    // A and B stay reserved for floppy drives by convention and by mountmgr.
    return (c >= L'C' && c <= L'Z') || (c >= L'c' && c <= L'z');
}

// "D:\", "d:", "D" all mean drive D; anything else is a folder mount path.
inline wchar_t letter_of(std::wstring_view path)
{
    if (path.size() >= 1 && path.size() <= 3 && std::iswalpha(path[0]) &&
        (path.size() == 1 || path[1] == L':') && (path.size() < 3 || path[2] == L'\\'))
        return wchar_t(std::towupper(path[0]));
    return 0;
}

inline bool is_volume_guid_path(std::wstring_view p)
{
    return p.starts_with(L"\\\\?\\Volume{") || p.starts_with(L"\\\\?\\volume{");
}

} // namespace ring0::disks
