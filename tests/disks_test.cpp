// SPDX-License-Identifier: GPL-3.0-or-later
// Pure checks for core/disks_parse, a read-only enumeration pass, and an opt-in
// write pass against a throwaway VHDX. The write pass runs only when
// RING0_DISKS_VHD_DIR names a directory, and every write in it first proves the
// target disk is backed by the file this test created.
#include "core/disks.hpp"
#include "core/elevate.hpp"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace ring0::disks;

static int failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL %s\n", what); ++failures; }
}

static void parse_tests()
{
    check(align_up(1, MiB) == MiB && align_up(MiB, MiB) == MiB && align_down(MiB + 5, MiB) == MiB, "align");
    check(align_up(7, 0) == 7, "align by zero is identity");
    check(is_aligned(MiB, 512) && is_aligned(MiB, 4096) && !is_aligned(32256, 512), "is_aligned 63-sector start");

    // A stock Windows GPT disk: ESP, MSR, C:, recovery, then 10 GiB free.
    const std::uint64_t disk = 500 * GiB;
    std::vector<Extent> parts = {
        {1 * MiB, 100 * MiB, 0},
        {101 * MiB, 16 * MiB, 1},
        {117 * MiB, 400 * GiB, 2},
        {117 * MiB + 400 * GiB, 700 * MiB, 3},
    };
    auto lay = build_layout(disk, Style::Gpt, 512, parts);
    int nparts = 0, nfree = 0;
    std::uint64_t total = 0;
    for (const auto& s : lay) {
        total += s.size;
        nparts += s.kind == SegKind::Partition;
        nfree += s.kind == SegKind::Free;
    }
    check(total == disk, "layout covers the disk exactly");
    check(nparts == 4, "layout keeps every partition");
    check(nfree == 1, "layout finds the tail gap and folds the head slack");
    check(lay.front().kind == SegKind::Reserved && lay.front().size == MiB, "head reserved plus slack is 1 MiB");
    check(lay.back().kind == SegKind::Reserved && lay.back().size == 33 * 512, "gpt backup at the tail");
    for (std::size_t i = 1; i < lay.size(); ++i)
        check(lay[i].offset == lay[i - 1].offset + lay[i - 1].size, "layout is contiguous");
    const auto big = largest_free(lay);
    check(big.offset % MiB == 0 && big.size % MiB == 0 && big.size > 98 * GiB, "largest free aligned");

    // Unsorted input and a gap in the middle.
    auto lay2 = build_layout(10 * GiB, Style::Mbr, 512, {{5 * GiB, 1 * GiB, 1}, {1 * MiB, 1 * GiB, 0}});
    check(lay2.size() == 5 && lay2[1].index == 0 && lay2[2].kind == SegKind::Free && lay2[3].index == 1,
          "mbr layout sorts and gaps");
    check(build_layout(0, Style::Gpt, 512, {}).empty(), "empty disk");
    auto raw = build_layout(8 * GiB, Style::Raw, 512, {});
    check(raw.size() == 1 && raw[0].kind == SegKind::Free && raw[0].size == 8 * GiB, "raw disk is one free run");

    // Shrink: 100 GiB volume that can drop to 40 GiB.
    const SizeRange r{40 * GiB, 100 * GiB};
    check(max_shrink(100 * GiB, r) == 60 * GiB, "max shrink");
    auto sp = plan_shrink(100 * GiB, r, 10 * GiB + 123);
    check(sp.ok && sp.new_size % MiB == 0 && sp.new_size >= r.min && sp.delta >= 10 * GiB, "shrink rounds to free at least what was asked");
    sp = plan_shrink(100 * GiB, r, 500 * GiB);
    check(sp.ok && sp.new_size == 40 * GiB, "shrink clamps to SizeMin");
    sp = plan_shrink(100 * GiB, {40 * GiB + 1, 100 * GiB}, 500 * GiB);
    check(sp.ok && sp.new_size == 40 * GiB + MiB, "shrink never goes below an unaligned SizeMin");
    check(!plan_shrink(100 * GiB, {100 * GiB, 100 * GiB}, GiB).ok, "nothing shrinkable");
    check(!plan_shrink(100 * GiB, r, 0).ok, "zero shrink");
    check(!plan_shrink(100 * GiB, {0, 0}, GiB).ok, "no range reported");

    // Extend: 20 GiB of free space after the partition, tail unaligned.
    const SizeRange e{40 * GiB, 120 * GiB + 4096};
    check(max_extend(100 * GiB, e) == 20 * GiB + 4096, "max extend");
    auto ep = plan_extend(100 * GiB, e, 5 * GiB);
    check(ep.ok && ep.new_size == 105 * GiB, "extend by amount");
    ep = plan_extend(100 * GiB, e, 999 * GiB);
    check(ep.ok && ep.new_size == 120 * GiB, "extend to max rounds the unaligned tail away");
    ep = plan_extend(100 * GiB, {0, 100 * GiB + 4096}, GiB);
    check(ep.ok && ep.new_size == 100 * GiB + 4096, "a sub-MiB extend still takes what is there");
    check(!plan_extend(100 * GiB, {0, 100 * GiB}, GiB).ok, "nothing to extend into");

    // Format checks.
    check(parse_fs(L"ntfs") == Fs::Ntfs && parse_fs(L"exFAT") == Fs::ExFat && parse_fs(L"zfs") == Fs::Unknown, "parse fs");
    check(check_format(Fs::Ntfs, 100 * GiB, 4096, L"data").empty(), "ntfs ok");
    check(!check_format(Fs::Ntfs, 100 * GiB, 3000, L"").empty(), "bad cluster");
    check(!check_format(Fs::Refs, 100 * GiB, 8192, L"").empty(), "refs cluster");
    check(check_format(Fs::Refs, 100 * GiB, 65536, L"").empty(), "refs 64k");
    check(!check_format(Fs::Fat32, 64 * GiB, 0, L"").empty(), "fat32 over 32 GiB");
    check(check_format(Fs::Fat32, 8 * GiB, 4096, L"USB").empty(), "fat32 ok");
    check(!check_format(Fs::Fat32, 8 * MiB, 0, L"").empty(), "fat32 too small");
    check(!check_format(Fs::Fat32, 8 * GiB, 0, L"TWELVECHARSX").empty(), "fat label length");
    check(!check_format(Fs::ExFat, 8 * GiB, 0, L"A:B").empty(), "fat label chars");
    check(check_format(Fs::Ntfs, 8 * GiB, 0, L"A:B").empty(), "ntfs allows colon");
    check(!check_format(Fs::Ntfs, 64ULL * 1024 * GiB, 512, L"").empty(), "ntfs cluster count limit");
    check(cluster_sizes(Fs::Ntfs).size() == 13 && cluster_sizes(Fs::Ntfs).back() == 2u * 1024 * 1024, "ntfs cluster list");
    check(cluster_sizes(Fs::Unknown).empty(), "unknown fs has no clusters");

    // Types.
    check(gpt_type_name(L"{C12A7328-F81F-11D2-BA4B-00A0C93EC93B}") == L"efi system", "esp name");
    check(gpt_type_name(L"de94bba4-06d1-4d40-a16a-bfd50179d6ac") == L"recovery", "recovery name");
    check(gpt_type_name(L"{00000000-1111-2222-3333-444444444444}").starts_with(L"unknown"), "unknown gpt");
    check(gpt_type_name(L"").empty(), "no gpt type");
    check(mbr_type_name(0x07) == L"ntfs / exfat / refs" && mbr_type_name(0xAB) == L"type 0xab", "mbr names");
    check(partition_role(Style::Gpt, L"{E3C9E316-0B5C-4DB8-817D-F92DF00215AE}", 0) == Role::Msr, "msr role");
    check(partition_role(Style::Gpt, L"af9b60a0-1431-4f62-bc68-3311714a69ad", 0) == Role::Dynamic, "ldm role");
    check(partition_role(Style::Mbr, L"", 0x42) == Role::Dynamic, "mbr dynamic");
    check(partition_role(Style::Mbr, L"", 0x27) == Role::Recovery, "mbr recovery");
    check(partition_role(Style::Mbr, L"", 0x0F) == Role::Extended, "mbr extended");

    // Guards.
    check(is_critical(false, false, false, true) && !is_critical(false, false, false, false), "critical");
    check(check_convert(Style::Gpt, Style::Mbr, 0, GiB, 512).empty(), "convert empty");
    check(!check_convert(Style::Gpt, Style::Mbr, 2, GiB, 512).empty(), "convert with partitions");
    check(!check_convert(Style::Gpt, Style::Mbr, 0, 3 * 1024 * GiB, 512).empty(), "mbr too large at 512");
    check(check_convert(Style::Gpt, Style::Mbr, 0, 3 * 1024 * GiB, 4096).empty(), "mbr fits 3 TiB at 4Kn");
    check(!check_convert(Style::Raw, Style::Gpt, 0, GiB, 512).empty(), "raw needs initialize");
    check(!check_convert(Style::Gpt, Style::Gpt, 0, GiB, 512).empty(), "same style");

    // Strings.
    check(wql_escape(L"\\\\?\\Volume{x}\\") == L"\\\\\\\\?\\\\Volume{x}\\\\", "wql escape backslashes");
    check(wql_escape(L"a'b") == L"a\\'b", "wql escape quote");
    check(letter_of(L"d:\\") == L'D' && letter_of(L"E:") == L'E' && letter_of(L"f") == L'F', "letter_of");
    check(letter_of(L"C:\\mnt\\x") == 0 && letter_of(L"") == 0 && letter_of(L"ab") == 0, "letter_of folder");
    check(valid_letter(L'C') && valid_letter(L'z') && !valid_letter(L'A') && !valid_letter(L'1'), "valid_letter");
    check(is_volume_guid_path(L"\\\\?\\Volume{1234}\\") && !is_volume_guid_path(L"C:\\"), "volume guid path");
}

static void read_tests()
{
    auto all = enumerate();
    check(all.has_value(), "enumerate");
    if (!all) { std::wprintf(L"  %ls\n", all.error().c_str()); return; }
    int critical = 0, parts = 0, vols = 0, rel = 0;
    for (const auto& d : *all) {
        critical += is_critical(d.is_system, d.is_boot, d.boot_from_disk, d.holds_pagefile);
        rel += d.reliability.valid;
        for (const auto& p : d.partitions) { ++parts; vols += p.has_volume; }
        std::vector<Extent> ex;
        for (std::size_t i = 0; i < d.partitions.size(); ++i)
            ex.push_back({d.partitions[i].offset, d.partitions[i].size, int(i)});
        std::uint64_t total = 0;
        for (const auto& s : build_layout(d.size, d.style, d.logical_sector, ex)) total += s.size;
        check(d.size == 0 || total == d.size, "live layout covers the disk");
    }
    check(all->empty() || critical >= 1, "some disk holds the running system");
    std::printf("disks %zu, partitions %d, volumes %d, critical %d, reliability %d\n", all->size(), parts, vols, critical, rel);
}

// Everything below touches only the disk whose Location is our own file.
static const Disk* ours(const std::vector<Disk>& all, const std::wstring& file)
{
    for (const auto& d : all)
        if (d.virtual_disk && _wcsicmp(d.location.c_str(), file.c_str()) == 0) return &d;
    return nullptr;
}

static bool refind(const std::wstring& file, Disk& out)
{
    for (int i = 0; i < 40; ++i) {
        auto all = enumerate();
        if (all) {
            if (const Disk* d = ours(*all, file)) { out = *d; return true; }
        }
        Sleep(250);
    }
    return false;
}

#define STEP(expr, what)                                                                             \
    do {                                                                                             \
        auto r_ = (expr);                                                                            \
        check(r_.has_value(), what);                                                                 \
        if (!r_) std::wprintf(L"  %ls\n", r_.error().c_str());                                       \
    } while (0)

static void vhd_tests(const std::wstring& dir)
{
    if (!ring0::elevate::is_elevated()) { std::printf("vhd pass skipped: not elevated\n"); return; }
    const std::wstring file = dir + L"\\ring0-disks-test.vhdx";
    DeleteFileW(file.c_str());
    STEP(vhd_create(file, 256 * MiB, true), "vhd create");
    STEP(vhd_attach(file, false), "vhd attach");
    Disk d;
    if (!refind(file, d)) { check(false, "attached vhd appears as a disk"); (void)vhd_detach(file); DeleteFileW(file.c_str()); return; }
    check(!is_critical(d.is_system, d.is_boot, d.boot_from_disk, d.holds_pagefile), "test disk is not critical");
    std::printf("test disk %u, style %u, %llu bytes\n", d.number, unsigned(d.style), static_cast<unsigned long long>(d.size));
    Target t{d.number, d.unique_id};

    if (!is_initialized(d.style)) STEP(initialize(t, Style::Gpt), "initialize gpt");
    refind(file, d);
    t = {d.number, d.unique_id};
    check(d.style == Style::Gpt, "disk is gpt");

    // A wrong identity must be refused before anything is touched.
    check(!set_read_only({d.number, L"not-this-disk"}, true).has_value(), "stale identity refused");

    std::uint64_t offset = 0;
    int last_pct = -1;
    CreateSpec cs;
    cs.size = 128 * MiB;
    cs.assign_letter = false;
    cs.format = FormatSpec{L"NTFS", L"ring0test", 4096, false};
    STEP(create_partition(t, cs, [&](int p) { last_pct = p; }, &offset), "create + format");
    check(offset != 0, "created offset reported");
    std::printf("created at %llu, last progress %d\n", static_cast<unsigned long long>(offset), last_pct);

    refind(file, d);
    const Partition* p = nullptr;
    for (const auto& x : d.partitions) if (x.offset == offset) p = &x;
    check(p && p->has_volume && p->fs == L"NTFS" && p->label == L"ring0test", "volume formatted and labeled");

    STEP(set_label(t, offset, L"renamed"), "set label");
    auto range = supported_size(t, offset);
    check(range.has_value(), "supported size");
    if (range) {
        std::printf("supported %llu .. %llu\n", static_cast<unsigned long long>(range->min), static_cast<unsigned long long>(range->max));
        auto sp = plan_shrink(128 * MiB, *range, 32 * MiB);
        check(sp.ok, "shrink plan");
        if (sp.ok) STEP(resize(t, offset, sp.new_size), "shrink");
        auto r2 = supported_size(t, offset);
        if (r2) {
            auto ep = plan_extend(sp.new_size, *r2, 16 * MiB);
            check(ep.ok, "extend plan");
            if (ep.ok) STEP(resize(t, offset, ep.new_size), "extend");
        }
    }
    const std::wstring mount = dir + L"\\ring0-mnt";
    CreateDirectoryW(mount.c_str(), nullptr);
    STEP(add_access_path(t, offset, mount), "add mount path");
    STEP(remove_access_path(t, offset, mount), "remove mount path");
    RemoveDirectoryW(mount.c_str());
    PartitionAttributes pa;
    pa.no_default_letter = true;
    STEP(set_attributes(t, offset, pa), "set attributes");
    STEP(format(t, offset, {L"exFAT", L"EX", 0, false}, {}), "reformat exfat");
    STEP(delete_partition(t, offset), "delete partition");
    STEP(clean(t, true), "clean");
    refind(file, d);
    t = {d.number, d.unique_id};
    // Clear leaves the disk raw on current builds; older ones keep the table.
    if (!is_initialized(d.style)) STEP(initialize(t, Style::Mbr), "initialize mbr after clean");
    else STEP(convert(t, Style::Mbr), "convert to mbr");
    refind(file, d);
    check(d.style == Style::Mbr, "disk is mbr");
    t = {d.number, d.unique_id};
    STEP(set_online(t, false), "offline");
    STEP(set_online(t, true), "online");
    STEP(vhd_detach(file), "vhd detach");
    check(DeleteFileW(file.c_str()) != 0, "vhd file deleted");
}

int main()
{
    parse_tests();
    read_tests();
    wchar_t dir[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"RING0_DISKS_VHD_DIR", dir, MAX_PATH)) vhd_tests(dir);
    std::printf(failures ? "%d failures\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
